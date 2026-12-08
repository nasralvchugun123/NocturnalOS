/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The GDI pixel loops in plain C the tier without vectors, and
 *              the pixels at the end of a row for the others
 * FILE:        win32ss/gdi/eng/simdref.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 *
 * Each pixel comes out as the DIB engine's own loop makes it: AlphaBlend as
 * DIB_32BPP_AlphaBlend, the text mask as AlphaBltMask with translations that
 * only swap red and blue, the colour key as DIB_32BPP_TransparentBlt.
 */

#pragma once

/* EXLATEOBJ_iXlateRGBtoBGR */
FORCEINLINE
ULONG
GrepSwapRB(
    _In_ ULONG ul)
{
    return (ul & 0xFF00FF00) | ((ul >> 16) & 0xFF) | ((ul & 0xFF) << 16);
}

/* One pixel of DIB_32BPP_AlphaBlend: all four bytes alike */
FORCEINLINE
ULONG
GrepAlphaPixel(
    _In_ ULONG ulD,
    _In_ ULONG ulS,
    _In_ ULONG ulSca,
    _In_ BOOLEAN bSrcAlpha)
{
    ULONG aul[4], ulAlpha, ulInv, ulOut = 0, i;

    for (i = 0; i < 4; i++)
        aul[i] = (((ulS >> (8 * i)) & 0xFF) * ulSca) / 255;

    ulAlpha = bSrcAlpha ? aul[3] : ulSca;
    ulInv = 255 - ulAlpha;

    for (i = 0; i < 4; i++)
    {
        ULONG ul = (((ulD >> (8 * i)) & 0xFF) * ulInv) / 255 + aul[i];

        ulOut |= min(ul, 255) << (8 * i);
    }

    return ulOut;
}

/* One pixel of AlphaBltMask */
FORCEINLINE
ULONG
GrepMaskPixel(
    _In_ ULONG ulD,
    _In_ ULONG ulMask,
    _In_ ULONG ulColor)
{
    ULONG ulOut = 0, i;

    if (ulMask == 0)
        return ulD;
    if (ulMask == 0xFF)
        return ulColor;

    for (i = 0; i < 3; i++)
    {
        INT iBg = (INT)((ulD >> (8 * i)) & 0xFF);
        INT iFg = (INT)((ulColor >> (8 * i)) & 0xFF);

        ulOut |= (ULONG)(BYTE)((((INT)ulMask * (iFg - iBg)) >> 8) + iBg) << (8 * i);
    }

    return ulOut;
}

static
VOID
GrepAlphaRows_C(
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
    LONG x;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x < cx; x++)
        {
            ULONG ulS = bSwapRB ? GrepSwapRB(pulS[x]) : pulS[x];

            pulD[x] = GrepAlphaPixel(pulD[x], ulS, ulSca, bSrcAlpha);
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

static
VOID
GrepMaskRows_C(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjMask,
    _In_ LONG lMaskDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulColor)
{
    LONG x;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;

        for (x = 0; x < cx; x++)
            pulD[x] = GrepMaskPixel(pulD[x], pjMask[x], ulColor);

        pjDst += lDstDelta;
        pjMask += lMaskDelta;
    }
}

static
VOID
GrepKeyCopyRows_C(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulKey,
    _In_ BOOLEAN bSwapRB)
{
    LONG x;

    ulKey &= 0x00FFFFFF;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;
        const ULONG *pulS = (const ULONG *)pjSrc;

        for (x = 0; x < cx; x++)
        {
            ULONG ulS = pulS[x];

            if ((ulS & 0x00FFFFFF) != ulKey)
                pulD[x] = bSwapRB ? GrepSwapRB(ulS) : ulS;
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}
