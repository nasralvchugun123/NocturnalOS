/*
 * PROJECT:     NocturnalOS Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The compositor: shadows, glass, round corners, the sprites to pixels
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 *
 * One source for both hosts: dwmcore.dll composes in dwm.exe, win32kfull
 * composes in the kernel while dwm.exe is not there. Either keeps one list of
 * sprites in gDwmc and asks for rectangles of the screen.
 */

#ifdef _WIN32K_
#include <win32k.h>
#define DWMC_ALLOC(cb)  ExAllocatePoolWithTag(NonPagedPool, (cb), GDITAG_DWM)
#define DWMC_FREE(p)    ExFreePoolWithTag((p), GDITAG_DWM)
#else
#include "dwmcore.h"
#define DWMC_ALLOC(cb)  HeapAlloc(GetProcessHeap(), 0, (cb))
#define DWMC_FREE(p)    HeapFree(GetProcessHeap(), 0, (p))
#endif

DWMC_STATE gDwmc;

VOID
DwmcFreeScratch(VOID)
{
    if (gDwmc.pulBlurTmp)
    {
        DWMC_FREE(gDwmc.pulBlurTmp);
        gDwmc.pulBlurTmp = NULL;
        gDwmc.culBlurTmp = 0;
    }
}
/* PIXELS *********************************************************************/


/* The same loops four (SSE2, SSE4.1) or eight (AVX2) pixels at a time, see
 * dwmkern.h. DwmCompose picks the tier */
#include <gdi/eng/simdops.h>

#ifdef GRE_HAVE_SIMD

#define GRE_KTIER GRE_TIER_SSE2
#include <gdi/eng/simdtier.h>
#include <user/ntuser/dwmkern.h>
#undef GRE_KTIER

#define GRE_KTIER GRE_TIER_SSE41
#include <gdi/eng/simdtier.h>
#include <user/ntuser/dwmkern.h>
#undef GRE_KTIER

#define GRE_KTIER GRE_TIER_AVX2
#include <gdi/eng/simdtier.h>
#include <user/ntuser/dwmkern.h>
#undef GRE_KTIER

/* Fn of the tier: Fn_Avx2, Fn_Sse41 or Fn_Sse2 */
#define DWM_TIERED(Tier, Fn, Args)                  \
    do                                              \
    {                                               \
        if ((Tier) == GRE_TIER_AVX2)                \
            Fn##_Avx2 Args;                         \
        else if ((Tier) == GRE_TIER_SSE41)          \
            Fn##_Sse41 Args;                        \
        else                                        \
            Fn##_Sse2 Args;                         \
    } while (0)

#endif /* GRE_HAVE_SIMD */

