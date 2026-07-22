/* pcfx_mappack.c -- CD reader for the Wolf3D per-level asset packs (see pcfx_mappack.h).
 *
 * Owns wolf_mappacks.bin's and wolf_bootpack.bin's base LBAs, emitted by the CD
 * linker into src/generated/lbas.h (same mechanism doom-pcfx uses for its IWAD/
 * map-pack blobs -- BINARY_LBA_SRC_<path>_BIN symbols, one per cdlink `append`
 * line, see tools/pcfxtools/pcfx-cdlink.c / doom-pcfx's src/generated/lbas.h for
 * the exact naming the linker produces). Placeholders below keep the code (and
 * so the program size, and thus the sector layout) stable before the first
 * CD-link pass generates the real values; the `cd` Makefile target recompiles
 * with -DHAVE_GENERATED_LBAS so the real LBAs get baked in.
 *
 * CD->RAM reads go through eris_cd_read_dma() (libpcfx dropped the CPU-PIO
 * eris_cd_read() path entirely): real KING SCSI-to-KRAM DMA bounced through a
 * caller-supplied KRAM scratch window, copied out between bursts.
 */
#include <string.h>
#include <eris/cd.h>
#include <eris/cdda.h>
#include "pcfx_mappack.h"
#include "pcfx_kram.h"

/* Scratch window for eris_cd_read_dma()'s CD->RAM bounce: one sector (the
 * size libpcfx recommends as the throughput floor), placed in page 0's
 * unclaimed tail (only words 0..3*KFB_PAGE_WORDS-1 hold the three
 * framebuffers, see pcfx_kram.h). The SCSI-DMA engine is already routed to
 * page 0 by the time any mappack/bootpack load runs: WV_Init() completes at
 * the top of SignonScreen() (its rainbow loader routes SCSI to page 1 only
 * transiently) before CAL_SetupMapFile()/wolf_bootpack_load() ever call down
 * here -- no king_set_page_setting_raw() needed. */
#define WPAK_SCRATCH_KRAM_WORD  (3u * KFB_PAGE_WORDS)
#define WPAK_SCRATCH_WORDS      1024u

#ifdef HAVE_GENERATED_LBAS
#include "lbas.h"
#endif
#ifndef BINARY_LBA_SRC_GENERATED_WOLF_BOOTPACK_BIN
#define BINARY_LBA_SRC_GENERATED_WOLF_BOOTPACK_BIN  1400u
#endif
#ifndef BINARY_LBA_SRC_GENERATED_WOLF_MAPPACKS_BIN
#define BINARY_LBA_SRC_GENERATED_WOLF_MAPPACKS_BIN  1500u
#endif

#define SECTOR 2048u
#define WPAK_ENTRY_BYTES  (8u + 4u*4u)     /* name8 + nlumps,hdr_off,pay_off,pay_bytes */
#define WPAK_LUMP_BYTES   (4u*6u)          /* kind,vswap_page,payload_off,disc_len,raw_len,lz4 */

static inline unsigned round_up_sector(unsigned b)   { return (b + SECTOR - 1u) & ~(SECTOR - 1u); }
static inline unsigned round_down_sector(unsigned b) { return b & ~(SECTOR - 1u); }

static unsigned rd_u32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

/* One WPAK blob's state: base LBA + the cached 1-sector index. Two instances
 * below (mappacks, bootpack) share this logic -- but NOT the same on-disc
 * magic: tools/wolf_assets.py stamps wolf_mappacks.bin "WPAK" and
 * wolf_bootpack.bin "WBOO" (see its module doc comment / build_bootpack vs.
 * build_mappacks), so each instance below carries its own expected magic
 * rather than a hardcoded "WPAK" check that would reject the bootpack. */
typedef struct {
    unsigned base_lba;
    const char *magic;   /* expected 4-byte index magic, e.g. "WPAK"/"WBOO" */
    unsigned char index[SECTOR];
    int loaded;      /* index[] has been read from CD                 */
    int valid;       /* index[] parsed as a well-formed WPAK header    */
    unsigned nmaps;
} wpak_blob_t;

static wpak_blob_t s_mappacks = { BINARY_LBA_SRC_GENERATED_WOLF_MAPPACKS_BIN, "WPAK" };
static wpak_blob_t s_bootpack = { BINARY_LBA_SRC_GENERATED_WOLF_BOOTPACK_BIN, "WBOO" };

static int wpak_load_index(wpak_blob_t *b)
{
    if (b->loaded)
        return b->valid;
    b->loaded = 1;
    if (!eris_cd_read_dma(b->base_lba, b->index, SECTOR,
                          WPAK_SCRATCH_KRAM_WORD, WPAK_SCRATCH_WORDS))
        return 0;
    eris_cdda_notify_cd_read();   /* a data read stops the CD-DA engine */
    if (b->index[0] != b->magic[0] || b->index[1] != b->magic[1] ||
        b->index[2] != b->magic[2] || b->index[3] != b->magic[3])
        return 0;
    unsigned nmaps = rd_u32(b->index + 4);
    if (8u + nmaps * WPAK_ENTRY_BYTES > SECTOR)   /* index must fit the cached sector */
        return 0;
    b->nmaps = nmaps;
    b->valid = 1;
    return 1;
}

