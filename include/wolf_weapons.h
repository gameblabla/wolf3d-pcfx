/* wolf_weapons.h -- shareware Wolf3D weapon-id enum.
 *
 * This is the key the generated pcfx_wep_frame_t.spr field (src/generated/
 * pcfx_weapons.h, tools/gen_wolf_weapons.py) is matched against by
 * pcfx_weapon_lookup(spritenum, frame) -- see platform/pcfx_weapon.h. Whoever
 * finishes that generator MUST emit `spr` values that match this enum's
 * numbering (WEP_KNIFE=0, WEP_PISTOL=1, WEP_MACHINEGUN=2, WEP_CHAINGUN=3).
 */
#ifndef WOLF_WEAPONS_H
#define WOLF_WEAPONS_H

enum {
    WEP_KNIFE = 0,
    WEP_PISTOL,
    WEP_MACHINEGUN,
    WEP_CHAINGUN,
    NUM_WEAPONS
};

/* Frames per weapon animation (attack cycle): ready, atk1, atk2, atk3, atk4 -- matches
 * Wolf4SDL's 5-frame weapon animations (SPR_*READY..SPR_*ATK4). */
#define WEP_NUM_FRAMES 5

#endif
