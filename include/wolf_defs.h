/* wolf_defs.h -- shared fixed-point types, constants and world/actor structures
 * for the PC-FX Wolf3D port. Mirrors the shapes Wolf4SDL uses in wl_def.h
 * (fixed, TILESHIFT/TILEGLOBAL, ANGLES/FINEANGLES, objtype) but trimmed to
 * what this port actually needs: no SDL types, no demo/multiplayer fields, a
 * single fixed 64x64 map grid (== original Wolf3D map size, MAPSHIFT=6) sized
 * from the pack's MAPDIM lump.
 *
 * Render target is retargeted to 128 columns x 208 rows (see wolf_render.h /
 * platform/pcfx_kram.h) -- viewwidth/viewheight below reflect that, NOT
 * Wolf4SDL's ~320x200/spawned-VGA sizes.
 */
#ifndef WOLF_DEFS_H
#define WOLF_DEFS_H

#include <stdint.h>

typedef int32_t fixed;   /* 16.16 fixed point, same convention as Wolf4SDL */
typedef uint16_t word;
typedef uint8_t  byte;
typedef int32_t  boolean;

#define FIXEDMUL_SHIFT 16
static inline fixed FixedMul(fixed a, fixed b)
{
    return (fixed)(((int64_t)a * (int64_t)b) >> FIXEDMUL_SHIFT);
}

/* ------------------------------------------------------------- geometry --- */
#define MAPSHIFT   6
#define MAPSIZE    (1 << MAPSHIFT)      /* 64x64, same as original Wolf3D maps */

#define TILESHIFT  16
#define TILEGLOBAL (1L << TILESHIFT)
#define PLAYERSIZE 0x5800L              /* == MINDIST, player collision radius */
#define MINDIST    0x5800L

#define ANGLES      360
#define ANGLEQUAD   (ANGLES / 4)
#define FINEANGLES  3600
#define ANG90       (FINEANGLES / 4)
#define ANG180      (ANG90 * 2)
#define ANG270      (ANG90 * 3)
#define ANG360      (ANG90 * 4)

#define TEXTURESHIFT   6                /* WALLTEX lumps are 64x64 */
#define TEXTURESIZE    (1 << TEXTURESHIFT)
#define TEXTUREMASK    (TEXTURESIZE * (TEXTURESIZE - 1))
#define FIXED2TEXSHIFT 4                /* matches TEXTURESHIFT==6 in Wolf4SDL wl_def.h */

/* Retargeted view: 128 columns (1:1 with KRAM word columns) x 208 rows. */
#define WOLF_VIEWWIDTH   128
#define WOLF_VIEWHEIGHT  208

#define MAXWALLTILES  64
#define MAXVISABLE    50    /* max sprites drawn per frame (Wolf4SDL default) */

#define BIT_WALL  0x80u
#define BIT_DOOR  0x40u

/* -------------------------------------------------------------- doors ----- */
/* Simplified door model: original Wolf3D plane0 codes 90..101 are door tiles
 * (even = horizontal-facing pair varies by code, we don't distinguish lock
 * colours -- every door behaves like dr_normal). No dedicated DOORWALL
 * texture asset is packed by the asset pipeline yet, so doors render with a
 * flat placeholder shade instead of a real texture (documented simplification,
 * see wolf_render.c HitDoor). */
#define DOOR_TILE_FIRST 90
#define DOOR_TILE_LAST  101
#define MAXDOORS        32

typedef enum { dr_open, dr_closed, dr_opening, dr_closing } door_action_t;

typedef struct {
    uint8_t  tilex, tiley;
    uint8_t  vertical;
    door_action_t action;
    int16_t  ticcount;
    uint16_t position;   /* 0 = closed, 0xffff = fully open */
} doorobj_t;

/* --------------------------------------------------------------- actors --- */
enum {
    en_guard = 0,
    en_officer,
    en_dead,
    NUM_ENEMY_TYPES
};

typedef enum { st_stand, st_path, st_chase, st_shoot, st_pain, st_die, st_dead } actor_state_t;

#define FL_SHOOTABLE 0x0001u
#define FL_ATTACKMODE 0x0002u
#define FL_VISABLE    0x0004u

typedef struct wolf_actor_s {
    uint8_t  active;
    uint8_t  obclass;        /* en_* */
    actor_state_t state;
    int16_t  ticcount;
    uint32_t flags;
    uint8_t  dir;             /* 0..7, NORTH/EAST/SOUTH/WEST based facing */
    fixed    x, y;
    uint8_t  tilex, tiley;
    int16_t  viewx;
    uint16_t viewheight;
    fixed    transx;
    int16_t  angle;
    int16_t  hitpoints;
    fixed    speed;
    int16_t  shapenum;        /* base sprite/shape index for the current facing/frame */
    struct wolf_actor_s *next;
} wolf_actor_t;

#define MAXACTORS 64

/* ---------------------------------------------------------------- player -- */
typedef struct {
    fixed x, y;
    int16_t angle;
    int16_t health;
    int16_t ammo;
    int16_t lives;
    int16_t score;
    int16_t weapon;         /* WEP_* */
    int16_t pendingweapon;
    int16_t weaponframe;
    int16_t attackframe;
    int16_t attackcount;
    uint8_t keys;            /* bit0 gold, bit1 silver */
    int16_t face;             /* status-bar face index, cosmetic */
    int16_t faketics;
} wolf_player_t;

/* ------------------------------------------------------------ wall/texture */
typedef struct {
    uint32_t vswap_page;
    const uint8_t *pixels;   /* 64x64 indexed, column-major (same layout PM_GetPage returns) */
} wolf_tex_t;

typedef struct {
    uint32_t vswap_page;
    const uint8_t *shape;    /* raw compshape_t bytes */
} wolf_spr_t;

#define MAX_LEVEL_TEX  64
#define MAX_LEVEL_SPR  64

/* ------------------------------------------------------------- input ------ */
typedef struct {
    int angleturn;      /* +right / -left, degrees-ish delta */
    boolean forward, backward, strafeleft, straferight;
    boolean fire, use, run;
    boolean weaponnext, weaponprev;
    boolean menu, start;
} control_t;

#endif