static const unsigned char *wpak_entry(wpak_blob_t *b, unsigned idx)
{
    return b->index + 8u + idx * WPAK_ENTRY_BYTES;
}

static int wpak_find(wpak_blob_t *b, const char *name)
{
    if (!wpak_load_index(b))
        return -1;
    for (unsigned m = 0; m < b->nmaps; m++) {
        const unsigned char *e = wpak_entry(b, m);
        int match = 1;
        for (int c = 0; c < 8; c++) {
            char a = name[c], bb = (char)e[c];
            if (a != bb) { match = 0; break; }
            if (!a) break;
        }
        if (match)
            return (int)m;
    }
    return -1;
}

/* Bytes of [hdr_off .. pay_off+pay_bytes) rounded to whole sectors, i.e. what
 * the caller's arena must hold (includes the sector-floor lead-in slack). */
static unsigned wpak_span_bytes(wpak_blob_t *b, unsigned idx)
{
    const unsigned char *e = wpak_entry(b, idx);
    unsigned hdr_off   = rd_u32(e + 12);
    unsigned pay_off    = rd_u32(e + 16);
    unsigned pay_bytes  = rd_u32(e + 20);
    unsigned start_sec  = round_down_sector(hdr_off);
    unsigned end         = pay_off + pay_bytes;
    return round_up_sector(end - start_sec);
}

static int wpak_load(wpak_blob_t *b, unsigned idx, void *arena, unsigned arena_bytes,
                      wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                      unsigned char **out_payload)
{
    if (!wpak_load_index(b) || idx >= b->nmaps)
        return 0;

    const unsigned char *e = wpak_entry(b, idx);
    unsigned nlumps     = rd_u32(e + 8);
    unsigned hdr_off    = rd_u32(e + 12);
    unsigned pay_off     = rd_u32(e + 16);
    unsigned pay_bytes   = rd_u32(e + 20);

    unsigned start_sec  = round_down_sector(hdr_off);
    unsigned lead_in     = hdr_off - start_sec;
    unsigned span         = round_up_sector((pay_off + pay_bytes) - start_sec);
    if (span > arena_bytes)
        return 0;

    unsigned lba = b->base_lba + start_sec / SECTOR;
    if (!eris_cd_read_dma(lba, (unsigned char *)arena, span,
                          WPAK_SCRATCH_KRAM_WORD, WPAK_SCRATCH_WORDS))
        return 0;
    eris_cdda_notify_cd_read();   /* a data read stops the CD-DA engine; the
                                    * next WSND_MusicPump() restarts it */

    unsigned char *bytes = (unsigned char *)arena;
    unsigned char *hdrtab_raw = bytes + lead_in;                       /* on-disc lump headers */
    unsigned char *payload    = bytes + lead_in + (pay_off - hdr_off); /* payload region        */

    /* The on-disc lump header table is a flat array of the same 6 u32 fields
     * as wolf_lump_hdr_t (kind,vswap_page,payload_off,disc_len,raw_len,lz4),
     * byte-identical on this little-endian target, so it can be used in place
     * -- no separate parse/copy needed. */
    *out_hdrs    = (wolf_lump_hdr_t *)hdrtab_raw;
    *out_nlumps  = nlumps;
    *out_payload = payload;
    (void)WPAK_LUMP_BYTES; /* documents the on-disc entry size == sizeof(wolf_lump_hdr_t) */
    return 1;
}

/* -------------------------------------------------------------- public ---- */
int wolf_mappack_find(const char *name)      { return wpak_find(&s_mappacks, name); }

unsigned wolf_mappack_size(int idx)
{
    if (idx < 0 || !wpak_load_index(&s_mappacks) || (unsigned)idx >= s_mappacks.nmaps)
        return 0;
    return wpak_span_bytes(&s_mappacks, (unsigned)idx);
}

int wolf_mappack_load(int idx, void *arena, unsigned arena_bytes,
                       wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                       unsigned char **out_payload)
{
    if (idx < 0)
        return 0;
    return wpak_load(&s_mappacks, (unsigned)idx, arena, arena_bytes,
                      out_hdrs, out_nlumps, out_payload);
}

unsigned wolf_bootpack_size(void)
{
    if (!wpak_load_index(&s_bootpack) || s_bootpack.nmaps < 1)
        return 0;
    return wpak_span_bytes(&s_bootpack, 0);
}

int wolf_bootpack_load(void *arena, unsigned arena_bytes,
                        wolf_lump_hdr_t **out_hdrs, unsigned *out_nlumps,
                        unsigned char **out_payload)
{
    /* Treated as a single implicit "map": entry 0 of its own WPAK index. */
    return wpak_load(&s_bootpack, 0, arena, arena_bytes, out_hdrs, out_nlumps, out_payload);
}
