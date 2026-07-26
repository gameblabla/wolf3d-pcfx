/* pcfx_mappack.c -- CD reader for the Wolf3D per-level asset packs (see pcfx_mappack.h).
 *
 * Owns wolf_mappacks.bin's and wolf_bootpack.bin's base LBAs, emitted by the CD
 * linker into src/generated/lbas.h (same mechanism doom-pcfx uses for its IWAD/
 * map-pack blobs -- BINARY_LBA_SRC_<path>_BIN symbols, one per cdlink `append`
 * line, see tools/pcfxtools/pcfx-cdlink.c / doom-pcfx's src/generated/lbas.h for
 * the exact naming the linker produces). Placeholders below keep the code (and
 * so the program size, and thus the sector layout) stable before the first
 * CD-link pass generates the real values; the `cd` Makefile target recompiles
 * with -DHAVE_GENERATED_LBAS so the real LBAs get baked in.
 *
 * CD->RAM reads go through wpak_cd_read_ram() below -- CPU PIO by default with
 * the KRAM-bounce DMA kept as a last-ditch swap. See its comment for why that
 * is the right way round on this console.
 */
#include <string.h>
#include <eris/cd.h>
#include <eris/cdda.h>
#include "pcfx_mappack.h"
#include "pcfx_kram.h"

/* Scratch window for eris_cd_read_dma()'s CD->RAM bounce: one sector (the
 * size libpcfx recommends as the throughput floor), placed in page 0's
 * unclaimed bank B (the two page-0 framebuffers occupy bank A; the third is
 * on hardware page 1, see pcfx_kram.h). The SCSI-DMA engine is already routed to
 * page 0 by the time any mappack/bootpack load runs: WV_Init() completes at
 * the top of SignonScreen() (its rainbow loader routes SCSI to page 1 only
 * transiently) before CAL_SetupMapFile()/wolf_bootpack_load() ever call down
 * here -- but the DMA path below restates the routing anyway rather than
 * depending on that call order holding forever. */
#define WPAK_SCRATCH_KRAM_WORD  (2u * KFB_PAGE_WORDS)
#define WPAK_SCRATCH_WORDS      1024u

#ifdef HAVE_GENERATED_LBAS
#include "lbas.h"
#endif
#ifndef BINARY_LBA_SRC_GENERATED_WOLF_BOOTPACK_BIN
#define BINARY_LBA_SRC_GENERATED_WOLF_BOOTPACK_BIN  1400u
#endif
#ifndef BINARY_LBA_SRC_GENERATED_WOLF_MAPPACKS_BIN
#define BINARY_LBA_SRC_GENERATED_WOLF_MAPPACKS_BIN  1500u
#endif

#define SECTOR 2048u
#define WPAK_ENTRY_BYTES  (8u + 4u*4u)     /* name8 + nlumps,hdr_off,pay_off,pay_bytes */
#define WPAK_LUMP_BYTES   (4u*6u)          /* kind,vswap_page,payload_off,disc_len,raw_len,lz4 */

static inline unsigned round_up_sector(unsigned b)   { return (b + SECTOR - 1u) & ~(SECTOR - 1u); }
static inline unsigned round_down_sector(unsigned b) { return b & ~(SECTOR - 1u); }

static unsigned rd_u32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

/* One-shot drive/SCSI bring-up, run before the FIRST read of any kind.
 *
 * The BIOS's own boot-loader CD read leaves the bus/phase state somewhere
 * libpcfx's retry logic does not expect, and an un-reset read from there was
 * found to hang forever rather than complete or fail. This used to be an
 * eris_cd_reset() call at the top of CAL_SetupGrFile(), described there as
 * "the first real CD access after the BIOS hands off" -- which it is not:
 * SignonScreen() calls VL_SetVGAPlaneMode() -> WV_Init() -> the RAINBOW floor
 * load several steps earlier, so the reset was landing after the first read
 * rather than before it. Hanging it off the read primitives instead makes it
 * independent of boot order, and no future first-reader can miss it. */
static int s_cd_up = 0;
static void wpak_cd_first_use(void)
{
    if (s_cd_up)
        return;
    s_cd_up = 1;
    eris_cd_reset();
}

