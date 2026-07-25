/* wolf_sound.c -- KING ADPCM sound-effect backend (see wolf_sound.h).
 *
 * Modelled on doom-pcfx's platform/i_sound_pcfx.c, which established how these
 * registers actually behave on this hardware; the differences are Wolf's:
 * the bank is indexed by VSWAP digi index instead of a Doom sfx id, the
 * voice-end bookkeeping runs on this port's 70 Hz tic IRQ instead of a ms
 * clock, and there is no music path here (Wolf3D's score is AdLib IMF, which
 * has no PC-FX equivalent and is not what this file is for).
 */
#include <stdint.h>

#include <pcfx/types.h>
#include <pcfx/sound.h>
#include <eris/cd.h>
#include <eris/cdda.h>

#include "pcfx.h"
#include "pcfx_mappack.h"  /* wolf_cd_read_kram: this port's CD -> KRAM primitive */
#include "pcfx_time.h"     /* g_tic_irq: the 70 Hz clock voices are timed against */
#include "wolf_sound.h"
#include "wolf_sfx.h"      /* generated: wolf_sfx_meta[], counts (bank is on the CD) */

/* The bank is a CD asset (cdlink `append`s wolf_sfx.bin) so it is NOT linked
 * into the RAM image -- 232 KB of .rodata the V810's 2 MB could not spare. Its
 * base LBA is emitted by the CD linker into lbas.h, same two-pass mechanism as
 * the map packs and the RAINBOW floor (see platform/pcfx_mappack.c's comment);
 * a placeholder keeps code size, and so the sector layout, stable before the
 * first link pass. */
#ifdef HAVE_GENERATED_LBAS
#include "lbas.h"
#endif
#ifndef BINARY_LBA_SRC_GENERATED_WOLF_SFX_BIN
#define BINARY_LBA_SRC_GENERATED_WOLF_SFX_BIN 1700u
#endif
#define SFX_LBA (BINARY_LBA_SRC_GENERATED_WOLF_SFX_BIN)

/* KING ADPCM register indices (data via king_reg16/32). One CTRL register
 * covers both voices: bits[1:0] are the ch0/ch1 play-enables and bits[3:2] the
 * rate, which the two voices share -- fine, the whole bank is baked at one
 * rate. Register map confirmed against pcfxemu/mednafen/pcfx/king.c (KS_MODE,
 * KS_CR0/1, KS_START0/1, KS_END0/1). */
#define ADPCM_CTRL      0x50u                          /* [1:0] enable, [3:2] rate */
#define ADPCM_CHCFG(ch) (0x51u + (unsigned)(ch))        /* 0 = one-shot, no IRQ     */
#define ADPCM_SAL(ch)   (0x58u + ((unsigned)(ch) << 2)) /* start addr / 256 (10 bit)*/
#define ADPCM_END(ch)   (0x59u + ((unsigned)(ch) << 2)) /* end word addr (18 bit)   */

/* The hardware rate field is two bits, so only 32000/16000/8000/4000 exist.
 * This MUST match DST_RATE in tools/gen_wolf_sfx.py: a mismatch between the
 * baked bank and the clocked channel plays every sound at the wrong pitch.
 * The generator emits its own rate into the header, so assert them equal at
 * compile time rather than trusting two constants to be kept in step by hand.
 * Negative-array idiom, not _Static_assert: gnu99 on GCC 4.9.4. */
#define WSND_ADPCM_RATE     ADPCM_RATE_8000
#define WSND_ADPCM_RATEBITS (WSND_ADPCM_RATE << 2)
typedef char wolf_sfx_rate_matches_generator[(WOLF_SFX_RATE == 8000) ? 1 : -1];

/* KRAM page 1 is 0x40000 words, but the KING engine's KRAM auto-increment --
 * used by both the CD->KRAM DMA that loads this bank and the ADPCM playback
 * address that reads it -- wraps within a 0x20000-word HALF, holding bit 17
 * fixed (KING_GetADPCMHalfWord in pcfxemu's king.c). A bank that crossed word
 * 0x20000 would wrap back over word 0 and silently eat the RAINBOW floor
 * stream instead of failing, so the real budget is 0x20000, not the full page.
 * gen_wolf_sfx.py refuses to emit a bank past the same bound; this is the
 * belt-and-braces check on the linked-in side, so a hand-edited base or a
 * regenerated header can't quietly overflow. */
