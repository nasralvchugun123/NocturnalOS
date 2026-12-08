/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SSE2 and AVX2 building blocks of the pixel loops
 * FILE:        win32ss/gdi/eng/simdops.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 *
 * The SSE2 half is plain x86-64: XMM registers with SSE encodings are kept
 * across interrupts (trap frame) and calls (ABI) in any thread.
 *
 * The AVX2 half only goes into functions marked GRE_AVX2 and those only ever
 * run where the upper halves of the YMM registers survive a context switch:
 * in a thread that saved its extended state (KeSaveExtendedProcessorState),
 * or in a user thread inside a system call (GreCanUseAvx2). GCC ends every
 * such function with VZEROUPPER, so the state goes back to its initial value
 * and the next context switch does not even have to save it.
 *
 * GCC's own intrinsic headers are not reachable (-nostdinc), so this is done
 * with vector extensions and the builtins they are made of.
 */

#pragma once

#if defined(__GNUC__) && !defined(__clang__) && defined(__x86_64__)

#define GRE_HAVE_SIMD 1

typedef char               gre_v16i8   __attribute__((__vector_size__(16)));
typedef short              gre_v8i16   __attribute__((__vector_size__(16)));
typedef unsigned short     gre_v8u16   __attribute__((__vector_size__(16)));
typedef int                gre_v4i32   __attribute__((__vector_size__(16)));
typedef unsigned int       gre_v4u32   __attribute__((__vector_size__(16)));
typedef long long          gre_v2i64   __attribute__((__vector_size__(16)));
typedef unsigned int       gre_v4u32_u __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));
typedef unsigned short     gre_v8u16_u __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));
typedef long long          gre_v2i64_u __attribute__((__vector_size__(16), __aligned__(1), __may_alias__));

typedef char               gre_v32i8   __attribute__((__vector_size__(32)));
typedef short              gre_v16i16  __attribute__((__vector_size__(32)));
typedef unsigned short     gre_v16u16  __attribute__((__vector_size__(32)));
typedef int                gre_v8i32   __attribute__((__vector_size__(32)));
typedef unsigned int       gre_v8u32   __attribute__((__vector_size__(32)));
typedef long long          gre_v4i64   __attribute__((__vector_size__(32)));
typedef unsigned int       gre_v8u32_u __attribute__((__vector_size__(32), __aligned__(1), __may_alias__));

typedef unsigned int       gre_u32_u   __attribute__((__aligned__(1), __may_alias__));
typedef unsigned long long gre_u64_u   __attribute__((__aligned__(1), __may_alias__));

#define GRE_SSE_INLINE  static __inline__ __attribute__((__always_inline__))
#define GRE_AVX2        __attribute__((__target__("avx2")))
#define GRE_AVX2_INLINE static __inline__ __attribute__((__always_inline__, __target__("avx2")))

/* SSE2, four pixels **********************************************************/

GRE_SSE_INLINE gre_v4u32 GreSseLoad(const void *pv)
{
    return *(const gre_v4u32_u *)pv;
}

GRE_SSE_INLINE void GreSseStore(void *pv, gre_v4u32 v)
{
    *(gre_v4u32_u *)pv = v;
}

GRE_SSE_INLINE gre_v4u32 GreSseSet1(unsigned int ul)
{
    return (gre_v4u32){ ul, ul, ul, ul };
}

/* Pixels 0-1 and 2-3 with every byte in a 16 bit lane */
GRE_SSE_INLINE gre_v8u16 GreSseLo(gre_v4u32 v)
{
    return (gre_v8u16)__builtin_ia32_punpcklbw128((gre_v16i8)v, (gre_v16i8){ 0 });
}

GRE_SSE_INLINE gre_v8u16 GreSseHi(gre_v4u32 v)
{
    return (gre_v8u16)__builtin_ia32_punpckhbw128((gre_v16i8)v, (gre_v16i8){ 0 });
}

