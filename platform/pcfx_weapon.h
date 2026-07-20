/* pcfx_weapon.h -- first-person weapon as HuC6270 VDC hardware sprites.
 *
 * Adapted from doom-pcfx/platform/pcfx_weapon.h/.c near-verbatim (same hardware
 * contract: the player's weapon is composited by the two HuC6270 VDCs in
 * 256-colour combined-sprite mode, not drawn into KING KRAM). See pcfx_weapon.c
 * for the full hardware contract writeup.
 *
 * Public API shape (including the (spr, frame) lookup pair, matching the
 * generated pcfx_wep_frame_t.spr/frame fields) is unchanged from doom-pcfx so
 * tools/gen_wolf_weapons.py can reuse gen_pcfx_weapons.py's shape unmodified:
 * `spr` becomes a Wolf3D weapon-id enum (asset-pipeline defined) instead of
 * Doom's SPR_ enum, `frame` stays a 0-based animation frame index.
 */
#ifndef PCFX_WEAPON_H
#define PCFX_WEAPON_H

/* One-time hardware setup: init both VDCs, load the weapon sprite palette into
 * the VCE, enable 256-colour combined sprites, and set the HUD-clip window.
 * Call once after the KING/tetsu video init. */
void pcfx_weapon_init(void);

/* Per rendered frame: bracket the psprite placement with begin()/end(). */
void pcfx_weapon_begin(void);

/* Place generated frame `fidx` (from pcfx_weapon_lookup) with its top-left at
 * physical screen pixel (x_left, y_top).  slot selects a VRAM pattern region:
 * 0 = weapon, 1 = muzzle flash. */
void pcfx_weapon_add(int slot, int fidx, int x_left, int y_top);

/* Finish assembling the frame in RAM (marks it ready to flush).  Does NOT touch
 * the VDCs -- the hardware update is deferred to pcfx_weapon_present(). */
void pcfx_weapon_end(void);

/* Flush the assembled frame to the VDCs: upload any changed pattern data and DMA
 * the SAT.  MUST be called during vblank (from the presenter, right after the
 * page flip) so the pattern upload never races the VDC's sprite scanout -- doing
 * it mid-frame tears the weapon on the frame it changes.  No-op if no new frame
 * was assembled since the last flush. */
void pcfx_weapon_present(void);

/* Park every weapon sprite offscreen and flush, so no weapon shows.  Call when
 * leaving gameplay (intermission / menu) -- otherwise the last frame's SAT
 * stays latched in the VDCs and the weapon keeps compositing over those
 * non-level screens.  Safe to call every frame (cheap: SAT-only). */
void pcfx_weapon_hide(void);
void pcfx_weapon_prealloc(void);  /* boot-time reservation of the decode scratch */

/* Generated frame index for (weapon-id, 0-based animation frame), or -1 if
 * this sprite/frame has no VDC weapon art (caller should fall back to no
 * hardware-sprite draw for that frame). */
int pcfx_weapon_lookup(int spritenum, int frame);

#endif
