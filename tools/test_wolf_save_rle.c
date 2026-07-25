/* Host round-trip and ratio test for the save-game run coder.
 *
 * Compiles platform/wolf_save.c natively against a stub BIOS filesystem
 * (teststub/pcfx/filesys.h) and drives the encoder and decoder directly, so
 * the coder can be checked without a PC-FX. Every case must round-trip
 * byte-for-byte AND leave the decoder exactly exhausted.
 *
 *   cc -O1 -w -Iteststub -o /tmp/t tools/test_wolf_save_rle.c && /tmp/t
 *
 * The last two cases are the ones that justify the design: the same 9000
 * bytes of actor records, written record-major and column-major. See
 * platform/wolf_save.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../platform/wolf_save.c"

/* Drive the encoder/decoder directly, bypassing the BIOS device layer. */
static int roundtrip(const uint8_t *src, unsigned n, const char *what)
{
    static uint8_t back[400000];
    unsigned i;
    WSV_BeginSave();
    WSV_Put(src, n);
    enc_finish(&s_enc);
    if (s_enc.full) { printf("%-22s OVERFLOW at %u/%u in\n", what, s_enc.len, n); return 1; }

    memset(&s_dec, 0, sizeof s_dec);
    s_dec.in = s_enc.out; s_dec.len = s_enc.len;
    WSV_Get(back, n);
    if (s_dec.bad) { printf("%-22s DECODER FAULT\n", what); return 1; }
    for (i = 0; i < n; i++)
        if (back[i] != src[i]) { printf("%-22s MISMATCH at %u (%02x != %02x)\n", what, i, back[i], src[i]); return 1; }
    /* the decoder must be exactly exhausted */
    { uint8_t x; if (dec_byte(&s_dec, &x)) { printf("%-22s TRAILING DATA\n", what); return 1; } }
    printf("%-22s %7u -> %7u  (%5.1f%%)\n", what, n, s_enc.len, 100.0*s_enc.len/n);
    return 0;
}

int main(void)
{
    static uint8_t b[400000];
    unsigned i; int fail = 0;

    /* edge cases first */
    fail |= roundtrip((const uint8_t*)"", 0, "empty");
    fail |= roundtrip((const uint8_t*)"A", 1, "one byte");
    fail |= roundtrip((const uint8_t*)"AA", 2, "run of 2");
    fail |= roundtrip((const uint8_t*)"AAA", 3, "run of 3 (min)");
    for (i = 0; i < 130; i++) b[i] = 0x5A; fail |= roundtrip(b, 130, "run of 130 (max)");
    for (i = 0; i < 131; i++) b[i] = 0x5A; fail |= roundtrip(b, 131, "run of 131 (split)");
    for (i = 0; i < 128; i++) b[i] = (uint8_t)i; fail |= roundtrip(b, 128, "128 literals (max)");
    for (i = 0; i < 129; i++) b[i] = (uint8_t)i; fail |= roundtrip(b, 129, "129 literals");
    /* two-byte runs must fold into literals, not become records */
    for (i = 0; i < 200; i++) b[i] = (uint8_t)(i/2); fail |= roundtrip(b, 200, "runs of 2");
    /* incompressible: worst-case expansion */
    /* Incompressible input is where a run coder can only lose. 8000 random
       bytes must still round-trip, and must expand by no more than one
       control byte per 128 (0.8%). A full 8192 deliberately overflows the
       slot -- the cap firing there is the designed behaviour, not a fault. */
    srand(1); for (i = 0; i < 8000; i++) b[i] = (uint8_t)rand();
    fail |= roundtrip(b, 8000, "random, fits");
    srand(1); for (i = 0; i < 8192; i++) b[i] = (uint8_t)rand();
    WSV_BeginSave(); WSV_Put(b, 8192); enc_finish(&s_enc);
    printf("%-22s %7u -> %s\n", "random, overflows", 8192u,
           s_enc.full ? "refused (correct)" : "ACCEPTED - BUG");
    if (!s_enc.full) fail = 1;

    /* shapes that actually occur in a Wolf save */
    memset(b, 0, 8192); fail |= roundtrip(b, 8192, "actorat, all empty");
    for (i = 0; i < 4096; i++) b[i] = (i%64<2||i%64>61||i/64<2||i/64>61) ? 1 : 0;
    fail |= roundtrip(b, 4096, "tilemap, walled room");

    /* 150 objtype-sized records, column-major vs record-major, with the field
     * mix a real actor list has: constant fields, padding, varying coords */
    {
        enum { N = 150, S = 60 };
        static uint8_t recs[N*S];
        static uint8_t col[N*S];
        unsigned r, j, k = 0;
        srand(7);
        for (r = 0; r < N; r++) {
            uint8_t *p = recs + r*S;
            memset(p, 0, S);
            p[0] = 2;                                  /* active: constant     */
            p[4] = (uint8_t)(r < 120 ? 3 : 9);         /* obclass: few values  */
            p[8] = (uint8_t)rand(); p[9] = (uint8_t)(rand()&3);   /* state ptr */
            p[12] = 0x21;                              /* flags: mostly shared */
            p[24] = (uint8_t)rand(); p[25] = (uint8_t)(rand()&0x3f);  /* x     */
            p[28] = (uint8_t)rand(); p[29] = (uint8_t)(rand()&0x3f);  /* y     */
            p[44] = (uint8_t)(rand()&0xff);            /* angle                */
            p[46] = 25;                                /* hitpoints: shared    */
        }
        for (j = 0; j < S; j++) for (r = 0; r < N; r++) col[k++] = recs[r*S+j];
        fail |= roundtrip(recs, N*S, "actors, record-major");
        fail |= roundtrip(col,  N*S, "actors, COLUMN-major");
    }
    puts(fail ? "FAIL" : "all round-trips OK");
    return fail;
}