/* Back to bytes, anything above 255 becomes 255 */
GRE_SSE_INLINE gre_v4u32 GreSsePack(gre_v8u16 vLo, gre_v8u16 vHi)
{
    return (gre_v4u32)__builtin_ia32_packuswb128((gre_v8i16)vLo, (gre_v8i16)vHi);
}

/* x / 255 rounded, x <= 65025 (DWM_MUL255) */
GRE_SSE_INLINE gre_v8u16 GreSseDiv255Round(gre_v8u16 v)
{
    v += (unsigned short)128;
    return (v + (v >> 8)) >> 8;
}

/* x / 255 truncated, x <= 65025 */
GRE_SSE_INLINE gre_v8u16 GreSseDiv255Trunc(gre_v8u16 v)
{
    return (v + (unsigned short)1 + (v >> 8)) >> 8;
}

GRE_SSE_INLINE gre_v8u16 GreSseMulHi(gre_v8u16 a, gre_v8u16 b)
{
    return (gre_v8u16)__builtin_ia32_pmulhuw128((gre_v8i16)a, (gre_v8i16)b);
}

/* The 16 bit lane 3 of every pixel in all four of its lanes */
GRE_SSE_INLINE gre_v8u16 GreSseSplatAlpha(gre_v8u16 v)
{
    return (gre_v8u16)__builtin_ia32_pshufhw(__builtin_ia32_pshuflw((gre_v8i16)v, 0xFF), 0xFF);
}

GRE_SSE_INLINE gre_v4u32 GreSseSelect(gre_v4u32 vMask, gre_v4u32 vYes, gre_v4u32 vNo)
{
    return (vMask & vYes) | (~vMask & vNo);
}

/* Bytes 0-2 of the new pixels, byte 3 of the old ones */
GRE_SSE_INLINE gre_v4u32 GreSseKeepAlpha(gre_v4u32 vNew, gre_v4u32 vOld)
{
    return (vNew & 0x00FFFFFFu) | (vOld & 0xFF000000u);
}

/* Bytes 0 and 2 swapped: RGB <-> BGR, as EXLATEOBJ_iXlateRGBtoBGR */
GRE_SSE_INLINE gre_v4u32 GreSseSwapRB(gre_v4u32 v)
{
    return (v & 0xFF00FF00u) | ((v >> 16) & 0x000000FFu) | ((v & 0x000000FFu) << 16);
}

/* One bit per byte, as PMOVMSKB */
GRE_SSE_INLINE int GreSseMoveMask(gre_v4u32 v)
{
    return __builtin_ia32_pmovmskb128((gre_v16i8)v);
}

/* Each of four mask bytes in all four bytes of its pixel */
GRE_SSE_INLINE gre_v4u32 GreSseSpread4(unsigned int ulMask4)
{
    gre_v16i8 v = (gre_v16i8)(gre_v4u32){ ulMask4, 0, 0, 0 };

    v = __builtin_ia32_punpcklbw128(v, v);
    return (gre_v4u32)__builtin_ia32_punpcklwd128((gre_v8i16)v, (gre_v8i16)v);
}

/* Four rows of four pixels into four columns */
GRE_SSE_INLINE void GreSseTranspose4(gre_v4u32 *v)
{
    gre_v4i32 t0 = __builtin_ia32_punpckldq128((gre_v4i32)v[0], (gre_v4i32)v[1]);
    gre_v4i32 t1 = __builtin_ia32_punpckldq128((gre_v4i32)v[2], (gre_v4i32)v[3]);
    gre_v4i32 t2 = __builtin_ia32_punpckhdq128((gre_v4i32)v[0], (gre_v4i32)v[1]);
    gre_v4i32 t3 = __builtin_ia32_punpckhdq128((gre_v4i32)v[2], (gre_v4i32)v[3]);

    v[0] = (gre_v4u32)__builtin_ia32_punpcklqdq128((gre_v2i64)t0, (gre_v2i64)t1);
    v[1] = (gre_v4u32)__builtin_ia32_punpckhqdq128((gre_v2i64)t0, (gre_v2i64)t1);
    v[2] = (gre_v4u32)__builtin_ia32_punpcklqdq128((gre_v2i64)t2, (gre_v2i64)t3);
    v[3] = (gre_v4u32)__builtin_ia32_punpckhqdq128((gre_v2i64)t2, (gre_v2i64)t3);
}