/* ---- CD -> RAM: CPU PIO by default, DMA only as a last resort --------------
 *
 * This is the correctness-critical path: it carries the WPAK/WBOO index, the
 * lump header tables and every LZ4 payload, and a single wrong word there does
 * not look like a read failure -- it looks like a map that will not load or a
 * depacker walking off the end of its arena.
 *
 * This file used to call eris_cd_read_dma() unconditionally, on the note that
 * "libpcfx dropped the CPU-PIO eris_cd_read() path entirely". That is no
 * longer true (libpcfx cfc3210 reinstated it), and the reason it came back is
 * the reason the default is inverted here.
 *
 * There is no DMA engine to system RAM, so the "fast" path is a BOUNCE: SCSI
 * DMA into a KRAM scratch window, then a CPU copy-out of that window. Both
 * halves are worse than plain PIO on this console:
 *
 *   1. The DMA half is the count-0 arm, which two real-hardware burns put at
 *      3 of 6 (docs/CD_DMA_MATRIX_RESULTS.md in libpcfx). Counted arms are 1
 *      of 18 and no production path uses one any more.
 *   2. The copy-out half is a tight CPU loop on the KRAM data port, and
 *      C6272_2 3.2.2 ranks the CPU LAST on the K-BUS -- so it can lose words
 *      even when the DMA half was perfect.
 *
 * eris_cd_read() has neither half: the CPU pumps the SCSI data register
 * straight into RAM and never touches KRAM at all. It is 4 for 4 across both
 * burns, and it is what doom-pcfx ships (commit 4248629).
 *
 * AND IT IS NOT A PROBE. doom-pcfx tried that -- read the first request both
 * ways, compare checksums, make the winner sticky -- and it cost a burn: the
 * rebuilt count-0 DMA was good enough to win that one comparison, was then
 * trusted for the whole run, and silently corrupted a later read. One
 * agreement is not evidence about a path that works MOST of the time; a 50/50
 * path that passes a single trial and is believed forever is worse than no
 * DMA. So DMA is only the swap for a PIO failure, and libpcfx sentinel-checks
 * every DMA destination before reporting success (SCSI status GOOD was
 * returned on transfers that moved nothing).
 *
 * EXTRA=-DWOLF_CD_PREFER_DMA flips the order for anyone measuring the DMA path
 * on hardware. It is a measurement knob, not a shipping configuration. */
#define WPAK_CD_ATTEMPTS  40

static int wpak_cd_try_dma(unsigned lba, void *buf, unsigned bytes)
{
    /* Route the SCSI-DMA engine to page 0, where the scratch window lives.
     * king_set_page_setting_raw() is interrupt-atomic (pcfx.h). */
    king_set_page_setting_raw(KING_PAGES_CURRENT);
    return eris_cd_read_dma(lba, (unsigned char *)buf, bytes,
                            WPAK_SCRATCH_KRAM_WORD, WPAK_SCRATCH_WORDS);
}

static int wpak_cd_try_pio(unsigned lba, void *buf, unsigned bytes)
{
    return eris_cd_read(lba, (unsigned char *)buf, bytes) != 0;
}

/* Read `bytes` (caller's storage must be sector-rounded) from `lba` into RAM.
 * Returns 0 only if BOTH paths failed. */
static int wpak_cd_read_ram(unsigned lba, void *buf, unsigned bytes)
{
    int ok;

    wpak_cd_first_use();
    eris_cd_set_attempts(WPAK_CD_ATTEMPTS);
#ifdef WOLF_CD_PREFER_DMA
    ok = wpak_cd_try_dma(lba, buf, bytes);
    if (!ok)
        ok = wpak_cd_try_pio(lba, buf, bytes);
#else
    ok = wpak_cd_try_pio(lba, buf, bytes);
    if (!ok)
        ok = wpak_cd_try_dma(lba, buf, bytes);
#endif

    /* A data read stops the drive's CD-DA engine; tell the music manager the
     * score needs restarting once the load settles (the next WSND_MusicPump()
     * re-issues it). Done here rather than at each call site so no future
     * reader can forget it. */
    eris_cdda_notify_cd_read();

    /* Drain to BUS FREE before anyone issues the next command. Back-to-back
     * SCSI transfers that skip this inherit each other's bus state, and the
     * 2026-07-24 matrix showed every cell that disagreed between burns sat
     * downstream of one that had failed silently or wedged. */
    eris_cd_bus_settle();
    return ok;
}

