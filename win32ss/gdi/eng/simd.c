/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What the processor can do, and the GDI pixel loops built on it
 * FILE:        win32ss/gdi/eng/simd.c
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 *
 * The DIB engine draws everything the windows show: AlphaBlend for icons and
 * theme parts, the coverage masks of antialiased text, fills, TransparentBlt.
 * Its C loops go through a function pointer and a colour translation per
 * pixel. These take whole rows, four pixels (SSE2, SSE4.1) or eight (AVX2)
 * at a time, and give the very same pixels (simdref.h has them in C).
 *
 * Registry, HKLM\Software\Microsoft\Windows NT\CurrentVersion\DWM:
 *   Simd   0: plain C everywhere (the compositor too)
 *   Sse41  0: no SSE4.1 tier
 *   Avx2   0: no AVX2 tier
 */

#include <win32k.h>
#include "simdops.h"
#include "simdref.h"

DBG_DEFAULT_CHANNEL(EngDev);

GRE_CPU gGreCpu;

/* CPU FEATURES ***************************************************************/

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
static
ULONG64
GrepXgetbv(
    _In_ ULONG ulIndex)
{
    ULONG ulLow, ulHigh;

    __asm__ __volatile__("xgetbv" : "=a"(ulLow), "=d"(ulHigh) : "c"(ulIndex));
    return ((ULONG64)ulHigh << 32) | ulLow;
}
#endif

CODE_SEG("INIT")
VOID
NTAPI
GreInitCpuFeatures(VOID)
{
    static const PCSTR apszTier[] = { "C", "SSE2", "SSE4.1", "AVX2" };
    BOOLEAN bSimd;

    RtlZeroMemory(&gGreCpu, sizeof(gGreCpu));

#if defined(_M_AMD64) || defined(_M_IX86)
    {
        int aiRegs[4];
        ULONG ulMaxLeaf, ulEcx1, ulEbx7 = 0, ulEdx7 = 0;

        __cpuid(aiRegs, 0);
        ulMaxLeaf = (ULONG)aiRegs[0];
        __cpuid(aiRegs, 1);
        ulEcx1 = (ULONG)aiRegs[2];
        if (ulMaxLeaf >= 7)
        {
            __cpuidex(aiRegs, 7, 0);
            ulEbx7 = (ULONG)aiRegs[1];
            ulEdx7 = (ULONG)aiRegs[3];
        }

        gGreCpu.bSsse3 = (ulEcx1 >> 9) & 1;
        gGreCpu.bSse41 = (ulEcx1 >> 19) & 1;
        gGreCpu.bBmi2 = (ulEbx7 >> 8) & 1;
        gGreCpu.bErms = (ulEbx7 >> 9) & 1;
        gGreCpu.bFsrm = (ulEdx7 >> 4) & 1;

#if defined(__GNUC__)
        /* AVX takes the OS keeping the YMM state: CR4.OSXSAVE, and XCR0 with
         * the SSE and AVX components */
        if (((ulEcx1 >> 27) & 1) && ((ulEcx1 >> 28) & 1))
            gGreCpu.bAvx = ((GrepXgetbv(0) & 6) == 6);
#endif
        gGreCpu.bAvx2 = gGreCpu.bAvx && ((ulEbx7 >> 5) & 1);
    }
#endif

    bSimd = RegGetSectionDWORD(L"DWM", L"Simd", 1) != 0;

#ifdef GRE_HAVE_SIMD
    gGreCpu.bSimd = bSimd;
    if (!bSimd)
        gGreCpu.Tier = GRE_TIER_C;
    else if (gGreCpu.bSsse3 && gGreCpu.bSse41 && RegGetSectionDWORD(L"DWM", L"Sse41", 1) != 0)
        gGreCpu.Tier = GRE_TIER_SSE41;
    else
        gGreCpu.Tier = GRE_TIER_SSE2;

    if (!bSimd || RegGetSectionDWORD(L"DWM", L"Avx2", 1) == 0)
        gGreCpu.bAvx2 = FALSE;
#else
    UNREFERENCED_PARAMETER(bSimd);
    gGreCpu.Tier = GRE_TIER_C;
    gGreCpu.bAvx2 = FALSE;
#endif

    INFO("GDI: pixel loops %s%s (SSSE3 %d, SSE4.1 %d, AVX %d, AVX2 %d, BMI2 %d, ERMS %d)\n",
        gGreCpu.bAvx2 ? "AVX2, else " : "",
        apszTier[gGreCpu.Tier],
        gGreCpu.bSsse3, gGreCpu.bSse41, gGreCpu.bAvx,
        gGreCpu.bAvx2, gGreCpu.bBmi2, gGreCpu.bErms);
}

/* THE VECTOR LOOPS ***********************************************************/

#ifdef GRE_HAVE_SIMD

#define GRE_KTIER GRE_TIER_SSE2
#include "simdtier.h"
#include "simdgdi.h"
#undef GRE_KTIER