GRE_SSE_INLINE gre_v8u16 GreSseSet1W(unsigned short us)
{
    return (gre_v8u16){ us, us, us, us, us, us, us, us };
}

GRE_SSE_INLINE gre_v4u32 GreSseSpreadMask(const unsigned char *pj)
{
    return GreSseSpread4(*(const gre_u32_u *)pj);
}

/* One pixel's four 16 bit lanes in every pixel */
GRE_SSE_INLINE gre_v8u16 GreSseSetPix4W(unsigned short a, unsigned short b, unsigned short c, unsigned short d)
{
    return (gre_v8u16){ a, b, c, d, a, b, c, d };
}

/* Four 16 bit lanes a pixel, in the order of Lo and Hi */
GRE_SSE_INLINE gre_v8u16 GreSseLoadMulLo(const unsigned short *pus)
{
    return *(const gre_v8u16_u *)pus;
}

GRE_SSE_INLINE gre_v8u16 GreSseLoadMulHi(const unsigned short *pus)
{
    return *(const gre_v8u16_u *)(pus + 8);
}

/* SSE4.1 with SSSE3, four pixels: the byte shuffle and the blend take one
 * instruction where SSE2 needs two to five ************************************/

#define GRE_SSE41        __attribute__((__target__("sse4.1")))
#define GRE_SSE41_INLINE static __inline__ __attribute__((__always_inline__, __target__("sse4.1")))

GRE_SSE41_INLINE gre_v8u16 GreSse41SplatAlpha(gre_v8u16 v)
{
    const gre_v16i8 vCtl = { 6, 7, 6, 7, 6, 7, 6, 7, 14, 15, 14, 15, 14, 15, 14, 15 };

    return (gre_v8u16)__builtin_ia32_pshufb128((gre_v16i8)v, vCtl);
}

GRE_SSE41_INLINE gre_v4u32 GreSse41Select(gre_v4u32 vMask, gre_v4u32 vYes, gre_v4u32 vNo)
{
    return (gre_v4u32)__builtin_ia32_pblendvb128((gre_v16i8)vNo, (gre_v16i8)vYes, (gre_v16i8)vMask);
}

GRE_SSE41_INLINE gre_v4u32 GreSse41SwapRB(gre_v4u32 v)
{
    const gre_v16i8 vCtl = { 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15 };

    return (gre_v4u32)__builtin_ia32_pshufb128((gre_v16i8)v, vCtl);
}

GRE_SSE41_INLINE gre_v4u32 GreSse41SpreadMask(const unsigned char *pj)
{
    const gre_v16i8 vCtl = { 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3 };

    return (gre_v4u32)__builtin_ia32_pshufb128((gre_v16i8)(gre_v4u32){ *(const gre_u32_u *)pj, 0, 0, 0 }, vCtl);
}

/* AVX2, eight pixels *********************************************************/

/* The byte operations work on each 128 bit half on its own: Lo has pixels
 * 0-1 and 4-5, Hi 2-3 and 6-7, and Pack puts them back where they were */

GRE_AVX2_INLINE gre_v8u32 GreAvxLoad(const void *pv)
{
    return *(const gre_v8u32_u *)pv;
}

GRE_AVX2_INLINE void GreAvxStore(void *pv, gre_v8u32 v)
{
    *(gre_v8u32_u *)pv = v;
}

GRE_AVX2_INLINE gre_v8u32 GreAvxSet1(unsigned int ul)
{
    return (gre_v8u32){ ul, ul, ul, ul, ul, ul, ul, ul };
}

GRE_AVX2_INLINE gre_v16u16 GreAvxSet1W(unsigned short us)
{
    return (gre_v16u16){ us, us, us, us, us, us, us, us, us, us, us, us, us, us, us, us };
}

GRE_AVX2_INLINE gre_v16u16 GreAvxLo(gre_v8u32 v)
{
    return (gre_v16u16)__builtin_ia32_punpcklbw256((gre_v32i8)v, (gre_v32i8){ 0 });
}