typedef char wolf_sfx_bank_fits_kram_page1[
    (WOLF_SFX_KRAM_BASE_WORD + (WOLF_SFX_BANK_BYTES + 1u) / 2u <= 0x20000u) ? 1 : -1];

static int s_ready = 0;

/* When each voice's sound finishes, on the g_tic_irq (70 Hz) clock. */
static uint32_t s_end_tic[WSND_VOICES];

/* Is the voice still decoding? Signed difference, so it survives the tic wrap.
 *
 * Deliberately modelled off the clock rather than read back from KING's ADPCM
 * status register: the status bits latch end-of-sample and are cleared by
 * reading them, so polling them here would race every other reader (and there
 * is no cheap non-destructive read). The model is also what ctrl_keep() below
 * needs, and the two must agree.
 *
 * The estimate errs FREE. Booked ends are truncated to whole tics (~14.3 ms
 * each), so a voice can be reported idle up to a tic before its last nibble
 * decodes. Getting that wrong the other way is the expensive mistake -- see
 * ctrl_keep() -- so the truncation is left in rather than rounded up. */
static int wsnd_busy(int voice)
{
    return (int32_t)(s_end_tic[voice] - g_tic_irq) > 0;
}

/* Sound length in tics: four ADPCM nibbles decode per KRAM word, so the sound
 * runs word_count*4 samples at WOLF_SFX_RATE Hz, i.e.
 * word_count * 4 * 70 / 8000 = word_count * 7 / 200 tics. Wolf's longest digi
 * sound is 28 blocks (7168 words), so the product stays far inside 32 bits. */
static uint32_t wsnd_len_tics(uint32_t word_count)
{
    return (word_count * 4u * 70u) / (uint32_t)WOLF_SFX_RATE;
}

/* CTRL bits to write for an operation on `voice`: the rate, plus the OTHER
 * voice's enable restated at its current value.
 *
 * Every CTRL write restates both enable bits, and the enable is EDGE-triggered
 * -- writing a 1 for a voice the hardware has already finished reloads its
 * play address from SAL and replays the whole sound (see king.c's 0x50 case).
 * So the bit has to come from wsnd_busy(), which models the decode off the tic
 * clock, rather than from a shadow copy of what we last wrote: that shadow
 * cannot see the hardware clearing the enable itself at end-of-sample. Being a
 * hair early only clips a few milliseconds of tail; being a hair late would
 * audibly replay a sound. */
static uint16_t ctrl_keep(int voice)
{
    const int other = voice ^ 1;
    return (uint16_t)(WSND_ADPCM_RATEBITS | (wsnd_busy(other) ? (1u << other) : 0u));
}

/* Hold off long enough for a decoder-reset write to be LATCHED.
 *
 * The HuC6230 samples the reset bits once per -HSYNC (doom-pcfx established
 * this the hard way: an assert and release issued back to back inside one
 * horizontal period are both gone by the time the hardware next looks, so the
 * predictor and step index survive from the PREVIOUS sound and every sample
 * decodes from a wrong DC level and a wrong step scale -- C6230 4.1's
 * `dt' = (A(N)+1)*S(N-1)/8` then carries the error through the whole sound).
 * Wolf hits this harder than Doom did: one voice cycles unrelated guard
 * sight/pain/death digis back to back.
 *
 * The Tetsu raster counter steps once per horizontal period, so one observed
 * change is one -HSYNC; wait for TWO so the write cannot lose a race against
 * the edge it landed next to. Interrupts stay ENABLED -- the voice is muted
 * and disabled for the duration anyway, and the ~130 us must not be spent
 * with the 70 Hz tic clock stopped. Bounded so a stalled raster cannot wedge
 * a sound trigger. */
static void wsnd_reset_settle(void)
{
    unsigned prev  = pcfx_tetsu_raster_stable();
    unsigned edges = 0;

    for (unsigned spins = 0; spins < 4000u; spins++)
    {
        unsigned r = pcfx_tetsu_raster_stable();
        if (r == prev) continue;
        prev = r;
        if (++edges >= 2u) return;
    }
}