/* ---- CD -> KRAM (see pcfx_mappack.h) ---------------------------------------
 * The other direction, and the one where DMA is genuinely the right answer:
 * KRAM is the SCSI-DMA engine's native destination, so there is no scratch
 * bounce and no CPU copy-out to lose words on the K-BUS. libpcfx arms it
 * count-0 (phase-driven) -- the only KING DMA shape with a good hardware
 * record; no production path arms a non-zero count any more -- and
 * sentinel-verifies the destination before reporting success, because two
 * burns returned SCSI status GOOD from transfers that moved nothing.
 *
 * The preference is a running one, not a probe: each call tries the preferred
 * path, falls back to the other on failure, and adopts whichever worked. A
 * path that goes bad later therefore just costs one failed attempt, instead of
 * being trusted forever off a single early success. */
#define CD_KRAM_DMA 1
#define CD_KRAM_PIO 2
static int s_kram_pref = CD_KRAM_DMA;

int wolf_cd_read_kram(unsigned lba, unsigned kram_word, unsigned bytes, int page1)
{
    /* D31 is the CPU-cursor page bit: it is not passed to the DMA engine (whose
     * page comes from REG.0F SCP, set below), it tells libpcfx which page to
     * read the destination back through when it verifies the transfer. Omitting
     * it on a page-1 load makes the verify check page 0 and fail a good read. */
    unsigned addr = kram_word | (page1 ? 0x80000000u : 0u);
    int ok;

    wpak_cd_first_use();

    /* Route the SCSI-DMA engine at the destination page for the duration, then
     * put it back: the mappack/bootpack readers bounce through a page 0
     * scratch window and would otherwise land in the middle of this asset. */
    king_set_page_setting_raw(page1 ? (KING_PAGES_CURRENT | KPS_SCSI1)
                                    : KING_PAGES_CURRENT);
    eris_cd_set_attempts(WPAK_CD_ATTEMPTS);

    if (s_kram_pref == CD_KRAM_DMA) {
        ok = eris_cd_read_kram(lba, addr, bytes);
        if (!ok && (ok = eris_cd_read_kram_pio(lba, addr, 1, bytes)) != 0)
            s_kram_pref = CD_KRAM_PIO;
    } else {
        ok = eris_cd_read_kram_pio(lba, addr, 1, bytes);
        if (!ok && (ok = eris_cd_read_kram(lba, addr, bytes)) != 0)
            s_kram_pref = CD_KRAM_DMA;
    }

    king_set_page_setting_raw(KING_PAGES_CURRENT);
    eris_cdda_notify_cd_read();   /* a data read stops the CD-DA engine */
    eris_cd_bus_settle();         /* drain to BUS FREE before the next command */
    return ok;
}

void wolf_cd_last_error(int *path, int *phase, int *status, int *attempts)
{
    eris_cd_get_diag(path, phase, status, attempts);
}

/* One WPAK blob's state: base LBA + the cached 1-sector index. Two instances
 * below (mappacks, bootpack) share this logic -- but NOT the same on-disc
 * magic: tools/wolf_assets.py stamps wolf_mappacks.bin "WPAK" and
 * wolf_bootpack.bin "WBOO" (see its module doc comment / build_bootpack vs.
 * build_mappacks), so each instance below carries its own expected magic
 * rather than a hardcoded "WPAK" check that would reject the bootpack. */
typedef struct {
    unsigned base_lba;
    const char *magic;   /* expected 4-byte index magic, e.g. "WPAK"/"WBOO" */
    unsigned char index[SECTOR];
    int loaded;      /* index[] has been read from CD                 */
    int valid;       /* index[] parsed as a well-formed WPAK header    */
    unsigned nmaps;
} wpak_blob_t;

static wpak_blob_t s_mappacks = { BINARY_LBA_SRC_GENERATED_WOLF_MAPPACKS_BIN, "WPAK" };
static wpak_blob_t s_bootpack = { BINARY_LBA_SRC_GENERATED_WOLF_BOOTPACK_BIN, "WBOO" };

static int wpak_load_index(wpak_blob_t *b)
{
    if (b->loaded)
        return b->valid;
    b->loaded = 1;
    if (!wpak_cd_read_ram(b->base_lba, b->index, SECTOR))
        return 0;
    if (b->index[0] != b->magic[0] || b->index[1] != b->magic[1] ||
        b->index[2] != b->magic[2] || b->index[3] != b->magic[3])
        return 0;
    unsigned nmaps = rd_u32(b->index + 4);
    if (8u + nmaps * WPAK_ENTRY_BYTES > SECTOR)   /* index must fit the cached sector */
        return 0;
    b->nmaps = nmaps;
    b->valid = 1;
    return 1;
}