#define GRE_KTIER GRE_TIER_SSE41
#include "simdtier.h"
#include "simdgdi.h"
#undef GRE_KTIER

#define GRE_KTIER GRE_TIER_AVX2
#include "simdtier.h"
#include "simdgdi.h"
#undef GRE_KTIER

#endif /* GRE_HAVE_SIMD */

/* FILLS **********************************************************************/

/* DIB_32BPP_HLine: the same colour in every pixel */
VOID
FASTCALL
GreFill32(
    _Out_writes_(cPixels) PULONG pul,
    _In_ ULONG ulColor,
    _In_ SIZE_T cPixels)
{
#ifdef GRE_HAVE_SIMD
    if (cPixels >= 64)
    {
        ULONG64 ullPattern = ((ULONG64)ulColor << 32) | ulColor;
        SIZE_T cQwords;

        /* REP STOSQ goes in eight byte steps */
        if ((ULONG_PTR)pul & 4)
        {
            *pul++ = ulColor;
            cPixels--;
        }

        cQwords = cPixels >> 1;
        __asm__ __volatile__("rep stosq"
                             : "+D"(pul), "+c"(cQwords)
                             : "a"(ullPattern)
                             : "memory");
        if (cPixels & 1)
            *pul = ulColor;
        return;
    }

    if (cPixels >= 4)
    {
        gre_v4u32 v = GreSseSet1(ulColor);
        PULONG pulEnd = pul + cPixels;

        for (; (SIZE_T)(pulEnd - pul) >= 4; pul += 4)
            GreSseStore(pul, v);

        /* What is left: one store ending where the run ends */
        if (pul != pulEnd)
            GreSseStore(pulEnd - 4, v);
        return;
    }
#endif

    while (cPixels--)
        *pul++ = ulColor;
}

/* DIB_32BPP_ColorFill */
VOID
FASTCALL
GreFillRect32(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulColor)
{
    if (cx <= 0 || cy <= 0)
        return;

    /* Rows without a gap between them are one run */
    if (lDelta == cx * 4)
    {
        GreFill32((PULONG)pjDst, ulColor, (SIZE_T)cx * (SIZE_T)cy);
        return;
    }

    while (cy-- > 0)
    {
        GreFill32((PULONG)pjDst, ulColor, (SIZE_T)cx);
        pjDst += lDelta;
    }
}

/* DISPATCH *******************************************************************/

VOID
FASTCALL
GreAlphaBlend32(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulSca,
    _In_ BOOLEAN bSrcAlpha,
    _In_ BOOLEAN bSwapRB)
{
    if (cx <= 0 || cy <= 0)
        return;

#ifdef GRE_HAVE_SIMD
    switch (GreSimdTier())
    {
        case GRE_TIER_AVX2:
            GrepAlphaRows_Avx2(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulSca, bSrcAlpha, bSwapRB);
            return;
        case GRE_TIER_SSE41:
            GrepAlphaRows_Sse41(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulSca, bSrcAlpha, bSwapRB);
            return;
        case GRE_TIER_SSE2:
            GrepAlphaRows_Sse2(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulSca, bSrcAlpha, bSwapRB);
            return;
    }
#endif

    GrepAlphaRows_C(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulSca, bSrcAlpha, bSwapRB);
}

VOID
FASTCALL
GreMaskBlend32(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjMask,
    _In_ LONG lMaskDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulColor)
{
    if (cx <= 0 || cy <= 0)
        return;

#ifdef GRE_HAVE_SIMD
    switch (GreSimdTier())
    {
        case GRE_TIER_AVX2:
            GrepMaskRows_Avx2(pjDst, lDstDelta, pjMask, lMaskDelta, cx, cy, ulColor);
            return;
        case GRE_TIER_SSE41:
            GrepMaskRows_Sse41(pjDst, lDstDelta, pjMask, lMaskDelta, cx, cy, ulColor);
            return;
        case GRE_TIER_SSE2:
            GrepMaskRows_Sse2(pjDst, lDstDelta, pjMask, lMaskDelta, cx, cy, ulColor);
            return;
    }
#endif

    GrepMaskRows_C(pjDst, lDstDelta, pjMask, lMaskDelta, cx, cy, ulColor);
}

VOID
FASTCALL
GreTransparentCopy32(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulKey,
    _In_ BOOLEAN bSwapRB)
{
    if (cx <= 0 || cy <= 0)
        return;

#ifdef GRE_HAVE_SIMD
    switch (GreSimdTier())
    {
        case GRE_TIER_AVX2:
            GrepKeyCopyRows_Avx2(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulKey, bSwapRB);
            return;
        case GRE_TIER_SSE41:
            GrepKeyCopyRows_Sse41(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulKey, bSwapRB);
            return;
        case GRE_TIER_SSE2:
            GrepKeyCopyRows_Sse2(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulKey, bSwapRB);
            return;
    }
#endif

    GrepKeyCopyRows_C(pjDst, lDstDelta, pjSrc, lSrcDelta, cx, cy, ulKey, bSwapRB);
}

/* EOF */