static void wsnd_reset(void)
{
    /* Interrupt-atomic: a tic IRQ landing between a KING 0x600 select and its
     * 0x604 data corrupts the access on silicon (pcfx.h), and a corrupted
     * write here is not a dropped sound but a voice pointed at the wrong KRAM
     * word, decoding whatever is next in the bank. */
    uint32_t psw = pcfx_irq_save();

    adpcm_set_volume(0, 0, 0);
    adpcm_set_volume(1, 0, 0);
    adpcm_set_control(WSND_ADPCM_RATE, 1, 1, 1, 1);   /* assert BOTH resets */
    king_reg16(ADPCM_CTRL, 0);
    for (int v = 0; v < WSND_VOICES; v++)
    {
        king_reg16(ADPCM_CHCFG(v), 0);
        king_reg16(ADPCM_SAL(v), 0);
        king_reg32(ADPCM_END(v), 0);
    }

    pcfx_irq_restore(psw);

    /* The simultaneous two-channel reset is also what re-establishes the
     * HuC6272->HuC6230 transfer cycle (C6230 4.2 rules 2 and 6), and it buys
     * nothing unless it survives an -HSYNC. */
    wsnd_reset_settle();

    psw = pcfx_irq_save();
    adpcm_set_control(WSND_ADPCM_RATE, 1, 1, 0, 0);   /* release both */
    pcfx_irq_restore(psw);

    for (int v = 0; v < WSND_VOICES; v++)
        s_end_tic[v] = g_tic_irq;
}

int WSND_Init(void)
{
    /* Whole CD sectors: eris_cd_read_kram does not bound the transfer, so the
     * destination has to hold the sector-rounded size. The bank's tail padding
     * lands in the KRAM slack above it, which nothing else claims (the budget
     * assert above leaves room). */
    const unsigned bytes = (WOLF_SFX_BANK_BYTES + 2047u) & ~2047u;

    wsnd_reset();

    if (WOLF_SFX_BANK_BYTES == 0)
        return (s_ready = 0);

    /* KING SCSI DMA straight into KRAM page 1, with CPU-PIO-into-KRAM as the
     * automatic fallback; wolf_cd_read_kram() owns the page routing, the D31
     * verification page bit and the CD-DA notify (pcfx_mappack.h). */
    s_ready = wolf_cd_read_kram(SFX_LBA, WOLF_SFX_KRAM_BASE_WORD, bytes, 1) ? 1 : 0;

    eris_cdda_music_init();       /* bring up the music manager once the CD is known-idle */

    /* A failed read is not fatal: every entry point below no-ops when
     * !s_ready, so the game boots and plays silently rather than refusing to
     * start over a scratched disc. */
    return s_ready;
}

int WSND_Ready(void) { return s_ready; }

int WSND_Count(void) { return (int)WOLF_SFX_COUNT; }

int WSND_Play(int voice, int which, int lvol, int rvol)
{
    const wolf_sfx_meta_t *m;
    uint32_t start, end;
    uint16_t keep;

    if (!s_ready)
        return 0;
    if ((unsigned)voice >= WSND_VOICES)
        return 0;
    if ((unsigned)which >= WOLF_SFX_COUNT)
        return 0;

    m = &wolf_sfx_meta[which];
    if (m->word_count == 0)
        return 0;

    if (lvol < 0) lvol = 0; else if (lvol > WSND_VOL_MAX) lvol = WSND_VOL_MAX;
    if (rvol < 0) rvol = 0; else if (rvol > WSND_VOL_MAX) rvol = WSND_VOL_MAX;

    start = WOLF_SFX_KRAM_BASE_WORD + m->start_word;
    end   = start + m->word_count - 1u;

    /* Three phases, because the decoder reset only takes effect if the
     * hardware gets to sample it -- see wsnd_reset_settle(). Phases 1 and 3
     * are each one interrupt-atomic KING run; phase 2 must run with the tic
     * clock live. The other voice's reset bit stays 0 throughout, so it plays
     * on untouched, and ctrl_keep() restates its enable at its current value.
     *
     * Phase 1: mute this voice, arm it (its enable bit low), ASSERT its
     * decoder reset. The mute goes FIRST per C6230 4.3 -- "software should
     * first reduce volume to -inf and then reset" -- or the DC step out of the
     * previous sound's held level clicks.
     *
     * `keep` is sampled BEFORE this sound is booked, so wsnd_busy() still
     * reports the other voice's state and not this one's. */
    keep = ctrl_keep(voice);
    {
        uint32_t psw = pcfx_irq_save();
        adpcm_set_volume((uint8_t)voice, 0, 0);
        king_reg16(ADPCM_CTRL, keep);
        adpcm_set_control(WSND_ADPCM_RATE, 1, 1, voice == 0, voice == 1);
        pcfx_irq_restore(psw);
    }

    /* Phase 2: let a real -HSYNC latch the reset. Interrupts on; the voice is
     * silent and disabled for the duration. */
    wsnd_reset_settle();

    /* Phase 3: release the reset, point the buffer at the sample, restore the
     * volume, and give the enable its 0->1 edge. ctrl_keep() is re-sampled
     * rather than reused from phase 1, so the other voice's enable reflects
     * the ~130 us that just passed. */
    keep = ctrl_keep(voice);
    {
        uint32_t psw = pcfx_irq_save();
        adpcm_set_control(WSND_ADPCM_RATE, 1, 1, 0, 0);
        king_reg16(ADPCM_CHCFG(voice), 0);              /* one-shot, no IRQ */
        king_reg16(ADPCM_SAL(voice), (uint16_t)(start >> 8));
        king_reg32(ADPCM_END(voice), end);
        adpcm_set_volume((uint8_t)voice, (uint8_t)lvol, (uint8_t)rvol);
        king_reg16(ADPCM_CTRL, (uint16_t)(keep | (1u << voice))); /* 0->1 starts it */
        pcfx_irq_restore(psw);
    }

    s_end_tic[voice] = g_tic_irq + wsnd_len_tics(m->word_count);
    return 1;
}

