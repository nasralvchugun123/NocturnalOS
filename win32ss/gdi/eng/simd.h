/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What the processor can do, and the GDI pixel loops built on it
 * FILE:        win32ss/gdi/eng/simd.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* Which build of a pixel loop runs. Macros: the templates test them in #if */
#define GRE_TIER_C      0   /* plain C */
#define GRE_TIER_SSE2   1   /* four pixels a vector, every x86-64 processor */
#define GRE_TIER_SSE41  2   /* the same with PSHUFB and PBLENDVB (SSSE3 + SSE4.1) */
#define GRE_TIER_AVX2   3   /* eight pixels a vector */

typedef struct _GRE_CPU
{
    UCHAR Tier;             /* the best tier any thread may use: C, SSE2 or SSE4.1 */
    BOOLEAN bSimd;          /* registry DWM\Simd: 0 is plain C everywhere */
    BOOLEAN bSsse3;
    BOOLEAN bSse41;
    BOOLEAN bAvx;           /* AVX with the YMM state enabled in XCR0 */
    BOOLEAN bAvx2;          /* that and AVX2, unless registry DWM\Avx2 is 0 */
    BOOLEAN bBmi2;
    BOOLEAN bErms;          /* fast REP MOVSB/STOSB */
    BOOLEAN bFsrm;          /* fast short REP MOVSB */
} GRE_CPU, *PGRE_CPU;

extern W32KBASE_DATA GRE_CPU gGreCpu;

/* Once, while win32k starts */
CODE_SEG("INIT")
VOID
NTAPI
GreInitCpuFeatures(VOID);

/* ntoskrnl, Windows 7 API: the headers only declare it for NTDDI_WIN7 and up */
#ifdef _M_AMD64
NTKERNELAPI
NTSTATUS
NTAPI
KeSaveExtendedProcessorState(
    _In_ ULONG64 Mask,
    _Out_ PXSTATE_SAVE XStateSave);

NTKERNELAPI
VOID
NTAPI
KeRestoreExtendedProcessorState(
    _In_ PXSTATE_SAVE XStateSave);
#endif

/*
 * Whether this thread may run AVX2 code now. The upper halves of the YMM
 * registers are kept across context switches for user threads only (they
 * are volatile across a system call, so win32k may use them freely there).
 * A system thread has to save its extended state first, the compositor does.
 */
FORCEINLINE
BOOLEAN
GreCanUseAvx2(VOID)
{
    return gGreCpu.bAvx2 && !PsIsSystemThread(PsGetCurrentThread());
}

/* The tier for the pixel loops of this thread */
FORCEINLINE
ULONG
GreSimdTier(VOID)
{
    return GreCanUseAvx2() ? GRE_TIER_AVX2 : gGreCpu.Tier;
}

/* Pixel loops of the DIB engine. Each gives exactly the pixels of the plain C
 * code it stands in for; simd.c says which one */

VOID
FASTCALL
GreFill32(
    _Out_writes_(cPixels) PULONG pul,
    _In_ ULONG ulColor,
    _In_ SIZE_T cPixels);

VOID
FASTCALL
GreFillRect32(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulColor);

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
    _In_ BOOLEAN bSwapRB);

VOID
FASTCALL
GreMaskBlend32(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjMask,
    _In_ LONG lMaskDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulColor);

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
    _In_ BOOLEAN bSwapRB);
