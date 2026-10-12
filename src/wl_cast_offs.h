/* wl_cast_offs.h -- byte offsets into src/wl_draw.c's `g_cast` ray-cast state
 * block, shared between that file and platform/wolf_calcheight.S.
 *
 * The .S files are run through the C preprocessor by the Makefile, so both
 * sides include this header. wl_draw.c static-asserts the two offsets against
 * __builtin_offsetof, so reordering castvars_t's first two members fails the
 * build instead of silently feeding CalcHeight the wrong words.
 */
#ifndef WL_CAST_OFFS_H
#define WL_CAST_OFFS_H

#define WOLF_CAST_OFF_XINTERCEPT  0
#define WOLF_CAST_OFF_YINTERCEPT  4

/* c11: the rest of the block, for platform/wolf_wallrefresh.S (the ray
 * cast's column loop) and platform/wolf_hitwall.S (the wall hits);
 * asserted the same way in wl_draw.c (wolf_cast_off_check2). */
#define WOLF_CAST_OFF_XINTTILE      8
#define WOLF_CAST_OFF_YINTTILE     12
#define WOLF_CAST_OFF_XPARTIALUP   16
#define WOLF_CAST_OFF_XPARTIALDOWN 20
#define WOLF_CAST_OFF_YPARTIALUP   24
#define WOLF_CAST_OFF_YPARTIALDOWN 28
#define WOLF_CAST_OFF_PIXX         32
#define WOLF_CAST_OFF_LASTSIDE     36
#define WOLF_CAST_OFF_LASTINTERCEPT 40
#define WOLF_CAST_OFF_LASTTEXTURE  44
#define WOLF_CAST_OFF_TILEHIT      48
#define WOLF_CAST_OFF_LASTTILEHIT  50
#define WOLF_CAST_OFF_TEXDELTA     52
#define WOLF_CAST_OFF_XTILE        54
#define WOLF_CAST_OFF_YTILE        56
#define WOLF_CAST_OFF_XTILESTEP    58
#define WOLF_CAST_OFF_YTILESTEP    60
#define WOLF_CAST_OFF_FOCALTX      62
#define WOLF_CAST_OFF_FOCALTY      64
#define WOLF_CAST_OFF_MIDANGLE     66

#endif
