/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Vector versions of the pixel loops of the compositor, one tier per inclusion
 * FILE:        win32ss/user/ntuser/dwmkern.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 *
 * Included by dwm.c after simdtier.h, once per tier (SSE2, SSE4.1, AVX2).
 * Each function gives exactly the pixels of the C loop of the same name in
 * dwm.c: all the products fit 16 bit lanes (255 * 255 + 128 + 254 < 65536),
 * the box sums too (255 * 65), so the same rounding is done four or eight
 * pixels at a time. The pixels left over at the end of a row go the C way.
 *
 * Needs DWM_MUL255, UCHAR, PUCHAR, ULONG, PULONG and LONG from the includer.
 */

/* The whole sprite at one opacity: DwmpBlendRows */
static GK_ATTR
VOID
GK_NAME(DwmpBlendRows)(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulAlpha)
{
    const ULONG ulInv = 255 - ulAlpha;
    const GK_W vA = GkSet1W((unsigned short)ulAlpha);
    const GK_W vInv = GkSet1W((unsigned short)ulInv);
    LONG x;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x + GK_N <= cx; x += GK_N)
        {
            GK_V vS = GkLoad(&pulS[x]);
            GK_V vD = GkLoad(&pulD[x]);

            GkStore(&pulD[x], GkKeepAlpha(GkPack(GkDiv255Round(GkLo(vS) * vA + GkLo(vD) * vInv),
                                                 GkDiv255Round(GkHi(vS) * vA + GkHi(vD) * vInv)), vD));
        }

        for (; x < cx; x++)
        {
            PUCHAR pjD = (PUCHAR)&pulD[x];
            const UCHAR *pjS = (const UCHAR *)&pulS[x];

            pjD[0] = (UCHAR)DWM_MUL255(pjS[0] * ulAlpha + pjD[0] * ulInv, 1);
            pjD[1] = (UCHAR)DWM_MUL255(pjS[1] * ulAlpha + pjD[1] * ulInv, 1);
            pjD[2] = (UCHAR)DWM_MUL255(pjS[2] * ulAlpha + pjD[2] * ulInv, 1);
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

/* Key pixels are holes, the rest goes at the given opacity: DwmpKeyRows */
static GK_ATTR
VOID
GK_NAME(DwmpKeyRows)(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulKey,
    _In_ ULONG ulAlpha)
{
    const ULONG ulInv = 255 - ulAlpha;
    const GK_W vA = GkSet1W((unsigned short)ulAlpha);
    const GK_W vInv = GkSet1W((unsigned short)ulInv);
    const GK_V vKey = GkSet1(ulKey & 0x00FFFFFFu);
    const GK_V vRgb = GkSet1(0x00FFFFFFu);
    LONG x;

    ulKey &= 0x00FFFFFF;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x + GK_N <= cx; x += GK_N)
        {
            GK_V vS = GkLoad(&pulS[x]);
            GK_V vD = GkLoad(&pulD[x]);
            GK_V vHole = (GK_V)((vS & vRgb) == vKey);
            GK_V vNew;

            if (ulAlpha == 255)
                vNew = vS;
            else
                vNew = GkKeepAlpha(GkPack(GkDiv255Round(GkLo(vS) * vA + GkLo(vD) * vInv),
                                          GkDiv255Round(GkHi(vS) * vA + GkHi(vD) * vInv)), vD);

            GkStore(&pulD[x], GkSelect(vHole, vD, vNew));
        }

        for (; x < cx; x++)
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

/* Premultiplied source over destination, times a constant opacity: DwmpPremulRows */
static GK_ATTR
VOID
GK_NAME(DwmpPremulRows)(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulAlpha)
{
    const GK_W vA = GkSet1W((unsigned short)ulAlpha);
    const GK_V vZero = GkSet1(0);
    const GK_V vAlpha = GkSet1(0xFF000000u);
    LONG x;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x + GK_N <= cx; x += GK_N)
        {
            GK_V vS = GkLoad(&pulS[x]);
            GK_V vD, vNew, vSa;
            GK_W vSLo, vSHi, vInvLo, vInvHi;

            if (ulAlpha == 255)
            {
                /* Mostly clear or opaque: left alone, or the colour of the source */
                if (GkMoveMask((GK_V)((vS & vAlpha) == vZero)) == GK_MASK_ALL)
                    continue;

                if (GkMoveMask((GK_V)((vS & vAlpha) == vAlpha)) == GK_MASK_ALL)
                {
                    GkStore(&pulD[x], GkKeepAlpha(vS, GkLoad(&pulD[x])));
                    continue;
                }
            }

            vD = GkLoad(&pulD[x]);
            vSLo = GkDiv255Round(GkLo(vS) * vA);
            vSHi = GkDiv255Round(GkHi(vS) * vA);

            /* 255 less the source alpha of each pixel, in all four of its lanes */
            vInvLo = (unsigned short)255 - GkSplatAlpha(vSLo);
            vInvHi = (unsigned short)255 - GkSplatAlpha(vSHi);

            /* Clamped at 255 by the pack, as the min() of the C loop */
            vNew = GkPack(vSLo + GkDiv255Round(GkLo(vD) * vInvLo),
                          vSHi + GkDiv255Round(GkHi(vD) * vInvHi));

            /* Pixels whose alpha comes to nothing are left alone */
            vSa = GkPack(vSLo, vSHi) & vAlpha;
            GkStore(&pulD[x], GkSelect((GK_V)(vSa == vZero), vD, GkKeepAlpha(vNew, vD)));
        }

        for (; x < cx; x++)
        {
            PUCHAR pjD = (PUCHAR)&pulD[x];
            const UCHAR *pjS = (const UCHAR *)&pulS[x];
            ULONG ulSa = DWM_MUL255(pjS[3], ulAlpha);
            ULONG ulInv, ulB, ulG, ulR;

            if (ulSa == 0)
                continue;

            ulInv = 255 - ulSa;
            ulB = DWM_MUL255(pjS[0], ulAlpha) + DWM_MUL255(pjD[0], ulInv);
            ulG = DWM_MUL255(pjS[1], ulAlpha) + DWM_MUL255(pjD[1], ulInv);
            ulR = DWM_MUL255(pjS[2], ulAlpha) + DWM_MUL255(pjD[2], ulInv);

            pjD[0] = (UCHAR)min(ulB, 255);
            pjD[1] = (UCHAR)min(ulG, 255);
            pjD[2] = (UCHAR)min(ulR, 255);
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

/* Key pixels tint the blurred backdrop, the rest is copied: DwmpGlassRows */
static GK_ATTR
VOID
GK_NAME(DwmpGlassRows)(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulKey,
    _In_ ULONG ulAlpha)
{
    const ULONG ulInv = 255 - ulAlpha;
    const ULONG ulTb = (ulKey & 0xFF) * ulAlpha;
    const ULONG ulTg = ((ulKey >> 8) & 0xFF) * ulAlpha;
    const ULONG ulTr = ((ulKey >> 16) & 0xFF) * ulAlpha;
    const GK_W vInv = GkSet1W((unsigned short)ulInv);
    const GK_W vTint = GkSetPix4W((unsigned short)ulTb, (unsigned short)ulTg, (unsigned short)ulTr, 0);
    const GK_V vKey = GkSet1(ulKey & 0x00FFFFFFu);
    const GK_V vRgb = GkSet1(0x00FFFFFFu);
    LONG x;

    ulKey &= 0x00FFFFFF;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x + GK_N <= cx; x += GK_N)
        {
            GK_V vS = GkLoad(&pulS[x]);
            GK_V vGlass = (GK_V)((vS & vRgb) == vKey);
            GK_V vD, vTinted;

            /* Nothing of the key here: a plain copy */
            if (GkMoveMask(vGlass) == 0)
            {
                GkStore(&pulD[x], vS);
                continue;
            }

            vD = GkLoad(&pulD[x]);
            vTinted = GkPack(GkDiv255Round(vTint + GkLo(vD) * vInv),
                             GkDiv255Round(vTint + GkHi(vD) * vInv));

            GkStore(&pulD[x], GkSelect(vGlass, GkKeepAlpha(vTinted, vD), vS));
        }

        for (; x < cx; x++)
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

/* A run of the shadow: every pixel times its multipliers, four 16 bit lanes
 * a pixel (the fourth is 255, which keeps the byte: DWM_MUL255(x, 255) == x).
 * bOne: one pixel's multipliers for the whole run */
static GK_ATTR
VOID
GK_NAME(DwmpShadowSpan)(
    _Inout_ PULONG pul,
    _In_ LONG c,
    _In_ const unsigned short *pusMul,
    _In_ BOOLEAN bOne)
{
    LONG x = 0;

    if (bOne)
    {
        const GK_W vM = GkSetPix4W(pusMul[0], pusMul[1], pusMul[2], pusMul[3]);

        for (; x + GK_N <= c; x += GK_N)
        {
            GK_V v = GkLoad(&pul[x]);

            GkStore(&pul[x], GkPack(GkDiv255Round(GkLo(v) * vM), GkDiv255Round(GkHi(v) * vM)));
        }
    }
    else
    {
        for (; x + GK_N <= c; x += GK_N)
        {
            GK_V v = GkLoad(&pul[x]);

            GkStore(&pul[x], GkPack(GkDiv255Round(GkLo(v) * GkLoadMulLo(pusMul + x * 4)),
                                    GkDiv255Round(GkHi(v) * GkLoadMulHi(pusMul + x * 4))));
        }
    }

    for (; x < c; x++)
    {
        const unsigned short *pus = bOne ? pusMul : pusMul + x * 4;
        PUCHAR pj = (PUCHAR)&pul[x];

        pj[0] = (UCHAR)DWM_MUL255(pj[0], pus[0]);
        pj[1] = (UCHAR)DWM_MUL255(pj[1], pus[1]);
        pj[2] = (UCHAR)DWM_MUL255(pj[2], pus[2]);
    }
}

/* cxStrip columns of the screen into the packed strip */
static GK_ATTR
VOID
GK_NAME(DwmpPackStrip)(
    _Out_ PULONG pulStrip,
    _In_ const UCHAR *pjCol,
    _In_ LONG lDelta,
    _In_ LONG cxStrip,
    _In_ LONG cy)
{
    LONG x, y;

    for (y = 0; y < cy; y++)
    {
        const ULONG *pulSrc = (const ULONG *)(pjCol + y * lDelta);
        PULONG pulDst = pulStrip + y * cxStrip;

        for (x = 0; x + GK_N <= cxStrip; x += GK_N)
            GkStore(&pulDst[x], GkLoad(&pulSrc[x]));
        for (; x < cxStrip; x++)
            pulDst[x] = pulSrc[x];
    }
}

/* One box pass down the columns from x0 on, GK_N at a time: DwmpBoxLine on
 * each column. pulStrip holds them packed as they are now, the result goes
 * to the screen at pjCol. Gives back the first column not done */
static GK_ATTR
LONG
GK_NAME(DwmpBoxStrip)(
    _Inout_ PUCHAR pjCol,
    _In_ LONG lDelta,
    _In_ const ULONG *pulStrip,
    _In_ LONG cxStrip,
    _In_ LONG cy,
    _In_ LONG r,
    _In_ LONG x0)
{
    const GK_W vInv = GkSet1W((unsigned short)((65536 + r) / (2 * r + 1)));
    LONG y, i;

    for (; x0 + GK_N <= cxStrip; x0 += GK_N)
    {
        GK_W vSumLo = GkSet1W(0), vSumHi = GkSet1W(0);

        for (i = -r; i <= r; i++)
        {
            GK_V v = GkLoad(pulStrip + min(max(i, 0), cy - 1) * cxStrip + x0);

            vSumLo += GkLo(v);
            vSumHi += GkHi(v);
        }

        for (y = 0; y < cy; y++)
        {
            GK_V vIn = GkLoad(pulStrip + min(y + r + 1, cy - 1) * cxStrip + x0);
            GK_V vOut = GkLoad(pulStrip + max(y - r, 0) * cxStrip + x0);
            GK_V vNew = GkPack(GkMulHi(vSumLo, vInv), GkMulHi(vSumHi, vInv));

            GkStore(pjCol + y * lDelta + x0 * 4,
                    GkKeepAlpha(vNew, GkLoad(pulStrip + y * cxStrip + x0)));

            vSumLo += GkLo(vIn) - GkLo(vOut);
            vSumHi += GkHi(vIn) - GkHi(vOut);
        }
    }

    return x0;
}

/* One box pass along GK_N rows at once: DwmpBoxLine on each of them. The rows
 * go into the band as its columns, pulBand[x * GK_N + k] being pixel x of row
 * k, the band is boxed down like a strip, and every GK_N results go back into
 * the rows transposed. pulBand holds cx * GK_N pixels */
static GK_ATTR
VOID
GK_NAME(DwmpBoxBand)(
    _Inout_ PUCHAR pjRow0,
    _In_ LONG lDelta,
    _In_ LONG cx,
    _In_ LONG r,
    _Out_ PULONG pulBand)
{
    const GK_W vInv = GkSet1W((unsigned short)((65536 + r) / (2 * r + 1)));
    GK_W vSumLo = GkSet1W(0), vSumHi = GkSet1W(0);
    GK_V av[GK_N];
    LONG x, k, i;

    for (x = 0; x + GK_N <= cx; x += GK_N)
    {
        for (k = 0; k < GK_N; k++)
            av[k] = GkLoad(pjRow0 + k * lDelta + x * 4);

        GkTranspose(av);

        for (k = 0; k < GK_N; k++)
            GkStore(pulBand + (x + k) * GK_N, av[k]);
    }

    for (; x < cx; x++)
    {
        for (k = 0; k < GK_N; k++)
            pulBand[x * GK_N + k] = *(const ULONG *)(pjRow0 + k * lDelta + x * 4);
    }

    for (i = -r; i <= r; i++)
    {
        GK_V v = GkLoad(pulBand + min(max(i, 0), cx - 1) * GK_N);

        vSumLo += GkLo(v);
        vSumHi += GkHi(v);
    }

    for (x = 0; x < cx; x += GK_N)
    {
        LONG cOut = min(GK_N, cx - x);

        if (cOut < GK_N)
        {
            for (k = 0; k < GK_N; k++)
                av[k] = GkSet1(0);
        }

        for (k = 0; k < cOut; k++)
        {
            LONG y = x + k;
            GK_V vIn = GkLoad(pulBand + min(y + r + 1, cx - 1) * GK_N);
            GK_V vOut = GkLoad(pulBand + max(y - r, 0) * GK_N);

            av[k] = GkKeepAlpha(GkPack(GkMulHi(vSumLo, vInv), GkMulHi(vSumHi, vInv)),
                                GkLoad(pulBand + y * GK_N));

            vSumLo += GkLo(vIn) - GkLo(vOut);
            vSumHi += GkHi(vIn) - GkHi(vOut);
        }

        /* Back to rows: av[k] is pixels x.. of row k */
        GkTranspose(av);

        if (cOut == GK_N)
        {
            for (k = 0; k < GK_N; k++)
                GkStore(pjRow0 + k * lDelta + x * 4, av[k]);
        }
        else
        {
            ULONG aul[GK_N];

            for (k = 0; k < GK_N; k++)
            {
                GkStore(aul, av[k]);
                for (i = 0; i < cOut; i++)
                    *(PULONG)(pjRow0 + k * lDelta + (x + i) * 4) = aul[i];
            }
        }
    }
}
