// ID_PM.H

#ifndef __ID_PM_H_
#define __ID_PM_H_

#define PMPageSize             (TEXTURESIZE * TEXTURESIZE)

#define PM_GetSpritePage(v)    PM_GetPage (PMSpriteStart + (v))
#define PM_GetSoundPage(v)     PM_GetPage (PMSoundStart + (v))

extern word ChunksInFile;
extern word PMSpriteStart;
extern word PMSoundStart;

extern bool PMSoundInfoPagePadded;

extern word *pageLengths;
extern byte **PMPages;

void     PM_Startup (void);
void     PM_Shutdown (void);
uint32_t PM_GetPageSize (int page);
byte     *PM_GetPage (int page);
byte     *PM_GetPageEnd (void);

/* PC-FX: no live VSWAP.WL6 file -- wall/sprite pixel pages instead arrive
 * per-level from the CD map-pack (id_ca.c's CA_CacheMap, via
 * platform/pcfx_mappack.h). These let the loader register each lump it reads
 * by its original VSWAP page number; PM_GetPage/PM_GetSpritePage then just
 * look the page up in the table these fill. See id_pm.c. */
void PM_BeginLevelPages (void);
void PM_SetWallPage (unsigned page, byte *data);
void PM_SetSpritePage (unsigned spriteIndex, byte *data);

#endif
