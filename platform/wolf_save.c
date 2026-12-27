/* wolf_save.c -- saved games in the PC-FX's 32 KB backup RAM (see wolf_save.h). */

#include <string.h>

#include <pcfx/filesys.h>

#include "wolf_save.h"

/* ------------------------------------------------------------ BIOS device --
 * Modelled on doom-pcfx's platform/pcfx_save.c. The BIOS filesystem
 * dispatcher needs scratch space of its own; filesys.h documents a 1024-byte
 * minimum but the real BIOS rejects anything under ~6 KiB with "out of BIOS
 * heap" (-30) -- doom-pcfx measured it succeeding at 6144 and failing at
 * 4096, and shipped 8 KiB for margin. This port takes the measured floor
 * instead: it writes a few KB where doom writes tens, and the 2 KiB buys back
 * heap the V810 does not have to spare (see the RAM note below).
 *
 * Static rather than malloc'd: this port's heap grows toward the same ~54 KB
 * gap below the stack that .bss is measured against, and a static array is
 * the version the linker's RAM-overflow ASSERT (platform/pcfx_hot.ld) can
 * actually see. */
#define FS_HEAP_BYTES 6144
static uint8_t s_fs_heap[FS_HEAP_BYTES];

/* Slot payloads pass through here in compressed form. One buffer serves both
 * directions -- a save and a load are never in flight together -- and nothing
 * in this file ever materializes the ~28 KB plaintext image. */
static uint8_t s_buf[WSV_SLOT_BYTES];

/* Header written ahead of the payload in each slot's file. */
#define WSV_MAGIC0 'W'
#define WSV_MAGIC1 'S'
#define WSV_MAGIC2 'V'
#define WSV_MAGIC3 '1'
#define WSV_HDR_BYTES 44          /* magic4 + plain4 + comp4 + name32 */

typedef struct {
    uint8_t  magic[4];
    uint32_t plain_bytes;         /* pre-RLE length, a sanity check on decode */
    uint32_t comp_bytes;
    char     name[WSV_NAME_BYTES];
} wsv_header;

/* Directory cache, refilled by WSV_Refresh(). */
static int  s_used[WSV_NUM_SLOTS];
static char s_name[WSV_NUM_SLOTS][WSV_NAME_BYTES + 1];

/* "/SRAM/WOLFFX/WOLFFX0.SAV" -- per-game parent directory as retail PC-FX
 * BackupRAM expects (files must not sit directly in the volume root). */
#define WSV_SAVE_DIR "/SRAM/WOLFFX"
static void slot_path(char *dst, int slot)
{
    static const char stem[] = WSV_SAVE_DIR "/WOLFFX0.SAV";
    memcpy(dst, stem, sizeof stem);
    dst[sizeof(WSV_SAVE_DIR) + 6] = (char)('0' + slot);
}

/* Legacy root-level path ("/SRAM/WOLFFX0.SAV") for one-time migration. */
static void old_slot_path(char *dst, int slot)
{
    static const char stem[] = "/SRAM/WOLFFX0.SAV";
    memcpy(dst, stem, sizeof stem);
    dst[12] = (char)('0' + slot);
}

static int fs_up(void)
{
    /* Re-run the dispatcher init on every entry rather than caching a
     * one-shot ready flag. This port streams whole map packs off the CD
     * through libpcfx's own SCSI path, bypassing the BIOS entirely, which
     * leaves the BIOS fileio state disturbed enough that a later BackupRAM
     * open can fail (doom-pcfx observed BIOS -22 on the second load after a
     * level reload). A fresh filesys_init before each access re-establishes
     * it, so saving keeps working across level loads. */
    return filesys_init(s_fs_heap, FS_HEAP_BYTES);
}

__attribute__((section(".wolf_cold.WSV_Strerror")))
const char *WSV_Strerror(int rc)
{
    if (rc == WSV_ERR_TOO_BIG) return "SAVE TOO LARGE";
    if (rc == WSV_ERR_CORRUPT) return "SAVE CORRUPT";
    if (rc == WSV_ERR_EMPTY)   return "SLOT EMPTY";
    return filesys_strerror(rc);
}