GRE_AVX2_INLINE gre_v16u16 GreAvxHi(gre_v8u32 v)
{
    return (gre_v16u16)__builtin_ia32_punpckhbw256((gre_v32i8)v, (gre_v32i8){ 0 });
}

GRE_AVX2_INLINE gre_v8u32 GreAvxPack(gre_v16u16 vLo, gre_v16u16 vHi)
{
    return (gre_v8u32)__builtin_ia32_packuswb256((gre_v16i16)vLo, (gre_v16i16)vHi);
}

GRE_AVX2_INLINE gre_v16u16 GreAvxDiv255Round(gre_v16u16 v)
{
    v += (unsigned short)128;
    return (v + (v >> 8)) >> 8;
}

GRE_AVX2_INLINE gre_v16u16 GreAvxDiv255Trunc(gre_v16u16 v)
{
    return (v + (unsigned short)1 + (v >> 8)) >> 8;
}

GRE_AVX2_INLINE gre_v16u16 GreAvxMulHi(gre_v16u16 a, gre_v16u16 b)
{
    return (gre_v16u16)__builtin_ia32_pmulhuw256((gre_v16i16)a, (gre_v16i16)b);
}

GRE_AVX2_INLINE gre_v16u16 GreAvxSplatAlpha(gre_v16u16 v)
{
    const gre_v32i8 vCtl = { 6, 7, 6, 7, 6, 7, 6, 7, 14, 15, 14, 15, 14, 15, 14, 15,
                             6, 7, 6, 7, 6, 7, 6, 7, 14, 15, 14, 15, 14, 15, 14, 15 };

    return (gre_v16u16)__builtin_ia32_pshufb256((gre_v32i8)v, vCtl);
}

GRE_AVX2_INLINE gre_v8u32 GreAvxSelect(gre_v8u32 vMask, gre_v8u32 vYes, gre_v8u32 vNo)
{
    return (gre_v8u32)__builtin_ia32_pblendvb256((gre_v32i8)vNo, (gre_v32i8)vYes, (gre_v32i8)vMask);
}

GRE_AVX2_INLINE gre_v8u32 GreAvxKeepAlpha(gre_v8u32 vNew, gre_v8u32 vOld)
{
    return (vNew & 0x00FFFFFFu) | (vOld & 0xFF000000u);
}

GRE_AVX2_INLINE gre_v8u32 GreAvxSwapRB(gre_v8u32 v)
{
    const gre_v32i8 vCtl = { 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15,
                             2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15 };

    return (gre_v8u32)__builtin_ia32_pshufb256((gre_v32i8)v, vCtl);
}

GRE_AVX2_INLINE int GreAvxMoveMask(gre_v8u32 v)
{
    return __builtin_ia32_pmovmskb256((gre_v32i8)v);
}

/* Each of eight mask bytes in all four bytes of its pixel */
GRE_AVX2_INLINE gre_v8u32 GreAvxSpread8(unsigned long long ullMask8)
{
    const gre_v32i8 vCtl = { 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
                             4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7 };
    long long ll = (long long)ullMask8;

    return (gre_v8u32)__builtin_ia32_pshufb256((gre_v32i8)(gre_v4i64){ ll, ll, ll, ll }, vCtl);
}

GRE_AVX2_INLINE gre_v8u32 GreAvxSpreadMask(const unsigned char *pj)
{
    return GreAvxSpread8(*(const gre_u64_u *)pj);
}

GRE_AVX2_INLINE gre_v16u16 GreAvxSetPix4W(unsigned short a, unsigned short b, unsigned short c, unsigned short d)
{
    return (gre_v16u16){ a, b, c, d, a, b, c, d, a, b, c, d, a, b, c, d };
}