VOID
DwmpCopyRows(
    _Out_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy)
{
    while (cy--)
    {
        RtlCopyMemory(pjDst, pjSrc, (SIZE_T)cx * 4);
        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

/* The whole sprite at one opacity */
static
VOID
DwmpBlendRows(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulAlpha)
{
    ULONG ulInv = 255 - ulAlpha;
    LONG x;

    while (cy--)
    {
        PUCHAR pjD = pjDst;
        const UCHAR *pjS = pjSrc;

        for (x = 0; x < cx; x++, pjD += 4, pjS += 4)
        {
            pjD[0] = (UCHAR)DWM_MUL255(pjS[0] * ulAlpha + pjD[0] * ulInv, 1);
            pjD[1] = (UCHAR)DWM_MUL255(pjS[1] * ulAlpha + pjD[1] * ulInv, 1);
            pjD[2] = (UCHAR)DWM_MUL255(pjS[2] * ulAlpha + pjD[2] * ulInv, 1);
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

/* Pixels of the key colour are holes, the rest goes at the given opacity */
static
VOID
DwmpKeyRows(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulKey,
    _In_ ULONG ulAlpha)
{
    ULONG ulInv = 255 - ulAlpha;
    LONG x;

    ulKey &= 0x00FFFFFF;

    while (cy--)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x < cx; x++)
        {
            ULONG ulS = pulS[x];

            if ((ulS & 0x00FFFFFF) == ulKey)
                continue;

            if (ulAlpha == 255)
            {
                pulD[x] = ulS;
            }
            else
            {
                PUCHAR pjD = (PUCHAR)&pulD[x];
                const UCHAR *pjS = (const UCHAR *)&pulS[x];

                pjD[0] = (UCHAR)DWM_MUL255(pjS[0] * ulAlpha + pjD[0] * ulInv, 1);
                pjD[1] = (UCHAR)DWM_MUL255(pjS[1] * ulAlpha + pjD[1] * ulInv, 1);
                pjD[2] = (UCHAR)DWM_MUL255(pjS[2] * ulAlpha + pjD[2] * ulInv, 1);
            }
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

/* Premultiplied source over destination, times a constant opacity */
static
VOID
DwmpPremulRows(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulAlpha)
{
    LONG x;

    while (cy--)
    {
        PUCHAR pjD = pjDst;
        const UCHAR *pjS = pjSrc;

        for (x = 0; x < cx; x++, pjD += 4, pjS += 4)
        {
            ULONG ulSa = DWM_MUL255(pjS[3], ulAlpha);
            ULONG ulInv, ulB, ulG, ulR;

            if (ulSa == 0)
                continue;

            ulInv = 255 - ulSa;
            ulB = DWM_MUL255(pjS[0], ulAlpha) + DWM_MUL255(pjD[0], ulInv);
            ulG = DWM_MUL255(pjS[1], ulAlpha) + DWM_MUL255(pjD[1], ulInv);
            ulR = DWM_MUL255(pjS[2], ulAlpha) + DWM_MUL255(pjD[2], ulInv);

            /* A source that is not really premultiplied must not wrap around */
            pjD[0] = (UCHAR)min(ulB, 255);
            pjD[1] = (UCHAR)min(ulG, 255);
            pjD[2] = (UCHAR)min(ulR, 255);
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

/* SHADOW *********************************************************************/

static
ULONG
DwmpIsqrt(
    _In_ ULONG ulValue)
{
    ULONG ulRoot = 0;

    while ((ulRoot + 1) * (ulRoot + 1) <= ulValue)
        ulRoot++;

    return ulRoot;
}

VOID
DwmcInitialize(VOID)
{
    ULONG x, y;

    /* Opacity falls off with the square of the distance from the window edge */
    for (x = 0; x <= DWM_SHADOW_RADIUS; x++)
    {
        ULONG ulRest = DWM_SHADOW_RADIUS + 1 - x;

        gDwmc.ajShadowEdge[x] = (UCHAR)((DWM_SHADOW_ALPHA * ulRest * ulRest) /
                                       ((DWM_SHADOW_RADIUS + 1) * (DWM_SHADOW_RADIUS + 1)));
    }

    for (y = 0; y <= DWM_SHADOW_RADIUS; y++)
    {
        for (x = 0; x <= DWM_SHADOW_RADIUS; x++)
        {
            ULONG ulDist = DwmpIsqrt(x * x + y * y);

            gDwmc.ajShadowCorner[y][x] = (ulDist > DWM_SHADOW_RADIUS) ? 0 : gDwmc.ajShadowEdge[ulDist];
        }
    }

    /* The multipliers of the runs DwmpDrawShadow cuts a row into */
    for (y = 0; y <= DWM_SHADOW_RADIUS; y++)
    {
        for (x = 0; x < DWM_SHADOW_RADIUS; x++)
        {
            USHORT usLeft = (USHORT)(255 - gDwmc.ajShadowCorner[y][DWM_SHADOW_RADIUS - x]);
            USHORT usRight = (USHORT)(255 - gDwmc.ajShadowCorner[y][x + 1]);
            ULONG i;

            for (i = 0; i < 3; i++)
            {
                gDwmc.ausShadowLeft[y][x * 4 + i] = usLeft;
                gDwmc.ausShadowRight[y][x * 4 + i] = usRight;
            }
            gDwmc.ausShadowLeft[y][x * 4 + 3] = 255;
            gDwmc.ausShadowRight[y][x * 4 + 3] = 255;
        }

        gDwmc.ausShadowMid[y][0] = (USHORT)(255 - gDwmc.ajShadowCorner[y][0]);
        gDwmc.ausShadowMid[y][1] = gDwmc.ausShadowMid[y][0];
        gDwmc.ausShadowMid[y][2] = gDwmc.ausShadowMid[y][0];
        gDwmc.ausShadowMid[y][3] = 255;
    }
}

/* A run of the shadow: each pixel times its four multipliers. bOne: the
 * first four for every pixel */
static
VOID
DwmpShadowSpan(
    _Inout_ PULONG pul,
    _In_ LONG c,
    _In_ const USHORT *pusMul,
    _In_ BOOLEAN bOne)
{
    LONG x;

#ifdef GRE_HAVE_SIMD
    if (gDwmc.TierNow != GRE_TIER_C)
    {
        DWM_TIERED(gDwmc.TierNow, DwmpShadowSpan, (pul, c, pusMul, bOne));
        return;
    }
#endif

    for (x = 0; x < c; x++)
    {
        const USHORT *pus = bOne ? pusMul : pusMul + x * 4;
        PUCHAR pj = (PUCHAR)&pul[x];

        pj[0] = (UCHAR)DWM_MUL255(pj[0], pus[0]);
        pj[1] = (UCHAR)DWM_MUL255(pj[1], pus[1]);
        pj[2] = (UCHAR)DWM_MUL255(pj[2], pus[2]);
    }
}

/* Darkens what lies around the window rectangle inside prclClip. Each row is
 * up to three runs: left of the shadow rectangle, above or below the window,
 * right of it. Pixels of no alpha come out as they were, DWM_MUL255(x, 255)
 * being x, so the runs may hold them */
static
VOID
DwmpDrawShadow(
    _In_ DWM_SURF *psoDst,
    _In_ const RECTL *prclWnd,
    _In_ const RECTL *prclClip)
{
    RECTL rclShadow = *prclWnd;
    LONG y, xFrom, xTo;

    /* The shadow is the window shape dropped a few lines */
    rclShadow.top += DWM_SHADOW_DROP;
    rclShadow.bottom += DWM_SHADOW_DROP;

    for (y = prclClip->top; y < prclClip->bottom; y++)
    {
        PULONG pulRow = (PULONG)((PUCHAR)psoDst->pvScan0 + y * psoDst->lDelta);
        LONG dy = 0;
        BOOLEAN bInWndRows = (y >= prclWnd->top && y < prclWnd->bottom);

        if (y < rclShadow.top)
            dy = rclShadow.top - y;
        else if (y >= rclShadow.bottom)
            dy = y - rclShadow.bottom + 1;

        if (dy > DWM_SHADOW_RADIUS)
            continue;

        /* Left: dx from the radius down to 1 */
        xFrom = max(prclClip->left, rclShadow.left - DWM_SHADOW_RADIUS);
        xTo = min(prclClip->right, rclShadow.left);
        if (xFrom < xTo)
        {
            DwmpShadowSpan(pulRow + xFrom, xTo - xFrom,
                           &gDwmc.ausShadowLeft[dy][(xFrom - (rclShadow.left - DWM_SHADOW_RADIUS)) * 4],
                           FALSE);
        }

        /* Above and below the window, dx 0; nothing under the window itself */
        if (!bInWndRows)
        {
            xFrom = max(prclClip->left, rclShadow.left);
            xTo = min(prclClip->right, rclShadow.right);
            if (xFrom < xTo)
                DwmpShadowSpan(pulRow + xFrom, xTo - xFrom, gDwmc.ausShadowMid[dy], TRUE);
        }

        /* Right: dx from 1 up to the radius */
        xFrom = max(prclClip->left, rclShadow.right);
        xTo = min(prclClip->right, rclShadow.right + DWM_SHADOW_RADIUS);
        if (xFrom < xTo)
        {
            DwmpShadowSpan(pulRow + xFrom, xTo - xFrom,
                           &gDwmc.ausShadowRight[dy][(xFrom - rclShadow.right) * 4],
                           FALSE);
        }
    }
}

/* Distance of x,y outside a rectangle with round corners of radius lR,
 * 0 inside. lR is at most half the rectangle */
static
LONG
DwmpRoundDist(
    _In_ const RECTL *prcl,
    _In_ LONG lR,
    _In_ LONG x,
    _In_ LONG y)
{
    LONG cx = x, cy = y, dx, dy, d;

    if (x < prcl->left + lR)
        cx = prcl->left + lR;
    else if (x > prcl->right - 1 - lR)
        cx = prcl->right - 1 - lR;

    if (y < prcl->top + lR)
        cy = prcl->top + lR;
    else if (y > prcl->bottom - 1 - lR)
        cy = prcl->bottom - 1 - lR;

    dx = abs(x - cx);
    dy = abs(y - cy);

    if (dx == 0)
        d = dy;
    else if (dy == 0)
        d = dx;
    else if (dx > lR + DWM_SHADOW_RADIUS + 1 || dy > lR + DWM_SHADOW_RADIUS + 1)
        return DWM_SHADOW_RADIUS + 1;
    else
        d = (LONG)DwmpIsqrt((ULONG)(dx * dx + dy * dy));

    return max(d - lR, 0);
}

/* The shadow of a window with round corners: the same falloff, measured from
 * the dropped round rectangle, and drawn into the cut corners too */
static
VOID
DwmpDrawShadowRound(
    _In_ DWM_SURF *psoDst,
    _In_ const RECTL *prclWnd,
    _In_ LONG lR,
    _In_ const RECTL *prclClip)
{
    RECTL rclShadow = *prclWnd;
    LONG x, y, d;

    lR = min(lR, (prclWnd->right - prclWnd->left) / 2);
    lR = min(lR, (prclWnd->bottom - prclWnd->top) / 2);

    rclShadow.top += DWM_SHADOW_DROP;
    rclShadow.bottom += DWM_SHADOW_DROP;

    for (y = prclClip->top; y < prclClip->bottom; y++)
    {
        PULONG pulRow = (PULONG)((PUCHAR)psoDst->pvScan0 + y * psoDst->lDelta);
        BOOLEAN bInWndRows = (y >= prclWnd->top && y < prclWnd->bottom);
        BOOLEAN bCornerRow = (y < prclWnd->top + lR || y >= prclWnd->bottom - lR);

        for (x = prclClip->left; x < prclClip->right; x++)
        {
            PUCHAR pj;
            ULONG ulMul;

            /* Nothing under the window itself */
            if (bInWndRows && x >= prclWnd->left && x < prclWnd->right)
            {
                if (!bCornerRow || (x >= prclWnd->left + lR && x < prclWnd->right - lR))
                {
                    x = (bCornerRow ? prclWnd->right - lR : prclWnd->right) - 1;
                    continue;
                }
                if (DwmpRoundDist(prclWnd, lR, x, y) == 0)
                    continue;
            }

            d = DwmpRoundDist(&rclShadow, lR, x, y);
            if (d > DWM_SHADOW_RADIUS)
                continue;

            ulMul = 255 - gDwmc.ajShadowEdge[d];
            pj = (PUCHAR)&pulRow[x];
            pj[0] = (UCHAR)DWM_MUL255(pj[0], ulMul);
            pj[1] = (UCHAR)DWM_MUL255(pj[1], ulMul);
            pj[2] = (UCHAR)DWM_MUL255(pj[2], ulMul);
        }
    }
}

static
VOID
DwmpDrawSpriteShadow(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prclClip)
{
    if (pRedir->cShadowCorner > 1)
        DwmpDrawShadowRound(psoDst, &pRedir->rcl, pRedir->cShadowCorner, prclClip);
    else
        DwmpDrawShadow(psoDst, &pRedir->rcl, prclClip);
}


/* GLASS **********************************************************************/

//# One box pass over a line of pixels, edges clamped. pulTmp holds a copy
static
VOID
DwmpBoxLine(
    _Inout_ PUCHAR pjLine,
    _In_ LONG lStep,
    _In_ LONG cPix,
    _In_ LONG r,
    _Inout_ PULONG pulTmp)
{
    ULONG ulInv = (65536 + r) / (2 * r + 1);
    ULONG ulB = 0, ulG = 0, ulR = 0;
    LONG i;

    for (i = 0; i < cPix; i++)
        pulTmp[i] = *(PULONG)(pjLine + i * lStep);

    for (i = -r; i <= r; i++)
    {
        ULONG ul = pulTmp[min(max(i, 0), cPix - 1)];
        ulB += ul & 0xFF;
        ulG += (ul >> 8) & 0xFF;
        ulR += (ul >> 16) & 0xFF;
    }

    for (i = 0; i < cPix; i++)
    {
        PUCHAR pj = pjLine + i * lStep;
        ULONG ulIn = pulTmp[min(i + r + 1, cPix - 1)];
        ULONG ulOut = pulTmp[max(i - r, 0)];

        pj[0] = (UCHAR)min((ulB * ulInv) >> 16, 255);
        pj[1] = (UCHAR)min((ulG * ulInv) >> 16, 255);
        pj[2] = (UCHAR)min((ulR * ulInv) >> 16, 255);

        ulB += (ulIn & 0xFF) - (ulOut & 0xFF);
        ulG += ((ulIn >> 8) & 0xFF) - ((ulOut >> 8) & 0xFF);
        ulR += ((ulIn >> 16) & 0xFF) - ((ulOut >> 16) & 0xFF);
    }
}

//# Columns are blurred this many at a time out of a packed copy: walking a
//# column of the screen itself misses the cache on every pixel
#define DWM_BLUR_STRIP      16

//# The scratch of the blur, grown as needed and kept. Composition lock held
static
PULONG
DwmpBlurScratch(
    _In_ SIZE_T cul)
{
    PULONG pul;
    SIZE_T culNew;

    if (gDwmc.pulBlurTmp && cul <= gDwmc.culBlurTmp)
        return gDwmc.pulBlurTmp;

    culNew = ALIGN_UP_BY(cul, 1024);
    pul = DWMC_ALLOC(culNew * sizeof(ULONG));
    if (!pul)
        return NULL;

    if (gDwmc.pulBlurTmp)
        DWMC_FREE(gDwmc.pulBlurTmp);

    gDwmc.pulBlurTmp = pul;
    gDwmc.culBlurTmp = culNew;
    return pul;
}

//# Three box passes each way come close to a gaussian
static
VOID
DwmpBlurRect(
    _In_ DWM_SURF *pso,
    _In_ const RECTL *prcl,
    _In_ LONG r)
{
    LONG cx = prcl->right - prcl->left;
    LONG cy = prcl->bottom - prcl->top;
    LONG lDelta = pso->lDelta;
    LONG cMax = max(cx, cy);
    PUCHAR pjBase = (PUCHAR)pso->pvScan0 + prcl->top * lDelta + prcl->left * 4;
    ULONG Tier = gDwmc.TierNow;
    PULONG pulTmp, pulWork;
    LONG x, y, x0, iPass;

    if (cx <= 1 || cy <= 1 || r <= 0)
        return;

    //# One line of copy for the plain box, then room for a band of rows
    //# (cx * 8) or a strip of columns (cy * DWM_BLUR_STRIP)
    pulTmp = DwmpBlurScratch((SIZE_T)cMax + (SIZE_T)cMax * DWM_BLUR_STRIP);
    pulWork = pulTmp ? pulTmp + cMax : NULL;
    if (!pulTmp)
    {
        pulTmp = DwmpBlurScratch((SIZE_T)cMax);
        if (!pulTmp)
            return;
    }

    //# The passes go in the same order as ever, so every pixel comes out the same
    for (iPass = 0; iPass < 3; iPass++)
    {
        //# Along the rows: eight or four of them at once where the tier can,
        //# the rest one by one
        y = 0;
#ifdef GRE_HAVE_SIMD
        if (pulWork && Tier != GRE_TIER_C)
        {
            if (Tier == GRE_TIER_AVX2)
            {
                for (; y + 8 <= cy; y += 8)
                    DwmpBoxBand_Avx2(pjBase + y * lDelta, lDelta, cx, r, pulWork);
            }

            for (; y + 4 <= cy; y += 4)
            {
                if (Tier >= GRE_TIER_SSE41)
                    DwmpBoxBand_Sse41(pjBase + y * lDelta, lDelta, cx, r, pulWork);
                else
                    DwmpBoxBand_Sse2(pjBase + y * lDelta, lDelta, cx, r, pulWork);
            }
        }
#endif
        for (; y < cy; y++)
            DwmpBoxLine(pjBase + y * lDelta, 4, cx, r, pulTmp);

        if (!pulWork)
        {
            for (x = 0; x < cx; x++)
                DwmpBoxLine(pjBase + x * 4, lDelta, cy, r, pulTmp);
            continue;
        }

        //# Down the columns, a strip of them at a time out of a packed copy
        for (x0 = 0; x0 < cx; x0 += DWM_BLUR_STRIP)
        {
            LONG cxStrip = min(DWM_BLUR_STRIP, cx - x0);
            PUCHAR pjCol = pjBase + x0 * 4;
            LONG xDone = 0;

#ifdef GRE_HAVE_SIMD
            if (Tier != GRE_TIER_C)
            {
                DWM_TIERED(Tier, DwmpPackStrip, (pulWork, pjCol, lDelta, cxStrip, cy));

                //# Eight columns, then four, straight back to the screen
                if (Tier == GRE_TIER_AVX2)
                    xDone = DwmpBoxStrip_Avx2(pjCol, lDelta, pulWork, cxStrip, cy, r, xDone);
                if (Tier >= GRE_TIER_SSE41)
                    xDone = DwmpBoxStrip_Sse41(pjCol, lDelta, pulWork, cxStrip, cy, r, xDone);
                else
                    xDone = DwmpBoxStrip_Sse2(pjCol, lDelta, pulWork, cxStrip, cy, r, xDone);
            }
            else
#endif
            {
                for (y = 0; y < cy; y++)
                {
                    const ULONG *pulSrc = (const ULONG *)(pjCol + y * lDelta);
                    PULONG pulDst = pulWork + y * cxStrip;

                    for (x = 0; x < cxStrip; x++)
                        pulDst[x] = pulSrc[x];
                }
            }

            //# What is left goes the plain way, in the strip, then back
            for (x = xDone; x < cxStrip; x++)
            {
                DwmpBoxLine((PUCHAR)(pulWork + x), cxStrip * 4, cy, r, pulTmp);

                for (y = 0; y < cy; y++)
                    *(PULONG)(pjCol + y * lDelta + x * 4) = pulWork[y * cxStrip + x];
            }
        }
    }
}

//# Key pixels tint the blurred backdrop, the rest is copied
static
VOID
DwmpGlassRows(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulKey,
    _In_ ULONG ulAlpha)
{
    ULONG ulInv = 255 - ulAlpha;
    ULONG ulTb = (ulKey & 0xFF) * ulAlpha;
    ULONG ulTg = ((ulKey >> 8) & 0xFF) * ulAlpha;
    ULONG ulTr = ((ulKey >> 16) & 0xFF) * ulAlpha;
    LONG x;

    ulKey &= 0x00FFFFFF;

    while (cy--)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x < cx; x++)
        {
            ULONG ulS = pulS[x];

            if ((ulS & 0x00FFFFFF) != ulKey)
            {
                pulD[x] = ulS;
            }
            else
            {
                PUCHAR pjD = (PUCHAR)&pulD[x];

                pjD[0] = (UCHAR)DWM_MUL255(ulTb + pjD[0] * ulInv, 1);
                pjD[1] = (UCHAR)DWM_MUL255(ulTg + pjD[1] * ulInv, 1);
                pjD[2] = (UCHAR)DWM_MUL255(ulTr + pjD[2] * ulInv, 1);
            }
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

//# prcl less prclHole: up to four bands, top, bottom, left, right
static
ULONG
DwmpSubtract(
    _In_ const RECTL *prcl,
    _In_ const RECTL *prclHole,
    _Out_writes_(4) PRECTL prclOut)
{
    RECTL rclIn;
    ULONG c = 0;

    if (!DwmpIntersect(&rclIn, prcl, prclHole))
    {
        prclOut[0] = *prcl;
        return 1;
    }

    if (rclIn.top > prcl->top)
    {
        prclOut[c] = *prcl;
        prclOut[c++].bottom = rclIn.top;
    }
    if (rclIn.bottom < prcl->bottom)
    {
        prclOut[c] = *prcl;
        prclOut[c++].top = rclIn.bottom;
    }
    if (rclIn.left > prcl->left)
    {
        prclOut[c].left = prcl->left;
        prclOut[c].right = rclIn.left;
        prclOut[c].top = rclIn.top;
        prclOut[c++].bottom = rclIn.bottom;
    }
    if (rclIn.right < prcl->right)
    {
        prclOut[c].left = rclIn.right;
        prclOut[c].right = prcl->right;
        prclOut[c].top = rclIn.top;
        prclOut[c++].bottom = rclIn.bottom;
    }
    return c;
}

/* COMPOSITOR *****************************************************************/

static
VOID
DwmpDrawSpritePart(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prcl);

//# A glass frame: the client is a plain copy, only the frame is glass
static
VOID
DwmpDrawFramePart(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prcl)
{
    RECTL arcl[4], rclIn;
    ULONG i, c;
    ULONG fl = pRedir->fl;

    c = DwmpSubtract(prcl, &pRedir->rclSolid, arcl);
    for (i = 0; i < c; i++)
        DwmpDrawSpritePart(psoDst, pRedir, &arcl[i]);

    if (DwmpIntersect(&rclIn, prcl, &pRedir->rclSolid))
    {
        pRedir->fl &= ~DWMSF_BLUR;
        DwmpDrawSpritePart(psoDst, pRedir, &rclIn);
        pRedir->fl = fl;
    }
}

static
VOID
DwmpDrawSpritePart(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prcl)
{
    DWM_SURF *psoSrc = &pRedir->Surf;
    LONG cx = prcl->right - prcl->left;
    LONG cy = prcl->bottom - prcl->top;
    PUCHAR pjDst = (PUCHAR)psoDst->pvScan0 + prcl->top * psoDst->lDelta + prcl->left * 4;
    const UCHAR *pjSrc = (const UCHAR *)psoSrc->pvScan0 +
                         (prcl->top - pRedir->rcl.top) * psoSrc->lDelta +
                         (prcl->left - pRedir->rcl.left) * 4;
    ULONG ulAlpha = (pRedir->fl & DWMSF_ALPHA) ? pRedir->bAlpha : 255;

#ifdef GRE_HAVE_SIMD
    if (gDwmc.TierNow != GRE_TIER_C)
    {
        ULONG Tier = gDwmc.TierNow;

        if (pRedir->fl & DWMSF_BLUR)
            DWM_TIERED(Tier, DwmpGlassRows, (pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, pRedir->ulKey, pRedir->bAlpha));
        else if (pRedir->fl & DWMSF_PIXELALPHA)
            DWM_TIERED(Tier, DwmpPremulRows, (pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, ulAlpha));
        else if (pRedir->fl & DWMSF_COLORKEY)
            DWM_TIERED(Tier, DwmpKeyRows, (pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, pRedir->ulKey, ulAlpha));
        else if (ulAlpha != 255)
            DWM_TIERED(Tier, DwmpBlendRows, (pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, ulAlpha));
        else
            DwmpCopyRows(pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy);
        return;
    }
#endif

    if (pRedir->fl & DWMSF_BLUR)
        DwmpGlassRows(pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, pRedir->ulKey, pRedir->bAlpha);
    else if (pRedir->fl & DWMSF_PIXELALPHA)
        DwmpPremulRows(pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, ulAlpha);
    else if (pRedir->fl & DWMSF_COLORKEY)
        DwmpKeyRows(pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, pRedir->ulKey, ulAlpha);
    else if (ulAlpha != 255)
        DwmpBlendRows(pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy, ulAlpha);
    else
        DwmpCopyRows(pjDst, psoDst->lDelta, pjSrc, psoSrc->lDelta, cx, cy);
}

/* ROUND CORNERS **************************************************************/

//# Coverage 0..255 of pixel (x, y) of a corner square of radius r, the arc
//# centre at (r, r); 4x4 samples per pixel
static
ULONG
DwmpCornerCoverage(
    _In_ LONG x,
    _In_ LONG y,
    _In_ LONG r)
{
    LONG r2 = (r * 8) * (r * 8);
    ULONG cIn = 0;
    LONG i, j;

    for (j = 0; j < 4; j++)
    {
        for (i = 0; i < 4; i++)
        {
            //# In eighths of a pixel: sample centres at 1, 3, 5, 7
            LONG dx = (r * 8) - (x * 8 + 1 + 2 * i);
            LONG dy = (r * 8) - (y * 8 + 1 + 2 * j);

            if (dx <= 0 || dy <= 0 || dx * dx + dy * dy <= r2)
                cIn++;
        }
    }
    return cIn * 255 / 16;
}

//# The coverage of every pixel of a corner square, worked out once per radius
//# instead of sixteen samples per pixel per frame. Composition lock held
static
const UCHAR *
DwmpCornerTable(
    _In_ LONG r)
{
    LONG x, y;

    if (gDwmc.cCornerCov != r)
    {
        for (y = 0; y < r; y++)
        {
            for (x = 0; x < r; x++)
                gDwmc.ajCornerCov[y][x] = (UCHAR)DwmpCornerCoverage(x, y, r);
        }
        gDwmc.cCornerCov = r;
    }

    return &gDwmc.ajCornerCov[0][0];
}

//# The coverage of the inner edge of the outline: the arc of radius r - 1 with
//# the same centre, so the line is 1 px thick all the way round. Pixels in
//# the first row and column are the straight part of the outline: 0 there
static
const UCHAR *
DwmpCornerTableInner(
    _In_ LONG r)
{
    LONG x, y;

    if (gDwmc.cCornerCovIn != r)
    {
        for (y = 0; y < r; y++)
        {
            for (x = 0; x < r; x++)
            {
                gDwmc.ajCornerCovIn[y][x] = (x < 1 || y < 1 || r < 2) ?
                                            0 : (UCHAR)DwmpCornerCoverage(x - 1, y - 1, r - 1);
            }
        }
        gDwmc.cCornerCovIn = r;
    }

    return &gDwmc.ajCornerCovIn[0][0];
}

//# What was below the corners before the sprite went over it
static ULONG gaulCornerSave[4][DWM_CORNER_MAX * DWM_CORNER_MAX];

//# The corner squares of the window, clipped; FALSE where none is left
static
BOOLEAN
DwmpCornerRect(
    _In_ PDWM_SPRITE pRedir,
    _In_ ULONG iCorner,
    _In_ const RECTL *prclClip,
    _Out_ PRECTL prclSquare,
    _Out_ PRECTL prclPart)
{
    LONG r = pRedir->cCorner;

    if (!(pRedir->fCorners & (1 << iCorner)))
        return FALSE;

    prclSquare->left = (iCorner & 1) ? pRedir->rcl.right - r : pRedir->rcl.left;
    prclSquare->top = (iCorner & 2) ? pRedir->rcl.bottom - r : pRedir->rcl.top;
    prclSquare->right = prclSquare->left + r;
    prclSquare->bottom = prclSquare->top + r;

    return DwmpIntersect(prclPart, prclSquare, prclClip);
}

static
VOID
DwmpSaveCorners(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prclClip)
{
    RECTL rclSq, rcl;
    ULONG i;
    LONG x, y;

    for (i = 0; i < 4; i++)
    {
        if (!DwmpCornerRect(pRedir, i, prclClip, &rclSq, &rcl))
            continue;

        for (y = rcl.top; y < rcl.bottom; y++)
        {
            PULONG pul = (PULONG)((PUCHAR)psoDst->pvScan0 + y * psoDst->lDelta);
            for (x = rcl.left; x < rcl.right; x++)
                gaulCornerSave[i][(y - rclSq.top) * DWM_CORNER_MAX + (x - rclSq.left)] = pul[x];
        }
    }
}

//# Mirrored per corner so that the arc always faces outwards.
//#
//# With DWMSF_OUTLINE the pixels between the outer arc and the arc one pixel
//# in take the outline colour first, so the line runs on round the corner and
//# meets the straight line the window drew itself. The window content shows
//# through where the inner coverage says so, the whole is then blended over
//# what was below by the outer coverage, the same rule as a rounded rectangle
//# with a border: mix(outline, content, inner), then mix(below, that, outer)
static
VOID
DwmpBlendCorners(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prclClip)
{
    LONG r = pRedir->cCorner;
    BOOLEAN bOutline = !!(pRedir->fl & DWMSF_OUTLINE);
    UCHAR jOutB = (UCHAR)((pRedir->crOutline >> 16) & 0xFF);
    UCHAR jOutG = (UCHAR)((pRedir->crOutline >> 8) & 0xFF);
    UCHAR jOutR = (UCHAR)(pRedir->crOutline & 0xFF);
    RECTL rclSq, rcl;
    const UCHAR *pjCov, *pjCovIn = NULL;
    ULONG i;
    LONG x, y;

    if (r <= 0 || r > DWM_CORNER_MAX)
        return;

    pjCov = DwmpCornerTable(r);
    if (bOutline)
        pjCovIn = DwmpCornerTableInner(r);

    for (i = 0; i < 4; i++)
    {
        if (!DwmpCornerRect(pRedir, i, prclClip, &rclSq, &rcl))
            continue;

        for (y = rcl.top; y < rcl.bottom; y++)
        {
            PULONG pul = (PULONG)((PUCHAR)psoDst->pvScan0 + y * psoDst->lDelta);
            LONG ly = y - rclSq.top;
            LONG cy = (i & 2) ? (r - 1 - ly) : ly;

            for (x = rcl.left; x < rcl.right; x++)
            {
                LONG lx = x - rclSq.left;
                LONG cx = (i & 1) ? (r - 1 - lx) : lx;
                ULONG ulCov = pjCov[cy * DWM_CORNER_MAX + cx];
                ULONG ulInv = 255 - ulCov;
                PUCHAR pjNew = (PUCHAR)&pul[x];
                PUCHAR pjOld = (PUCHAR)&gaulCornerSave[i][ly * DWM_CORNER_MAX + lx];

                if (bOutline)
                {
                    ULONG ulIn = pjCovIn[cy * DWM_CORNER_MAX + cx];

                    if (ulIn != 255)
                    {
                        ULONG ulLine = 255 - ulIn;

                        pjNew[0] = (UCHAR)DWM_MUL255(pjNew[0] * ulIn + jOutB * ulLine, 1);
                        pjNew[1] = (UCHAR)DWM_MUL255(pjNew[1] * ulIn + jOutG * ulLine, 1);
                        pjNew[2] = (UCHAR)DWM_MUL255(pjNew[2] * ulIn + jOutR * ulLine, 1);
                    }
                }

                if (ulCov == 255)
                    continue;

                pjNew[0] = (UCHAR)DWM_MUL255(pjNew[0] * ulCov + pjOld[0] * ulInv, 1);
                pjNew[1] = (UCHAR)DWM_MUL255(pjNew[1] * ulCov + pjOld[1] * ulInv, 1);
                pjNew[2] = (UCHAR)DWM_MUL255(pjNew[2] * ulCov + pjOld[2] * ulInv, 1);
            }
        }
    }
}

static
VOID
DwmpDrawSpriteInner(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prclClip);

static
VOID
DwmpDrawSprite(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prclClip)
{
    if (!(pRedir->fl & DWMSF_ROUND))
    {
        DwmpDrawSpriteInner(psoDst, pRedir, prclClip);
        return;
    }

    //# The shadow goes first so the corners blend over it
    if (pRedir->fl & DWMSF_SHADOW)
    {
        RECTL rcl;
        if (DwmpIntersect(&rcl, &pRedir->rclBounds, prclClip))
            DwmpDrawSpriteShadow(psoDst, pRedir, &rcl);
    }

    DwmpSaveCorners(psoDst, pRedir, prclClip);
    {
        ULONG fl = pRedir->fl;
        pRedir->fl &= ~DWMSF_SHADOW;
        DwmpDrawSpriteInner(psoDst, pRedir, prclClip);
        pRedir->fl = fl;
    }
    DwmpBlendCorners(psoDst, pRedir, prclClip);
}

static
VOID
DwmpDrawSpriteInner(
    _In_ DWM_SURF *psoDst,
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prclClip)
{
    RECTL rcl, rclPart, rclWnd;
    ULONG i;

    if ((pRedir->fl & DWMSF_SHADOW) && DwmpIntersect(&rcl, &pRedir->rclBounds, prclClip))
        DwmpDrawSpriteShadow(psoDst, pRedir, &rcl);

    /* Never read past what the surface holds */
    rclWnd.left = pRedir->rcl.left;
    rclWnd.top = pRedir->rcl.top;
    rclWnd.right = min(pRedir->rcl.right, pRedir->rcl.left + pRedir->sizl.cx);
    rclWnd.bottom = min(pRedir->rcl.bottom, pRedir->rcl.top + pRedir->sizl.cy);

    if (!DwmpIntersect(&rcl, &rclWnd, prclClip))
        return;

    //# The damage was grown to the whole glass, so this sees all of it
    if ((pRedir->fl & (DWMSF_BLUR | DWMSF_FRAME)) == (DWMSF_BLUR | DWMSF_FRAME))
    {
        //# Only the frame bands are glass, the client below is never seen
        RECTL arcl[4];
        ULONG c = DwmpSubtract(&rcl, &pRedir->rclSolid, arcl);

        for (i = 0; i < c; i++)
            DwmpBlurRect(psoDst, &arcl[i], pRedir->cBlur);
    }
    else if (pRedir->fl & DWMSF_BLUR)
    {
        DwmpBlurRect(psoDst, &rcl, pRedir->cBlur);
    }

    if (!(pRedir->fl & DWMSF_REGION))
    {
        if (pRedir->fl & DWMSF_FRAME)
            DwmpDrawFramePart(psoDst, pRedir, &rcl);
        else
            DwmpDrawSpritePart(psoDst, pRedir, &rcl);
        return;
    }

    for (i = 0; i < pRedir->cRgnRects; i++)
    {
        rclPart = pRedir->prclRgn[i];
        rclPart.left += pRedir->rcl.left;
        rclPart.right += pRedir->rcl.left;
        rclPart.top += pRedir->rcl.top;
        rclPart.bottom += pRedir->rcl.top;

        if (DwmpIntersect(&rclPart, &rclPart, &rcl))
        {
            if (pRedir->fl & DWMSF_FRAME)
                DwmpDrawFramePart(psoDst, pRedir, &rclPart);
            else
                DwmpDrawSpritePart(psoDst, pRedir, &rclPart);
        }
    }
}

//# Whether the sprite paints every pixel of prcl opaque, so nothing below it
//# has to be drawn there
static
BOOLEAN
DwmpHidesBelow(
    _In_ PDWM_SPRITE pRedir,
    _In_ const RECTL *prcl)
{
    RECTL rclSq, rclHit;
    ULONG i;

    if (!(pRedir->fl & DWMSF_VISIBLE) || !pRedir->Surf.pvScan0 ||
        !DwmpContains(&pRedir->rcl, prcl) ||
        (pRedir->rcl.right - pRedir->rcl.left) > pRedir->sizl.cx ||
        (pRedir->rcl.bottom - pRedir->rcl.top) > pRedir->sizl.cy)
    {
        return FALSE;
    }

    if (!(pRedir->fl & DWMSF_BLENDED))
        return TRUE;

    //# A glass frame is a plain copy inside its solid part, the client, as
    //# long as no round corner reaches in. Nothing else of it is see-through
    if ((pRedir->fl & (DWMSF_ALPHA | DWMSF_COLORKEY | DWMSF_PIXELALPHA | DWMSF_REGION)) ||
        !(pRedir->fl & DWMSF_FRAME) ||
        !DwmpContains(&pRedir->rclSolid, prcl))
    {
        return FALSE;
    }

    if (pRedir->fl & DWMSF_ROUND)
    {
        for (i = 0; i < 4; i++)
        {
            if (DwmpCornerRect(pRedir, i, prcl, &rclSq, &rclHit))
                return FALSE;
        }
    }

    return TRUE;
}

VOID
DwmpComposeRect(
    _In_ DWM_SURF *psoDst,
    _In_ const RECTL *prcl)
{
    PLIST_ENTRY ple, pleStart = &gDwmc.leSprites;
    PDWM_SPRITE pRedir;
    LONG y;

    /* The topmost opaque sprite that covers all of it hides what is below */
    for (ple = gDwmc.leSprites.Flink; ple != &gDwmc.leSprites; ple = ple->Flink)
    {
        pRedir = CONTAINING_RECORD(ple, DWM_SPRITE, leZ);

        if (DwmpHidesBelow(pRedir, prcl))
        {
            pleStart = ple->Flink;
            break;
        }
    }

    if (pleStart == &gDwmc.leSprites)
    {
        /* Nothing covers it: no desktop yet, start from black */
        for (y = prcl->top; y < prcl->bottom; y++)
        {
            RtlZeroMemory((PUCHAR)psoDst->pvScan0 + y * psoDst->lDelta + prcl->left * 4,
                          (SIZE_T)(prcl->right - prcl->left) * 4);
        }
    }

    /* Bottom to top from there */
    for (ple = pleStart->Blink; ple != &gDwmc.leSprites; ple = ple->Blink)
    {
        pRedir = CONTAINING_RECORD(ple, DWM_SPRITE, leZ);

        if ((pRedir->fl & DWMSF_VISIBLE) && pRedir->Surf.pvScan0)
            DwmpDrawSprite(psoDst, pRedir, prcl);
    }
}

//# Blur reads around each pixel, so a glass is only ever composed whole: a
//# rectangle that touches it grows over it. A glass frame blurs each of its
//# bands on its own (DwmpDrawSpriteInner), so only the bands touched have to
//# come along, and the client, a plain copy, none at all. Composing the bands
//# alone gives the very pixels composing the whole window would.
//# Composition lock held
VOID
DwmpGrowForGlass(
    _Inout_ PRECTL prcl)
{
    PLIST_ENTRY ple;
    BOOLEAN bGrown;

    //# Every step makes the rectangle bigger, inside the screen: this ends
    do
    {
        bGrown = FALSE;

        for (ple = gDwmc.leSprites.Flink; ple != &gDwmc.leSprites; ple = ple->Flink)
        {
            PDWM_SPRITE pRedir = CONTAINING_RECORD(ple, DWM_SPRITE, leZ);
            RECTL rclHit, rclBase, arcl[4];
            ULONG i, c;

            //# What is below an opaque cover is never drawn here, glass or not:
            //# DwmpComposeRect starts at the same cover
            if (DwmpHidesBelow(pRedir, prcl))
                break;

            if ((pRedir->fl & (DWMSF_VISIBLE | DWMSF_BLUR)) != (DWMSF_VISIBLE | DWMSF_BLUR) ||
                !DwmpIntersect(&rclHit, &pRedir->rcl, prcl))
            {
                continue;
            }

            if (!(pRedir->fl & DWMSF_FRAME) || !pRedir->Surf.pvScan0)
            {
                //# All of it is glass
                if (!DwmpIntersect(&rclBase, &pRedir->rcl, &gDwmc.rclScreen) ||
                    DwmpContains(prcl, &rclBase))
                {
                    continue;
                }

                DwmpUnion(prcl, &rclBase);
                bGrown = TRUE;
                continue;
            }

            //# The bands exactly as a compose of the whole window cuts them:
            //# what the surface holds, on the screen, less the solid part
            rclBase.left = pRedir->rcl.left;
            rclBase.top = pRedir->rcl.top;
            rclBase.right = min(pRedir->rcl.right, pRedir->rcl.left + pRedir->sizl.cx);
            rclBase.bottom = min(pRedir->rcl.bottom, pRedir->rcl.top + pRedir->sizl.cy);
            if (!DwmpIntersect(&rclBase, &rclBase, &gDwmc.rclScreen))
                continue;

            c = DwmpSubtract(&rclBase, &pRedir->rclSolid, arcl);
            for (i = 0; i < c; i++)
            {
                if (DwmpIntersect(&rclHit, &arcl[i], prcl) && !DwmpContains(prcl, &arcl[i]))
                {
                    DwmpUnion(prcl, &arcl[i]);
                    bGrown = TRUE;
                }
            }
        }
    } while (bGrown);
}
/* EOF */