/* Header/bounds check shared by read_header, migrate_old_slot and WSV_BeginLoad. */
static int hdr_valid(const wsv_header *hdr, u32 max_comp)
{
    if (hdr->magic[0] != WSV_MAGIC0 || hdr->magic[1] != WSV_MAGIC1 ||
        hdr->magic[2] != WSV_MAGIC2 || hdr->magic[3] != WSV_MAGIC3)
        return 0;
    return hdr->comp_bytes != 0 && hdr->comp_bytes <= max_comp;
}

/* 1: the file reads back as these bytes. */
static int reads_back(const char *p, const void *src, u32 len) {
    uint8_t b[64];
    u32 at, n, i;
    int fd = filesys_open(p, FILESYS_OPEN_READ), ok = fd >= 0;
    if (!ok) return 0;
    for (at = 0; ok && at < len; at += n) {
        n = len - at < sizeof b ? len - at : (u32)sizeof b;
        ok = filesys_read(fd, b, n) == (int)n;
        for (i = 0; ok && i < n; i++) ok = b[i] == ((const uint8_t *)src)[at + i];
    }
    filesys_close(fd);
    return ok;
}
static int exists(const char *p) {
    int fd = filesys_open(p, FILESYS_OPEN_READ);
    if (fd >= 0) filesys_close(fd);
    return fd >= 0;
}
/* The file from before there was a directory, to where it belongs now. The old one goes only when the new one reads back the same; else (no room)
 * it stays in use, and nothing is left at the new path that would hide it. A broken file there is removed first: the BIOS goes astray writing
 * over an empty one without a block. */
static void move_old(const char *dir, const char *p, const char *oldp, const void *src, u32 len) {
    int rc = filesys_mkdir(dir);
    if (rc < 0 && rc != FILESYS_ERR_ALREADY_EXISTS) return;
    filesys_remove(p);
    if (filesys_save_file(p, src, len) >= 0 && reads_back(p, src, len)) filesys_remove(oldp);
    else filesys_remove(p);
}
/* Writes the file; with no room for a new one, over the old one where that is still in use. */
static int store_file(const char *dir, const char *p, const char *oldp, const void *src, u32 len) {
    int rc = filesys_mkdir(dir);
    if (rc >= 0 || rc == FILESYS_ERR_ALREADY_EXISTS) {
        const int had = exists(p);
        rc = filesys_save_file(p, src, len);
        if (rc >= 0 || had) return rc;
        filesys_remove(p);
    }
    return exists(oldp) ? filesys_save_file(oldp, src, len) : rc;
}

/* A valid legacy root-level slot into s_buf (idle during refresh and load entry), and moved into /SRAM/WOLFFX/ if there is room.
 * 0, its byte count in *got_out; negative: there is none. */
static int migrate_old_slot(int slot, u32 *got_out)
{
    char oldp[32], newp[32];
    u32 got = 0;
    int rc;

    old_slot_path(oldp, slot);
    rc = filesys_load_file(oldp, s_buf, WSV_SLOT_BYTES, &got);
    if (rc < 0)
        return rc;
    if (got < WSV_HDR_BYTES || !hdr_valid((const wsv_header *)s_buf, got - WSV_HDR_BYTES))
        return WSV_ERR_CORRUPT;

    slot_path(newp, slot);
    move_old(WSV_SAVE_DIR, newp, oldp, s_buf, got);
    if (got_out) *got_out = got;
    return 0;
}

/* Read just the header of one slot. Deliberately open/read/close rather than
 * filesys_load_file: the directory scan wants 44 bytes, not the whole 6 KB
 * payload, three times over at boot. */