void WSND_SetVolume(int voice, int lvol, int rvol)
{
    if (!s_ready || (unsigned)voice >= WSND_VOICES)
        return;
    if (lvol < 0) lvol = 0; else if (lvol > WSND_VOL_MAX) lvol = WSND_VOL_MAX;
    if (rvol < 0) rvol = 0; else if (rvol > WSND_VOL_MAX) rvol = WSND_VOL_MAX;
    adpcm_set_volume((uint8_t)voice, (uint8_t)lvol, (uint8_t)rvol);
}

void WSND_Stop(int voice)
{
    if (!s_ready || (unsigned)voice >= WSND_VOICES)
        return;
    /* Book it idle BEFORE restating the enables, so ctrl_keep() drops this
     * voice's bit rather than re-asserting it. */
    s_end_tic[voice] = g_tic_irq;
    {   /* interrupt-atomic KING run -- see wsnd_reset() */
        uint32_t psw = pcfx_irq_save();
        adpcm_set_volume((uint8_t)voice, 0, 0);
        king_reg16(ADPCM_CTRL, ctrl_keep(voice));
        pcfx_irq_restore(psw);
    }
}

void WSND_StopAll(void)
{
    for (int v = 0; v < WSND_VOICES; v++)
        WSND_Stop(v);
}

/* See wolf_sound.h. Unlike the ADPCM voice registers this one is linear in the
 * emulator's model and in libpcfx's contract (0..CDDA_VOLUME_MAX applied to
 * both channels), so it is a straight proportional scale -- no log conversion
 * like PositionToVolume in src/id_sd.c needs. Deliberately does not depend on
 * s_ready: the ADPCM bank failing to load says nothing about the CD-DA path. */
void WSND_SetMusicVolume(int volume, int scale)
{
    if (scale <= 0)
        return;
    if (volume < 0) volume = 0;
    if (volume > scale) volume = scale;

    eris_cdda_music_set_volume((uint8_t)((volume * CDDA_VOLUME_MAX) / scale));
}

int WSND_Busy(int voice)
{
    if (!s_ready || (unsigned)voice >= WSND_VOICES)
        return 0;
    return wsnd_busy(voice);
}

/* ------------------------------------------------------------------ Music */
/* Thin wrappers over libpcfx's CD-DA music manager (eris/cdda.h). Unlike the
 * ADPCM voices above these do not depend on s_ready: the SFX bank failing to
 * load off the CD says nothing about whether CD-DA playback works. */

void WSND_MusicPlay(int track, int loop)
{
    eris_cdda_music_play((uint8_t)track, loop);
}

void WSND_MusicStop(void)
{
    eris_cdda_music_stop();
}

void WSND_MusicPause(void)
{
    eris_cdda_music_pause();
}

void WSND_MusicResume(void)
{
    eris_cdda_music_resume();
}

void WSND_MusicPump(void)
{
    eris_cdda_music_pump();
}
