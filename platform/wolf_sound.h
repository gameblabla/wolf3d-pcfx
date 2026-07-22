/* wolf_sound.h -- KING ADPCM sound-effect backend for the Wolf3D PC-FX port.
 *
 * The whole digitized sound set -- VSWAP.WL6's 46 sounds plus 11 pickup/
 * treasure extras sourced from the 3DO release (see tools/gen_wolf_sfx.py's
 * EXTRA_DIGI_3DO), all resampled to 8 kHz and encoded to KING 4-bit ADPCM --
 * lives resident in KRAM page 1 as one bank, loaded straight off the CD by a
 * single SCSI->KRAM DMA at startup. Playback is then free of any further
 * disc access: the two KING ADPCM voices decode from KRAM in hardware.
 *
 * Everything here is indexed by DIGI index -- the 0..NumDigi-1 numbering of the
 * VSWAP sound-info page, which is exactly what the engine's DigiMap[] holds
 * (see InitDigiMap/wolfdigimap[] in src/wl_main.c). src/id_sd.c owns the
 * translation from soundnames to that, and the voice-assignment policy; this
 * file owns the hardware.
 */
#ifndef WOLF_SOUND_H
#define WOLF_SOUND_H

/* Two hardware ADPCM voices; callers pick by index. */
#define WSND_VOICES  2

/* Per-voice volume range the hardware takes (KING ADPCM volume is 6-bit). */
#define WSND_VOL_MAX 63

/* Load the ADPCM bank from the CD into KRAM page 1 and reset both voices.
 * Call once, after video/CD bring-up (WV_Init) and before any WSND_Play.
 * Returns 1 if the bank is resident and sound is usable, 0 if the CD read
 * failed -- in which case every other call here is a safe no-op and the game
 * simply runs silent, which beats refusing to boot. */
int  WSND_Init(void);

/* Was the bank loaded? (WSND_Init's result, cached.) */
int  WSND_Ready(void);

/* How many digi sounds the bank holds -- the valid range of `which` below, and
 * what the engine's NumDigi is set from. An accessor rather than a macro so the
 * generated table stays in one translation unit. */
int  WSND_Count(void);

/* Start digi sound `which` on `voice`, at per-side volumes 0..WSND_VOL_MAX.
 * Restarts the voice from the sound's first word, cutting whatever it was
 * playing. Returns 1 if it started, 0 if the sound or voice does not exist.
 * Any sound already playing on the OTHER voice keeps going. */
int  WSND_Play(int voice, int which, int lvol, int rvol);

/* Re-pan a voice mid-sound, for the engine's moving-source tracking
 * (UpdateSoundLoc -> SD_SetPosition). Cheap: two register writes, no restart. */
void WSND_SetVolume(int voice, int lvol, int rvol);

/* Silence one voice / both voices. Idempotent. */
void WSND_Stop(int voice);
void WSND_StopAll(void);

/* Set the CD-DA output level from `volume` out of `scale`. KING's CD-DA level
 * is the same register a Red Book soundtrack plays through (doom-pcfx uses
 * this exact register for its music), so the menu's music slider drives the
 * real hardware control. */
void WSND_SetMusicVolume(int volume, int scale);

/* Is `voice` still decoding? Modelled off the tic clock rather than read back
 * from the hardware -- see the comment on wsnd_busy() in wolf_sound.c for why
 * the status register is the wrong source here. Errs towards "free". */
int  WSND_Busy(int voice);

/* ------------------------------------------------------------------ Music */
/* Red Book CD-DA, played through libpcfx's CD-DA music manager
 * (eris/cdda.h). Wolf3D's score is AdLib IMF, which wants a synth this
 * machine has no hardware for; the soundtrack is the 3DO release's CD-DA
 * instead, baked onto this disc from ../Music/Song*.wav by cdlink's
 * `cddadir`/`cddaheader` (see src/generated/cdda_tracks.h, and
 * src/id_sd.c for the track a given level/menu screen resolves to).
 *
 * Track numbers throughout are CD-DA track numbers, i.e. CDDA_TRACK_SONGnn
 * from cdda_tracks.h, or 0 (CDDA_TRACK_NONE) for silence. */

/* Start (or restart, from the top) track `track` looping if `loop` is set.
 * A track of 0 stops playback. Cheap to call every frame with the same
 * track -- the manager treats that as a no-op. */
void WSND_MusicPlay(int track, int loop);

/* Stop music outright (drive returns to idle, no resume point kept). */
void WSND_MusicStop(void);

/* Pause/resume the current track without losing its physical CD position --
 * unlike WSND_MusicStop, WSND_MusicResume picks back up where it left off. */
void WSND_MusicPause(void);
void WSND_MusicResume(void);

/* Service the CD-DA music manager. Call once per presented frame (see
 * VH_UpdateScreen in src/id_vh.c) -- this is what re-issues playback after a
 * CD data read (map/asset load) has stopped the drive's audio engine. */
void WSND_MusicPump(void);

#endif /* WOLF_SOUND_H */