static int read_header(int slot, wsv_header *hdr)
{
    char path[32];
    int fd, got;

    slot_path(path, slot);
    fd = filesys_open(path, FILESYS_OPEN_READ);
    if (fd < 0)
        return fd;

    got = filesys_read(fd, hdr, WSV_HDR_BYTES);
    filesys_close(fd);

    if (got != WSV_HDR_BYTES || !hdr_valid(hdr, WSV_SLOT_BYTES))
        return WSV_ERR_CORRUPT;

    return 0;
}

int WSV_Refresh(void)
{
    int rc, slot;

    for (slot = 0; slot < WSV_NUM_SLOTS; slot++)
    {
        s_used[slot] = 0;
        s_name[slot][0] = 0;
    }

    rc = fs_up();
    if (rc < 0)
        return rc;

    for (slot = 0; slot < WSV_NUM_SLOTS; slot++)
    {
        wsv_header hdr;
        int hrc = read_header(slot, &hdr);

        if (hrc < 0)                      /* missing or broken */
        {
            if (migrate_old_slot(slot, 0) == 0)
            {
                const wsv_header *mh = (const wsv_header *)s_buf;
                s_used[slot] = 1;
                memcpy(s_name[slot], mh->name, WSV_NAME_BYTES);
                s_name[slot][WSV_NAME_BYTES] = 0;
            }
            continue;
        }
        s_used[slot] = 1;
        memcpy(s_name[slot], hdr.name, WSV_NAME_BYTES);
        s_name[slot][WSV_NAME_BYTES] = 0;
    }

    return 0;
}

__attribute__((section(".wolf_cold_hd.WSV_SlotUsed")))
int WSV_SlotUsed(int slot)
{
    if (slot < 0 || slot >= WSV_NUM_SLOTS)
        return 0;
    return s_used[slot];
}

const char *WSV_SlotName(int slot)
{
    if (slot < 0 || slot >= WSV_NUM_SLOTS || !s_used[slot])
        return "";
    return s_name[slot];
}

int WSV_Delete(int slot)
{
    char path[32];
    int rc;

    if (slot < 0 || slot >= WSV_NUM_SLOTS)
        return WSV_ERR_EMPTY;

    rc = fs_up();
    if (rc < 0)
        return rc;

    old_slot_path(path, slot);        /* (still there when there was no room to move it) */
    filesys_remove(path);
    slot_path(path, slot);
    rc = filesys_remove(path);
    if (rc >= 0)
    {
        s_used[slot] = 0;
        s_name[slot][0] = 0;
    }
    return rc;
}

/* --------------------------------------------------------------- RLE codec --
 * PackBits-style, byte oriented, streaming in both directions.
 *
 *   control C < 0x80 : C + 1 literal bytes follow          (1..128)
 *   control C >= 0x80: one value byte follows, repeated
 *                      C - 0x80 + 3 times                  (3..130)
 *
 * Runs of one or two identical bytes go through the literal path, so the
 * coder never expands input by more than one control byte per 128 -- worst
 * case 0.8%, which the slot cap absorbs. Runs longer than 130 split into
 * consecutive repeat records; the actor-at grid's 8 KB of zeroes costs 126
 * bytes that way, which is close enough to free.
 *
 * The encoder's whole state is one 128-byte literal buffer plus a run
 * counter, and the decoder's is a count and a value. That is the point: no
 * window means no plaintext staging buffer, and this port has no RAM for one. */
#define RLE_MAX_LIT   128u
#define RLE_MIN_RUN   3u
#define RLE_MAX_RUN   130u

typedef struct {
    uint8_t *out;
    unsigned cap;
    unsigned len;
    unsigned plain;               /* bytes fed in, for the header's sanity check */
    int      full;                /* set once out of room; every later put no-ops */

    uint8_t  lit[RLE_MAX_LIT];
    unsigned litn;
    uint8_t  runval;
    unsigned runn;
} rle_enc;