/* Two 128 bit halves from anywhere */
GRE_AVX2_INLINE gre_v16u16 GreAvxLoad2x128(const void *pvLo, const void *pvHi)
{
    gre_v2i64 vLo = *(const gre_v2i64_u *)pvLo;
    gre_v2i64 vHi = *(const gre_v2i64_u *)pvHi;

    return (gre_v16u16)(gre_v4i64){ vLo[0], vLo[1], vHi[0], vHi[1] };
}

/* Four 16 bit lanes a pixel, eight pixels in a row: Lo takes pixels 0-1 and
 * 4-5, Hi 2-3 and 6-7 */
GRE_AVX2_INLINE gre_v16u16 GreAvxLoadMulLo(const unsigned short *pus)
{
    return GreAvxLoad2x128(pus, pus + 16);
}

GRE_AVX2_INLINE gre_v16u16 GreAvxLoadMulHi(const unsigned short *pus)
{
    return GreAvxLoad2x128(pus + 8, pus + 24);
}

/* Eight rows of eight pixels into eight columns */
GRE_AVX2_INLINE void GreAvxTranspose8(gre_v8u32 *v)
{
    gre_v8i32 t0 = __builtin_ia32_punpckldq256((gre_v8i32)v[0], (gre_v8i32)v[1]);
    gre_v8i32 t1 = __builtin_ia32_punpckhdq256((gre_v8i32)v[0], (gre_v8i32)v[1]);
    gre_v8i32 t2 = __builtin_ia32_punpckldq256((gre_v8i32)v[2], (gre_v8i32)v[3]);
    gre_v8i32 t3 = __builtin_ia32_punpckhdq256((gre_v8i32)v[2], (gre_v8i32)v[3]);
    gre_v8i32 t4 = __builtin_ia32_punpckldq256((gre_v8i32)v[4], (gre_v8i32)v[5]);
    gre_v8i32 t5 = __builtin_ia32_punpckhdq256((gre_v8i32)v[4], (gre_v8i32)v[5]);
    gre_v8i32 t6 = __builtin_ia32_punpckldq256((gre_v8i32)v[6], (gre_v8i32)v[7]);
    gre_v8i32 t7 = __builtin_ia32_punpckhdq256((gre_v8i32)v[6], (gre_v8i32)v[7]);
    gre_v4i64 u0 = __builtin_ia32_punpcklqdq256((gre_v4i64)t0, (gre_v4i64)t2);
    gre_v4i64 u1 = __builtin_ia32_punpckhqdq256((gre_v4i64)t0, (gre_v4i64)t2);
    gre_v4i64 u2 = __builtin_ia32_punpcklqdq256((gre_v4i64)t1, (gre_v4i64)t3);
    gre_v4i64 u3 = __builtin_ia32_punpckhqdq256((gre_v4i64)t1, (gre_v4i64)t3);
    gre_v4i64 u4 = __builtin_ia32_punpcklqdq256((gre_v4i64)t4, (gre_v4i64)t6);
    gre_v4i64 u5 = __builtin_ia32_punpckhqdq256((gre_v4i64)t4, (gre_v4i64)t6);
    gre_v4i64 u6 = __builtin_ia32_punpcklqdq256((gre_v4i64)t5, (gre_v4i64)t7);
    gre_v4i64 u7 = __builtin_ia32_punpckhqdq256((gre_v4i64)t5, (gre_v4i64)t7);

    v[0] = (gre_v8u32)__builtin_ia32_permti256(u0, u4, 0x20);
    v[1] = (gre_v8u32)__builtin_ia32_permti256(u1, u5, 0x20);
    v[2] = (gre_v8u32)__builtin_ia32_permti256(u2, u6, 0x20);
    v[3] = (gre_v8u32)__builtin_ia32_permti256(u3, u7, 0x20);
    v[4] = (gre_v8u32)__builtin_ia32_permti256(u0, u4, 0x31);
    v[5] = (gre_v8u32)__builtin_ia32_permti256(u1, u5, 0x31);
    v[6] = (gre_v8u32)__builtin_ia32_permti256(u2, u6, 0x31);
    v[7] = (gre_v8u32)__builtin_ia32_permti256(u3, u7, 0x31);
}

#endif /* __GNUC__ && !__clang__ && __x86_64__ */
