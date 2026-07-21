// WL_UTILS.C

#include "wl_utils.h"


/*
===================
=
= safe_malloc
=
= Wrapper for malloc with a NULL check
=
===================
*/

void *safe_malloc (size_t size, const char *fname, uint32_t line)
{
    void *ptr;

    ptr = malloc(size);

    if (!ptr)
        Quit ("SafeMalloc: Out of memory at %s: line %u",fname,line);

    return ptr;
}


/* FixedMul is now platform/wolf_fixedmul.S (hand-scheduled V810 asm using
 * the native MUL instruction directly) -- v810-gcc 4.9.4 doesn't map this
 * function's (int64_t)a*b widening-multiply idiom to that native
 * instruction and calls libgcc's ___multi3 instead; see that file's header
 * comment for the profiler evidence. Declared in wl_utils.h as before. */

fixed FixedDiv (fixed a, fixed b)
{
	int64_t c = ((int64_t)a << FRACBITS) / (int64_t)b;

	return (fixed)c;
}

uint16_t ReadShort (void *ptr)
{
    unsigned value;
    byte     *work;

    work = ptr;
    value = work[0] | (work[1] << 8);

    return value;
}

uint32_t ReadLong (void *ptr)
{
    uint32_t value;
    byte     *work;

    work = ptr;
    value = work[0] | (work[1] << 8) | (work[2] << 16) | (work[3] << 24);

    return value;
}


/* PC-FX: no message-box dialog to pop -- there's no host OS. These are only
 * ever called from a handful of DOS-era CLI-arg error paths (see wl_main.c);
 * Quit()'s own fatal-error path (see id_vh.c-adjacent Quit implementation)
 * is what actually reports errors on this hardware. */
void Error (const char *string)
{
    (void)string;
}

void Help (const char *string)
{
    (void)string;
}