typedef struct {
    const uint8_t *in;
    unsigned len;
    unsigned pos;
    unsigned litrem;              /* literals left in the current record */
    unsigned runrem;              /* repeats left in the current record  */
    uint8_t  runval;
    int      bad;                 /* set on a truncated/corrupt stream    */
} rle_dec;

static void enc_byte(rle_enc *e, uint8_t b)
{
    if (e->len >= e->cap) { e->full = 1; return; }
    e->out[e->len++] = b;
}

static void enc_flush_lits(rle_enc *e)
{
    unsigned i;
    if (!e->litn)
        return;
    enc_byte(e, (uint8_t)(e->litn - 1u));         /* C < 0x80: litn <= 128 */
    for (i = 0; i < e->litn; i++)
        enc_byte(e, e->lit[i]);
    e->litn = 0;
}

static void enc_lit(rle_enc *e, uint8_t b)
{
    e->lit[e->litn++] = b;
    if (e->litn == RLE_MAX_LIT)
        enc_flush_lits(e);
}

/* Retire the pending run: long enough to be worth a repeat record, or short
 * enough to fold back into the literal buffer. */
static void enc_flush_run(rle_enc *e)
{
    if (!e->runn)
        return;
    if (e->runn >= RLE_MIN_RUN)
    {
        enc_flush_lits(e);
        enc_byte(e, (uint8_t)(0x80u + (e->runn - RLE_MIN_RUN)));
        enc_byte(e, e->runval);
    }
    else
    {
        unsigned i;
        for (i = 0; i < e->runn; i++)
            enc_lit(e, e->runval);
    }
    e->runn = 0;
}

static void enc_push(rle_enc *e, uint8_t b)
{
    e->plain++;
    if (e->runn && b == e->runval && e->runn < RLE_MAX_RUN)
    {
        e->runn++;
        return;
    }
    enc_flush_run(e);
    e->runval = b;
    e->runn   = 1;
}

static void enc_finish(rle_enc *e)
{
    enc_flush_run(e);
    enc_flush_lits(e);
}

static int dec_byte(rle_dec *d, uint8_t *out)
{
    if (d->bad)
        return 0;

    if (!d->litrem && !d->runrem)
    {
        uint8_t c;
        if (d->pos >= d->len) { d->bad = 1; return 0; }
        c = d->in[d->pos++];
        if (c < 0x80u)
            d->litrem = (unsigned)c + 1u;
        else
        {
            if (d->pos >= d->len) { d->bad = 1; return 0; }
            d->runrem = (unsigned)(c - 0x80u) + RLE_MIN_RUN;
            d->runval = d->in[d->pos++];
        }
    }

    if (d->litrem)
    {
        if (d->pos >= d->len) { d->bad = 1; return 0; }
        d->litrem--;
        *out = d->in[d->pos++];
        return 1;
    }

    d->runrem--;
    *out = d->runval;
    return 1;
}

/* ------------------------------------------------------------ the streams -- */
static rle_enc s_enc;
static rle_dec s_dec;

void WSV_BeginSave(void)
{
    memset(&s_enc, 0, sizeof s_enc);
    s_enc.out = s_buf + WSV_HDR_BYTES;      /* leave room for the header */
    s_enc.cap = WSV_SLOT_BYTES - WSV_HDR_BYTES;
}

void WSV_Put(const void *src, unsigned bytes)
{
    const uint8_t *p = (const uint8_t *)src;
    while (bytes--)
        enc_push(&s_enc, *p++);
}

void WSV_PutColumns(const void *base, unsigned n, unsigned stride, unsigned nbytes)
{
    const uint8_t *b = (const uint8_t *)base;
    unsigned j, i;
    for (j = 0; j < nbytes; j++)
        for (i = 0; i < n; i++)
            enc_push(&s_enc, b[i * stride + j]);
}

void WSV_PutColumnsPtr(void *const *recs, unsigned n, unsigned nbytes)
{
    unsigned j, i;
    for (j = 0; j < nbytes; j++)
        for (i = 0; i < n; i++)
            enc_push(&s_enc, ((const uint8_t *)recs[i])[j]);
}

