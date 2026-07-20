// wl_fixmath.h
//
// PC-FX V810 port note: the v810-gcc toolchain's libgcc/libm ship NO
// double-precision soft-float routines at all (__adddf3/__muldf3/__divdf3/
// __floatsidf/__fixdfsi/__extendsfdf2/__truncdfsf2 are simply absent), and
// libm's sin/atan/atan2 internally depend on them, so *nothing* that touches
// `double` (including the "float" wrappers in newlib's mathfp, which widen
// to double internally) can link on this target. Wolf4SDL's handful of
// runtime trig calls (BuildTables/CalcProjection's tan/sin/atan and the
// several atan2-based "face this point" effects) are replaced by small
// self-contained fixed-point (Q16.16) approximations here -- integer-only,
// no libm, no double. This mirrors what the original DOS id Software Wolf3D
// did (fixed-point tables, no runtime FPU trig) rather than Wolf4SDL's later
// float convenience path.
//
// All angle results are returned in the engine's existing angle units:
// ANGLES (360, i.e. whole degrees) for the "face this point" helper used by
// Died/T_SchabbThrow/T_GiftThrow/T_FakeFire/A_StartDeathCam, and FINEANGLES
// (3600, i.e. tenths of a degree) for BuildTables/CalcProjection which need
// finer resolution to avoid visible per-column ray-angle aliasing.

#ifndef __WL_FIXMATH_H__
#define __WL_FIXMATH_H__

#include <stdint.h>

#define FXM_Q16         16
#define FXM_ONE         (1L << FXM_Q16)

// atan(x) in fixed-point degrees (Q16.16), valid for 0 <= x_q16 <= FXM_ONE
// (i.e. 0 <= x <= 1). Minimax-ish approximation, max error ~0.09 degrees:
//   atan(x) [rad] ~= (PI/4)*x - x*(x-1)*(0.2447 + 0.0663*x)
static inline int32_t FXM_AtanDeg_0to1 (int32_t x_q16)
{
    const int32_t PI_4_Q16   = 51472;   // (PI/4)  * 65536
    const int32_t C0_Q16     = 16037;   // 0.2447  * 65536
    const int32_t C1_Q16     = 4346;    // 0.0663  * 65536
    const int32_t RAD2DEG_Q16= 3755809; // (180/PI)* 65536

    int64_t x    = x_q16;
    int64_t term1 = (PI_4_Q16 * x) >> FXM_Q16;              // (PI/4)*x
    int64_t xm1   = x - FXM_ONE;                            // (x-1)
    int64_t inner = C0_Q16 + ((C1_Q16 * x) >> FXM_Q16);      // 0.2447+0.0663x
    int64_t term2 = (x * xm1) >> FXM_Q16;
    term2 = (term2 * inner) >> FXM_Q16;
    int64_t rad_q16 = term1 - term2;

    int64_t deg_q16 = (rad_q16 * RAD2DEG_Q16) >> FXM_Q16;
    return (int32_t) deg_q16;
}

// General atan2-style helper: returns the angle (0..359, engine ANGLES
// units) of the vector (dx,dy), measured the same way Wolf4SDL's
// `atan2(dy,dx)` + "wrap negative into 0..2PI" + "*ANGLES/(2PI)" idiom did
// at every one of its call sites (Died, T_SchabbThrow, T_GiftThrow,
// T_FakeFire, A_StartDeathCam all shared this exact pattern).
static inline int FXM_AngleOfVector (int32_t dx, int32_t dy)
{
    int32_t adx = dx < 0 ? -dx : dx;
    int32_t ady = dy < 0 ? -dy : dy;
    int32_t deg_q16; // 0..90*65536, angle of (adx,ady) from +x axis

    if (adx == 0 && ady == 0)
        return 0;

    if (adx >= ady)
    {
        // ratio = ady/adx in [0,1]
        int32_t ratio = (int32_t)(((int64_t) ady << FXM_Q16) / adx);
        deg_q16 = FXM_AtanDeg_0to1 (ratio);
    }
    else
    {
        // ratio = adx/ady in [0,1); angle = 90 - atan(ratio)
        int32_t ratio = (int32_t)(((int64_t) adx << FXM_Q16) / ady);
        deg_q16 = (90L << FXM_Q16) - FXM_AtanDeg_0to1 (ratio);
    }

    // Fold quadrant back in (dx,dy signs), matching atan2(dy,dx) convention.
    if (dx >= 0 && dy >= 0)
        ; // quadrant 1, deg_q16 already correct (0..90)
    else if (dx < 0 && dy >= 0)
        deg_q16 = (180L << FXM_Q16) - deg_q16;
    else if (dx < 0 && dy < 0)
        deg_q16 = (180L << FXM_Q16) + deg_q16;
    else
        deg_q16 = (360L << FXM_Q16) - deg_q16;

    int deg = (int)(deg_q16 >> FXM_Q16);
    if (deg >= 360) deg -= 360;
    if (deg < 0) deg += 360;
    return deg;
}

// GLOBAL1(65536)-scaled sin(x), where H = x in hundredths of a degree
// (0 <= H <= 18000, i.e. 0..180 degrees). Bhaskara I's ~7th-century
// rational sine approximation, max error ~0.2%:
//   sin(x deg) ~= 4*x*(180-x) / (40500 - x*(180-x))
// Reformulated in integer H to avoid any fractional-degree loss; used both
// to seed BuildTables' sintable/costable/finetangent (replacing runtime
// sin()/tan()) at whatever resolution the caller needs (whole degrees for
// sintable, tenths of a degree for finetangent).
static inline int32_t FXM_SinHDeg_GLOBAL1 (int32_t H)
{
    if (H < 0) H = 0;
    if (H > 18000) H = 18000;
    int64_t Hp  = (int64_t) H * (18000 - H);
    int64_t num = 262144LL * Hp;              // 4 * GLOBAL1 * Hp
    int64_t den = 405000000LL - Hp;           // 40500 * 10000 - Hp
    if (den <= 0) den = 1;
    return (int32_t)(num / den);
}

// cos(x deg), same H convention, via cos(x) = sin(90-x).
static inline int32_t FXM_CosHDeg_GLOBAL1 (int32_t H)
{
    return FXM_SinHDeg_GLOBAL1 (9000 - H);
}

#endif // __WL_FIXMATH_H__
