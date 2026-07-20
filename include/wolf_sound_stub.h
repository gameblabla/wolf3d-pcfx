/* wolf_sound_stub.h -- audio is a separate task; this header keeps every
 * Wolf4SDL-shaped sound call site compiling unchanged (as trivial no-ops)
 * so audio can be wired in later without touching game logic again.
 * Mirrors Wolf4SDL's id_sd.h call shapes (SD_PlaySound/SD_StopSound/etc),
 * trimmed to what this port's ported code actually calls. */
#ifndef WOLF_SOUND_STUB_H
#define WOLF_SOUND_STUB_H

typedef int soundnames;   /* placeholder; real sound IDs never assigned yet */

static inline void SD_PlaySound(soundnames s) { (void)s; }
static inline void SD_StopSound(void) {}
static inline void SD_PlayNoWait(soundnames s) { (void)s; }
static inline void SD_SetPosition(int chan, int lx, int rx) { (void)chan; (void)lx; (void)rx; }
static inline void SD_MusicOn(void) {}
static inline void SD_MusicOff(void) {}

#endif
