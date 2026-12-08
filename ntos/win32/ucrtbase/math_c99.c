/*
 * PROJECT:     NocturnalOS
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     C99 rounding and fenv functions (logic follows Wine msvcrt/math.c)
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

#include <math.h>
#include <float.h>
#include <fenv.h>
#include <errno.h>
#include <limits.h>

#if defined(_M_AMD64)
#include <xmmintrin.h>
#endif

/* musl error hook, errno only (MSVC leaves it alone on underflow) */
double math_error(int type, const char *name, double arg1, double arg2, double retval)
{
    (void)name; (void)arg1; (void)arg2;

    switch (type)
    {
        case _DOMAIN:
            errno = EDOM;
            break;
        case _SING:
        case _OVERFLOW:
            errno = ERANGE;
            break;
    }
    return retval;
}

long __cdecl lround(double x)
{
    double d = round(x);

    if (!(d >= (double)LONG_MIN && d < -(double)LONG_MIN))
    {
        errno = EDOM;
        return 0;
    }
    return (long)d;
}

long __cdecl lroundf(float x)
{
    float f = roundf(x);

    if (!(f >= (float)LONG_MIN && f < -(float)LONG_MIN))
    {
        errno = EDOM;
        return 0;
    }
    return (long)f;
}

long long __cdecl llround(double x)
{
    double d = round(x);

    if (!(d >= (double)LLONG_MIN && d < -(double)LLONG_MIN))
    {
        errno = EDOM;
        return 0;
    }
    return (long long)d;
}

long long __cdecl llroundf(float x)
{
    float f = roundf(x);

    if (!(f >= (float)LLONG_MIN && f < -(float)LLONG_MIN))
    {
        errno = EDOM;
        return 0;
    }
    return (long long)f;
}

/* out of range gives LLONG_MIN, same as cvtsd2si */
long long __cdecl llrint(double x)
{
    double d = rint(x);

    if (!(d >= (double)LLONG_MIN && d < -(double)LLONG_MIN))
        return LLONG_MIN;
    return (long long)d;
}

long long __cdecl llrintf(float x)
{
    float f = rintf(x);

    if (!(f >= (float)LLONG_MIN && f < -(float)LLONG_MIN))
        return LLONG_MIN;
    return (long long)f;
}

double __cdecl nearbyint(double x)
{
    fenv_t env;

    feholdexcept(&env);
    x = rint(x);
    fesetenv(&env);
    return x;
}

float __cdecl nearbyintf(float x)
{
    fenv_t env;

    feholdexcept(&env);
    x = rintf(x);
    fesetenv(&env);
    return x;
}

int __cdecl __fpe_flt_rounds(void)
{
    switch (_controlfp(0, 0) & _MCW_RC)
    {
        case _RC_CHOP: return 0;
        case _RC_NEAR: return 1;
        case _RC_UP: return 2;
        default: return 3;
    }
}

int __cdecl fegetround(void)
{
    return _controlfp(0, 0) & _MCW_RC;
}

int __cdecl fesetround(int round_mode)
{
    if (round_mode & ~_MCW_RC)
        return 1;
    _controlfp(round_mode, _MCW_RC);
    return 0;
}

int __cdecl fetestexcept(int excepts)
{
    return _statusfp() & excepts & FE_ALL_EXCEPT;
}

int __cdecl fegetexceptflag(fexcept_t *flags, int excepts)
{
    *flags = _statusfp() & excepts & FE_ALL_EXCEPT;
    return 0;
}

#if defined(_M_AMD64)

/* fenv_t uses the MSVC packing: each bit is stored as an x87 and an SSE copy */
#define FENV_INVALID     0x10000010
#define FENV_DENORMAL    0x20000020
#define FENV_ZERODIVIDE  0x08000008
#define FENV_OVERFLOW    0x04000004
#define FENV_UNDERFLOW   0x02000002
#define FENV_INEXACT     0x01000001
#define FENV_UP          0x80000200
#define FENV_DOWN        0x40000100
#define FENV_FTZ         0x00000400
#define FENV_DAZ         0x00000800

/* MXCSR flag bit i <-> mask bit i + 7 */
static const struct { unsigned int csr; unsigned long enc; int fe; } fe_bits[] =
{
    { 0x01, FENV_INVALID,    FE_INVALID },
    { 0x02, FENV_DENORMAL,   0 },
    { 0x04, FENV_ZERODIVIDE, FE_DIVBYZERO },
    { 0x08, FENV_OVERFLOW,   FE_OVERFLOW },
    { 0x10, FENV_UNDERFLOW,  FE_UNDERFLOW },
    { 0x20, FENV_INEXACT,    FE_INEXACT },
};

#define CSR_FLAGS 0x003f
#define CSR_MASKS 0x1f80
#define CSR_DAZ   0x0040
#define CSR_FTZ   0x8000

