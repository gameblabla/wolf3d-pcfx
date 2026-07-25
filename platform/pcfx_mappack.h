/* pcfx_mappack.h -- CD reader for the Wolf3D per-level asset packs.
 *
 * Format (fixed; the asset-pipeline task's producer writes exactly this -- do
 * not change it here without updating that producer):
 *
 *   wolf_mappacks.bin (base LBA from src/generated/lbas.h,
 *                       BINARY_LBA_SRC_GENERATED_WOLF_MAPPACKS_BIN --
 *                       mirrors doom-pcfx's cdlink `append` -> lbas.h naming:
 *                       BINARY_LBA_SRC_<path with / and . -> _>_<UPPERCASE>)
 *
 *   Offset 0 (sector-aligned): index
 *     char     magic[4] = "WPAK"
 *     uint32_t nmaps
 *     nmaps x {
 *       char     name[8]
 *       uint32_t nlumps
 *       uint32_t hdr_off      // byte offset from blob start to this map's lump header table
 *       uint32_t pay_off      // byte offset from blob start to this map's payload region
 *       uint32_t pay_bytes    // total payload size for this map
 *     }                       // = 24 bytes/entry
 *
 *   Per-map lump header table (at hdr_off):
 *     nlumps x {
 *       uint32_t kind         // WOLF_LUMP_* below
 *       uint32_t vswap_page   // original VSWAP chunk/page number (kind 2/3)
 *       uint32_t payload_off  // byte offset from PAYLOAD region start to this lump
 *       uint32_t disc_len     // bytes on disc (compressed size if lz4, else raw)
 *       uint32_t raw_len      // decompressed size
 *       uint32_t lz4          // 0 = stored raw, 1 = LZ4 (2-byte-len-prefixed block,
 *                              //     see lz4_depack.h for the exact framing)
 *     }                       // = 24 bytes/entry
 *
 *   Payload region (at pay_off): concatenated lump bytes.
 *
 * wolf_bootpack.bin is the same WPAK-style format, treated as a single
 * implicit "map" (see wolf_bootpack_load below) -- resident UI assets sourced
 * from VGAGRAPH.
 *
 * This module also owns the port's two CD read primitives (see the CD section
 * at the bottom of this header): CD -> system RAM, and CD -> KRAM.
 *
 * READ MODEL: wolf_mappack_load/wolf_bootpack_load stream the WHOLE
 * [hdr_off .. pay_off+pay_bytes) span of one map in a SINGLE contiguous CD
 * read (mirroring doom-pcfx's W_LoadMapPack philosophy: one command,
 * ~0 seek), rounding the start down to a sector boundary and carrying the
 * lead-in slack, into a caller-supplied arena. The caller then walks the
 * returned in-memory lump header table to locate/decompress each lump; this
 * module does not decompress lumps itself (callers needing an LZ4 lump call
 * lz4_depack() on the payload span pcfx_mappack.h returns).
 */
#ifndef PCFX_MAPPACK_H
#define PCFX_MAPPACK_H

#include <stdint.h>

#define WOLF_LUMP_MAPPLANE0 0u   /* wall tile ids, u16 array           */
#define WOLF_LUMP_MAPPLANE1 1u   /* object/actor codes, u16 array      */
#define WOLF_LUMP_WALLTEX   2u   /* raw 64x64 indexed bitmap (1 page)  */
#define WOLF_LUMP_SPRITE    3u   /* compiled compshape_t blob (1 page) */
#define WOLF_LUMP_MAPDIM    4u   /* 2x uint16: width,height            */

typedef struct {
    uint32_t kind;
    uint32_t vswap_page;
    uint32_t payload_off;   /* offset from the returned payload pointer */
    uint32_t disc_len;
    uint32_t raw_len;
    uint32_t lz4;
} wolf_lump_hdr_t;

/* Look up a map by name (matches the 8-byte, NUL-padded index `name` field,
 * e.g. "E1M1"). Returns the map index (>=0) for wolf_mappack_load, or -1 if
 * not found / the index couldn't be read. Reads (and caches) the 1-sector
 * index on first call. */
int wolf_mappack_find(const char *name);

/* Stream map `idx`'s full lump-header-table + payload region into `arena`
 * (caller-owned, must be at least wolf_mappack_size(idx) bytes -- see below)
 * in one contiguous CD read. On success (nonzero return), *out_hdrs points at
 * `nlumps` wolf_lump_hdr_t entries inside `arena`, *out_nlumps is the lump
 * count, and *out_payload points at the start of the payload region inside
 * `arena` (so `wolf_lump_hdr_t.payload_off` is relative to *out_payload).
 * Returns 0 on failure (bad index / index not found / CD read failed). */
int wolf_mappack_load(int idx, void *arena, unsigned arena_bytes,
                       wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                       unsigned char **out_payload);

/* Bytes the caller's arena must be able to hold for wolf_mappack_load(idx, ...)
 * (rounded up to whole CD sectors, includes the sector-floor lead-in slack).
 * Call before allocating the arena. Returns 0 if idx is invalid. */
unsigned wolf_mappack_size(int idx);

/* Same contract as wolf_mappack_load/wolf_mappack_size, but for the single
 * boot-resident pack (wolf_bootpack.bin) instead of a named map slot. */
int wolf_bootpack_load(void *arena, unsigned arena_bytes,
                        wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                        unsigned char **out_payload);
unsigned wolf_bootpack_size(void);

/* ---- CD -> KRAM ------------------------------------------------------------
 * Stream `bytes` (rounded up to whole CD sectors by the caller -- the
 * destination must hold the rounded size) from `lba` straight into KRAM word
 * `kram_word` of page `page1`, then restore the steady page routing.
 *
 * This one really is DMA: KRAM is the SCSI-DMA engine's native destination, so
 * there is no bounce and no CPU copy-out, and it is the shape with the good
 * hardware record. CPU PIO into KRAM is the automatic fallback, and the
 * preference flips to whichever path last succeeded -- deliberately NOT a
 * one-shot sticky probe (see the long comment in pcfx_mappack.c on why the
 * CD -> RAM direction defaults the other way round).
 *
 * `page1` must match the page the SCSI engine is routed to for the transfer;
 * this function does both, and passes the D31 CPU-cursor page bit that
 * libpcfx's destination verification reads back through. Returns 0 if both
 * paths failed. Used by the RAINBOW floor stream and the ADPCM sound bank. */
int wolf_cd_read_kram(unsigned lba, unsigned kram_word, unsigned bytes, int page1);

/* Diagnostics for the most recent CD read, for a failure message: libpcfx's
 * path/phase/status/attempt counters (see eris/cd.h ERIS_CD_PATH_*). */
void wolf_cd_last_error(int *path, int *phase, int *status, int *attempts);

#endif
