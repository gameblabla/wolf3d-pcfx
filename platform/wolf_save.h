/* wolf_save.h -- saved games in the PC-FX's 32 KB backup RAM.
 *
 * Wolf3D's saved game is the whole live level: the tile map, the actor-at
 * grid, every actor, every static object and every door. Serialized the way
 * Wolf4SDL writes it to a file that is about 28 KB -- so ONE uncompressed
 * save does not leave room for a second, let alone the three slots this port
 * offers, in a 32 KB BackupRAM that the BIOS also keeps a FAT in.
 *
 * Two cheap transforms get a typical save under ~6 KB, which is what makes
 * three slots fit:
 *
 *   COLUMNAR. objlist/statobjlist/doorobjlist are arrays of structs whose
 *   fields are near-identical from one record to the next -- every actor has
 *   the same `active`, most share an obclass, the ABI padding bytes are all
 *   zero, coordinate high bytes repeat across neighbours. Written record by
 *   record those repeats are 68 bytes apart and no byte-oriented coder can
 *   see them. Written COLUMN by column (all of field j, then all of field
 *   j+1) each column is a near-constant run. Same bytes, same count, just
 *   reordered into the shape the coder can exploit.
 *
 *   RLE. A PackBits-style byte run coder (see wolf_save.c) over the result.
 *   It is streaming in both directions -- a few bytes of state, no window --
 *   which is the real reason it was chosen over anything stronger: the V810
 *   has ~54 KB of headroom between .bss and the stack, so a 28 KB plaintext
 *   staging buffer was never affordable. Nothing here ever holds more than
 *   the compressed image.
 *
 * The backend is the BIOS backup-memory filesystem (libpcfx pcfx/filesys.h),
 * modelled on doom-pcfx's platform/pcfx_save.c: the BIOS owns the FAT,
 * formatting and file commits, so the same path works on internal BackupRAM
 * (/SRAM), an external FX-BMP card (/CARD) and PC-FXGA.
 *
 * USAGE, save:                      USAGE, load:
 *   WSV_BeginSave();                  WSV_BeginLoad(slot);
 *   WSV_Put(...); ...                 WSV_Get(...); ...
 *   WSV_EndSave(slot, name);          WSV_EndLoad();
 *
 * Every Put/Get is a no-op once the stream has faulted (buffer full, short
 * read, corrupt payload), so callers may serialize straight through and test
 * once at the end -- WSV_EndSave/WSV_EndLoad report the fault. That is the
 * same contract stdio gave the original code.
 */
#ifndef WOLF_SAVE_H
#define WOLF_SAVE_H

#include <stdint.h>

/* Slots offered by the menu. Three is what the 32 KB device holds with room
 * for a level whose save compresses worse than average; see WSV_SLOT_BYTES. */
#define WSV_NUM_SLOTS   3

/* Hard cap on ONE slot's compressed payload, and the size of the single
 * staging buffer in wolf_save.c -- so this constant is charged to the V810's
 * .bss, which is why it is not simply "a third of the device".
 *
 * tools/test_wolf_save_rle.c measures the coder; tools/measure_save_size.py
 * measures a whole save, deriving the tile map and the actor-at grid from the
 * real GAMEMAPS.WL6 and filling the actor and static-object arrays to
 * MAXACTORS/MAXSTATS with random field content. That is a deliberate CEILING,
 * not a typical figure -- real actors of a class share their flags, speed,
 * hitpoints and state pointer, where the model shares nothing -- and across
 * all 60 shipped maps the worst it produces is 10229 bytes.
 *
 * 8 KB therefore covers a realistic save several times over while staying
 * inside the RAM budget, and the synthetic ceiling lands on the cap rather
 * than on anything fragile: WSV_EndSave returns WSV_ERR_TOO_BIG, the slot is
 * left exactly as it was, and the menu says so.
 *
 * The device, not this constant, is what limits the three slots together --
 * the BIOS allocates per file, so a large save in one slot simply leaves less
 * for the others and the third one fails with a device-full error. */
#define WSV_SLOT_BYTES  8192u

/* Longest slot name the menu can store, matching id_us.h's MaxGameName. */
#define WSV_NAME_BYTES  32

/* ---------------------------------------------------------------- device --
 * Bring up the BIOS filesystem dispatcher and rescan the three slots into the
 * directory cache that WSV_SlotUsed/WSV_SlotName read. Safe to call repeatedly;
 * SetupSaveGames() calls it once at boot. Returns 0 if the device answered, or
 * a negative libpcfx filesys error if there is no usable BackupRAM (in which
 * case every slot reads as empty and saving reports the same error). */
int WSV_Refresh(void);

/* Human-readable form of a negative return from any call here. */
const char *WSV_Strerror(int rc);

/* Directory cache, valid after WSV_Refresh(). */
int         WSV_SlotUsed(int slot);
const char *WSV_SlotName(int slot);

/* Erase one slot. Returns 0 on success, negative on error. */
int WSV_Delete(int slot);

/* ----------------------------------------------------------------- write -- */
void WSV_BeginSave(void);

/* Raw bytes, in order. */
void WSV_Put(const void *src, unsigned bytes);

/* `n` records of `stride` bytes starting at `base`, of which the first
 * `nbytes` of each record are stored -- emitted COLUMN-major (see the header
 * comment). `nbytes` may be less than `stride` to skip a trailing field that
 * must not be restored, as objtype's next/prev links are. */
void WSV_PutColumns(const void *base, unsigned n, unsigned stride, unsigned nbytes);

/* Same, for records reached through a pointer array rather than a stride --
 * the actor list, which is walked by link and not by index. */
void WSV_PutColumnsPtr(void *const *recs, unsigned n, unsigned nbytes);

/* Compress-and-commit to `slot` under `name`. Returns 0 on success; negative
 * on a device error, or WSV_ERR_TOO_BIG if the payload exceeded a slot. */
int WSV_EndSave(int slot, const char *name);

/* ------------------------------------------------------------------ read -- */
/* Load `slot`'s payload and arm the decoder. Returns 0 on success, negative
 * if the slot is empty, unreadable or not a save this build understands. */
int WSV_BeginLoad(int slot);

void WSV_Get(void *dst, unsigned bytes);
void WSV_GetColumns(void *base, unsigned n, unsigned stride, unsigned nbytes);
void WSV_GetColumnsPtr(void *const *recs, unsigned n, unsigned nbytes);

/* Finish reading. Returns 0 if the whole payload decoded cleanly, negative if
 * the stream faulted (truncated or corrupt) at any point. */
int WSV_EndLoad(void);

/* Payload would not fit one slot. Distinct from the negative libpcfx filesys
 * errors, which are all > -64. */
#define WSV_ERR_TOO_BIG   (-1001)
#define WSV_ERR_CORRUPT   (-1002)
#define WSV_ERR_EMPTY     (-1003)

#endif /* WOLF_SAVE_H */
