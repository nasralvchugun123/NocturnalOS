/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The names the pixel loop templates are written in, for one tier
 * FILE:        win32ss/gdi/eng/simdtier.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 *
 * A template (simdgdi.h, dwmkern.h) is written once against the Gk* names and
 * included once per tier, with GRE_KTIER set before this header:
 *
 *   GRE_TIER_SSE2   four pixels a vector, any x86-64 processor
 *   GRE_TIER_SSE41  four pixels, PSHUFB and PBLENDVB where SSE2 needs more
 *   GRE_TIER_AVX2   eight pixels
 *
 * GK_NAME(Fn) gives each tier's function a name of its own.
 */

#ifndef GRE_KTIER
#error Set GRE_KTIER first
#endif

#undef GK_N
#undef GK_V
#undef GK_W
#undef GK_ATTR
#undef GK_NAME
#undef GK_MASK_ALL
#undef GkLoad
#undef GkStore
#undef GkSet1
#undef GkSet1W
#undef GkLo
#undef GkHi
#undef GkPack
#undef GkDiv255Round
#undef GkDiv255Trunc
#undef GkMulHi
#undef GkSplatAlpha
#undef GkSelect
#undef GkKeepAlpha
#undef GkSwapRB
#undef GkMoveMask
#undef GkSpreadMask
#undef GkTranspose
#undef GkSetPix4W
#undef GkLoadMulLo
#undef GkLoadMulHi

#if GRE_KTIER == GRE_TIER_AVX2

#define GK_N            8
#define GK_V            gre_v8u32
#define GK_W            gre_v16u16
#define GK_ATTR         GRE_AVX2
#define GK_NAME(Fn)     Fn##_Avx2
#define GK_MASK_ALL     (-1)
#define GkLoad          GreAvxLoad
#define GkStore         GreAvxStore
#define GkSet1          GreAvxSet1
#define GkSet1W         GreAvxSet1W
#define GkLo            GreAvxLo
#define GkHi            GreAvxHi
#define GkPack          GreAvxPack
#define GkDiv255Round   GreAvxDiv255Round
#define GkDiv255Trunc   GreAvxDiv255Trunc
#define GkMulHi         GreAvxMulHi
#define GkSplatAlpha    GreAvxSplatAlpha
#define GkSelect        GreAvxSelect
#define GkKeepAlpha     GreAvxKeepAlpha
#define GkSwapRB        GreAvxSwapRB
#define GkMoveMask      GreAvxMoveMask
#define GkSpreadMask    GreAvxSpreadMask
#define GkTranspose     GreAvxTranspose8
#define GkSetPix4W      GreAvxSetPix4W
#define GkLoadMulLo     GreAvxLoadMulLo
#define GkLoadMulHi     GreAvxLoadMulHi

#else

#define GK_N            4
#define GK_V            gre_v4u32
#define GK_W            gre_v8u16
#define GK_MASK_ALL     0xFFFF
#define GkLoad          GreSseLoad
#define GkStore         GreSseStore
#define GkSet1          GreSseSet1
#define GkSet1W         GreSseSet1W
#define GkLo            GreSseLo
#define GkHi            GreSseHi
#define GkPack          GreSsePack
#define GkDiv255Round   GreSseDiv255Round
#define GkDiv255Trunc   GreSseDiv255Trunc
#define GkMulHi         GreSseMulHi
#define GkKeepAlpha     GreSseKeepAlpha
#define GkMoveMask      GreSseMoveMask
#define GkTranspose     GreSseTranspose4
#define GkSetPix4W      GreSseSetPix4W
#define GkLoadMulLo     GreSseLoadMulLo
#define GkLoadMulHi     GreSseLoadMulHi

#if GRE_KTIER == GRE_TIER_SSE41
#define GK_ATTR         GRE_SSE41
#define GK_NAME(Fn)     Fn##_Sse41
#define GkSplatAlpha    GreSse41SplatAlpha
#define GkSelect        GreSse41Select
#define GkSwapRB        GreSse41SwapRB
#define GkSpreadMask    GreSse41SpreadMask
#elif GRE_KTIER == GRE_TIER_SSE2
#define GK_ATTR
#define GK_NAME(Fn)     Fn##_Sse2
#define GkSplatAlpha    GreSseSplatAlpha
#define GkSelect        GreSseSelect
#define GkSwapRB        GreSseSwapRB
#define GkSpreadMask    GreSseSpreadMask
#else
#error Unknown GRE_KTIER
#endif

#endif
