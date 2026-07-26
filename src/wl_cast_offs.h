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

#endif