static unsigned int fe_to_csr(int excepts)
{
    unsigned int csr = 0;
    unsigned int i;

    for (i = 0; i < sizeof(fe_bits) / sizeof(fe_bits[0]); i++)
        if (fe_bits[i].fe & excepts) csr |= fe_bits[i].csr;
    return csr;
}

static unsigned long encode_bits(unsigned int bits)
{
    unsigned long enc = 0;
    unsigned int i;

    for (i = 0; i < sizeof(fe_bits) / sizeof(fe_bits[0]); i++)
        if (bits & fe_bits[i].csr) enc |= fe_bits[i].enc;
    return enc;
}

static unsigned long encode_ctl(unsigned int csr)
{
    unsigned long enc = encode_bits((csr & CSR_MASKS) >> 7);

    switch (csr & 0x6000)
    {
        case 0x2000: enc |= FENV_DOWN; break;
        case 0x4000: enc |= FENV_UP; break;
        case 0x6000: enc |= FENV_UP | FENV_DOWN; break;
    }
    if (csr & CSR_FTZ) enc |= FENV_FTZ;
    if (csr & CSR_DAZ) enc |= FENV_DAZ;
    return enc;
}

static int decode_bits(unsigned long enc, unsigned int *bits)
{
    unsigned int i;

    *bits = 0;
    for (i = 0; i < sizeof(fe_bits) / sizeof(fe_bits[0]); i++)
        if ((enc & fe_bits[i].enc) == fe_bits[i].enc) *bits |= fe_bits[i].csr;
    return encode_bits(*bits) == enc;
}

static int decode_ctl(unsigned long enc, unsigned int *csr)
{
    unsigned int masks;
    unsigned long rest = enc & ~(FENV_UP | FENV_DOWN | FENV_FTZ | FENV_DAZ);

    if (!decode_bits(rest, &masks))
        return 0;
    *csr = masks << 7;
    if ((enc & FENV_UP) == FENV_UP) *csr |= 0x4000;
    if ((enc & FENV_DOWN) == FENV_DOWN) *csr |= 0x2000;
    if (enc & FENV_FTZ) *csr |= CSR_FTZ;
    if (enc & FENV_DAZ) *csr |= CSR_DAZ;
    return encode_ctl(*csr) == enc;
}

int __cdecl fegetenv(fenv_t *env)
{
    unsigned int csr = _mm_getcsr();

    env->_Fe_ctl = encode_ctl(csr);
    env->_Fe_stat = encode_bits(csr & CSR_FLAGS);
    return 0;
}

int __cdecl fesetenv(const fenv_t *env)
{
    unsigned int ctl, stat;

    if (!env->_Fe_ctl && !env->_Fe_stat)
    {
        _mm_setcsr(CSR_MASKS);
        return 0;
    }
    if (!decode_ctl(env->_Fe_ctl, &ctl) || !decode_bits(env->_Fe_stat, &stat))
        return 1;
    _mm_setcsr(ctl | stat);
    return 0;
}

int __cdecl feholdexcept(fenv_t *env)
{
    fegetenv(env);
    _mm_setcsr((_mm_getcsr() & ~CSR_FLAGS) | CSR_MASKS);
    return 0;
}

int __cdecl feclearexcept(int excepts)
{
    _mm_setcsr(_mm_getcsr() & ~fe_to_csr(excepts));
    return 0;
}

int __cdecl fesetexceptflag(const fexcept_t *flags, int excepts)
{
    unsigned int csr = _mm_getcsr() & ~fe_to_csr(excepts);

    _mm_setcsr(csr | fe_to_csr(*flags & excepts));
    return 0;
}

#else

int __cdecl fegetenv(fenv_t *env)
{
    env->_Fe_ctl = _controlfp(0, 0) & (_MCW_EM | _MCW_RC);
    env->_Fe_stat = _statusfp() & FE_ALL_EXCEPT;
    return 0;
}

int __cdecl fesetenv(const fenv_t *env)
{
    /* FE_DFL_ENV or anything packed we cannot unpack: reset */
    if ((!env->_Fe_ctl && !env->_Fe_stat) || (env->_Fe_ctl & ~(_MCW_EM | _MCW_RC)))
    {
        _fpreset();
        return 0;
    }
    if (env->_Fe_stat)
        return 1;
    _clearfp();
    _controlfp(env->_Fe_ctl, _MCW_EM | _MCW_RC);
    return 0;
}

int __cdecl feholdexcept(fenv_t *env)
{
    fegetenv(env);
    _clearfp();
    _controlfp(_MCW_EM, _MCW_EM);
    return 0;
}

int __cdecl feclearexcept(int excepts)
{
    if (!(_statusfp() & ~excepts & FE_ALL_EXCEPT))
    {
        _clearfp();
        return 0;
    }
    return 1;
}

int __cdecl fesetexceptflag(const fexcept_t *flags, int excepts)
{
    return (*flags & excepts) ? 1 : feclearexcept(excepts);
}

#endif