static const unsigned char *wpak_entry(wpak_blob_t *b, unsigned idx)
{
    return b->index + 8u + idx * WPAK_ENTRY_BYTES;
}

static int wpak_find(wpak_blob_t *b, const char *name)
{
    if (!wpak_load_index(b))
        return -1;
    for (unsigned m = 0; m < b->nmaps; m++) {
        const unsigned char *e = wpak_entry(b, m);
        int match = 1;
        for (int c = 0; c < 8; c++) {
            char a = name[c], bb = (char)e[c];
            if (a != bb) { match = 0; break; }
            if (!a) break;
        }
        if (match)
            return (int)m;
    }
    return -1;
}

/* Bytes of [hdr_off .. pay_off+pay_bytes) rounded to whole sectors, i.e. what
 * the caller's arena must hold (includes the sector-floor lead-in slack). */
static unsigned wpak_span_bytes(wpak_blob_t *b, unsigned idx)
{
    const unsigned char *e = wpak_entry(b, idx);
    unsigned hdr_off   = rd_u32(e + 12);
    unsigned pay_off    = rd_u32(e + 16);
    unsigned pay_bytes  = rd_u32(e + 20);
    unsigned start_sec  = round_down_sector(hdr_off);
    unsigned end         = pay_off + pay_bytes;
    return round_up_sector(end - start_sec);
}

static int wpak_load(wpak_blob_t *b, unsigned idx, void *arena, unsigned arena_bytes,
                      wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                      unsigned char **out_payload)
{
    if (!wpak_load_index(b) || idx >= b->nmaps)
        return 0;

    const unsigned char *e = wpak_entry(b, idx);
    unsigned nlumps     = rd_u32(e + 8);
    unsigned hdr_off    = rd_u32(e + 12);
    unsigned pay_off     = rd_u32(e + 16);
    unsigned pay_bytes   = rd_u32(e + 20);

    unsigned start_sec  = round_down_sector(hdr_off);
    unsigned lead_in     = hdr_off - start_sec;
    unsigned span         = round_up_sector((pay_off + pay_bytes) - start_sec);
    if (span > arena_bytes)
        return 0;

    unsigned lba = b->base_lba + start_sec / SECTOR;
    if (!wpak_cd_read_ram(lba, arena, span))
        return 0;

    unsigned char *bytes = (unsigned char *)arena;
    unsigned char *hdrtab_raw = bytes + lead_in;                       /* on-disc lump headers */
    unsigned char *payload    = bytes + lead_in + (pay_off - hdr_off); /* payload region        */

    /* The on-disc lump header table is a flat array of the same 6 u32 fields
     * as wolf_lump_hdr_t (kind,vswap_page,payload_off,disc_len,raw_len,lz4),
     * byte-identical on this little-endian target, so it can be used in place
     * -- no separate parse/copy needed. */
    *out_hdrs    = (wolf_lump_hdr_t *)hdrtab_raw;
    *out_nlumps  = nlumps;
    *out_payload = payload;
    (void)WPAK_LUMP_BYTES; /* documents the on-disc entry size == sizeof(wolf_lump_hdr_t) */
    return 1;
}

/* -------------------------------------------------------------- public ---- */
int wolf_mappack_find(const char *name)      { return wpak_find(&s_mappacks, name); }

unsigned wolf_mappack_size(int idx)
{
    if (idx < 0 || !wpak_load_index(&s_mappacks) || (unsigned)idx >= s_mappacks.nmaps)
        return 0;
    return wpak_span_bytes(&s_mappacks, (unsigned)idx);
}

int wolf_mappack_load(int idx, void *arena, unsigned arena_bytes,
                       wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                       unsigned char **out_payload)
{
    if (idx < 0)
        return 0;
    return wpak_load(&s_mappacks, (unsigned)idx, arena, arena_bytes,
                      out_hdrs, out_nlumps, out_payload);
}

unsigned wolf_bootpack_size(void)
{
    if (!wpak_load_index(&s_bootpack) || s_bootpack.nmaps < 1)
        return 0;
    return wpak_span_bytes(&s_bootpack, 0);
}

int wolf_bootpack_load(void *arena, unsigned arena_bytes,
                        wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                        unsigned char **out_payload)
{
    /* Treated as a single implicit "map": entry 0 of its own WPAK index. */
    return wpak_load(&s_bootpack, 0, arena, arena_bytes, out_hdrs, out_nlumps, out_payload);
}