int WSV_EndSave(int slot, const char *name)
{
    wsv_header *hdr = (wsv_header *)s_buf;
    char path[32], oldp[32];
    unsigned n;
    int rc;

    if (slot < 0 || slot >= WSV_NUM_SLOTS)
        return WSV_ERR_EMPTY;

    enc_finish(&s_enc);
    if (s_enc.full)
        return WSV_ERR_TOO_BIG;

    hdr->magic[0] = WSV_MAGIC0;
    hdr->magic[1] = WSV_MAGIC1;
    hdr->magic[2] = WSV_MAGIC2;
    hdr->magic[3] = WSV_MAGIC3;
    hdr->plain_bytes = s_enc.plain;
    hdr->comp_bytes  = s_enc.len;

    memset(hdr->name, 0, WSV_NAME_BYTES);
    for (n = 0; n < WSV_NAME_BYTES && name[n]; n++)
        hdr->name[n] = name[n];

    rc = fs_up();
    if (rc < 0)
        return rc;

    slot_path(path, slot);
    old_slot_path(oldp, slot);
    rc = store_file(WSV_SAVE_DIR, path, oldp, s_buf, WSV_HDR_BYTES + s_enc.len);
    if (rc < 0)
        return rc;

    s_used[slot] = 1;
    memcpy(s_name[slot], hdr->name, WSV_NAME_BYTES);
    s_name[slot][WSV_NAME_BYTES] = 0;
    return 0;
}

int WSV_BeginLoad(int slot)
{
    const wsv_header *hdr = (const wsv_header *)s_buf;
    char path[32];
    u32 got = 0;                            /* libpcfx's width, not unsigned */
    int rc;

    memset(&s_dec, 0, sizeof s_dec);
    s_dec.bad = 1;                          /* until the payload is in hand */

    if (slot < 0 || slot >= WSV_NUM_SLOTS)
        return WSV_ERR_EMPTY;

    rc = fs_up();
    if (rc < 0)
        return rc;

    slot_path(path, slot);
    rc = filesys_load_file(path, s_buf, WSV_SLOT_BYTES, &got);
    if (rc < 0 || got < WSV_HDR_BYTES || !hdr_valid(hdr, got - WSV_HDR_BYTES))
    {
        rc = migrate_old_slot(slot, &got);
        if (rc < 0)
            return rc;
    }

    s_dec.in  = s_buf + WSV_HDR_BYTES;
    s_dec.len = hdr->comp_bytes;
    s_dec.pos = 0;
    s_dec.bad = 0;
    return 0;
}

void WSV_Get(void *dst, unsigned bytes)
{
    uint8_t *p = (uint8_t *)dst;
    while (bytes--)
    {
        uint8_t b = 0;
        dec_byte(&s_dec, &b);
        *p++ = b;
    }
}

__attribute__((section(".wolf_cold_q0.WSV_GetColumns")))
void WSV_GetColumns(void *base, unsigned n, unsigned stride, unsigned nbytes)
{
    uint8_t *b = (uint8_t *)base;
    unsigned j, i;
    for (j = 0; j < nbytes; j++)
        for (i = 0; i < n; i++)
        {
            uint8_t v = 0;
            dec_byte(&s_dec, &v);
            b[i * stride + j] = v;
        }
}

__attribute__((section(".wolf_cold_q0.WSV_GetColumnsPtr")))
void WSV_GetColumnsPtr(void *const *recs, unsigned n, unsigned nbytes)
{
    unsigned j, i;
    for (j = 0; j < nbytes; j++)
        for (i = 0; i < n; i++)
        {
            uint8_t v = 0;
            dec_byte(&s_dec, &v);
            ((uint8_t *)recs[i])[j] = v;
        }
}

__attribute__((section(".wolf_cold_q0.WSV_EndLoad")))
int WSV_EndLoad(void)
{
    return s_dec.bad ? WSV_ERR_CORRUPT : 0;
}
