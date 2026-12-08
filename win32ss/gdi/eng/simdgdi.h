/*
 * PROJECT:     NocturnalOS win32k
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Vector versions of the GDI pixel loops, one tier per inclusion
 * FILE:        win32ss/gdi/eng/simdgdi.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 *
 * Included by simd.c after simdtier.h, once per tier. Every function gives
 * bit for bit what the scalar function next to it in simd.c gives, which is
 * what the C code of the DIB engine always did:
 *
 *   x / 255 truncated is (x + 1 + (x >> 8)) >> 8 for x <= 65025, and every
 *   product here is at most 255 * 255; (256 - m) * d + m * f is at most
 *   255 * 256. So all of it fits 16 bit lanes.
 *
 * The scalar helpers GrepSwapRB, GrepAlphaPixel and GrepMaskPixel do the
 * pixels left over at the end of a row.
 */

/* DIB_32BPP_AlphaBlend without stretching: 32 bpp onto 32 bpp */
static GK_ATTR
VOID
GK_NAME(GrepAlphaRows)(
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
    const BOOLEAN bScale = (ulSca != 255);
    const BOOLEAN bQuick = bSrcAlpha && !bScale;
    const GK_W vSca = GkSet1W((unsigned short)ulSca);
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
            GK_V vD;
            GK_W vSLo, vSHi, vALo, vAHi;

            if (bSwapRB)
                vS = GkSwapRB(vS);

            if (bQuick)
            {
                /* Icons and theme parts are mostly clear or opaque: a clear
                 * source leaves the pixels alone, an opaque one replaces them */
                if (GkMoveMask((GK_V)(vS == vZero)) == GK_MASK_ALL)
                    continue;

                if (GkMoveMask((GK_V)((vS & vAlpha) == vAlpha)) == GK_MASK_ALL)
                {
                    GkStore(&pulD[x], vS);
                    continue;
                }
            }

            vSLo = GkLo(vS);
            vSHi = GkHi(vS);
            if (bScale)
            {
                vSLo = GkDiv255Trunc(vSLo * vSca);
                vSHi = GkDiv255Trunc(vSHi * vSca);
            }

            if (bSrcAlpha)
            {
                vALo = GkSplatAlpha(vSLo);
                vAHi = GkSplatAlpha(vSHi);
            }
            else
            {
                vALo = vSca;
                vAHi = vSca;
            }

            /* Clamped at 255 by the pack, as Clamp8 does */
            vD = GkLoad(&pulD[x]);
            GkStore(&pulD[x],
                    GkPack(GkDiv255Trunc(GkLo(vD) * ((unsigned short)255 - vALo)) + vSLo,
                           GkDiv255Trunc(GkHi(vD) * ((unsigned short)255 - vAHi)) + vSHi));
        }

        for (; x < cx; x++)
        {
            ULONG ulS = bSwapRB ? GrepSwapRB(pulS[x]) : pulS[x];

            pulD[x] = GrepAlphaPixel(pulD[x], ulS, ulSca, bSrcAlpha);
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}

/* AlphaBltMask: antialiased text, an 8 bpp coverage mask in one colour */
static GK_ATTR
VOID
GK_NAME(GrepMaskRows)(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjMask,
    _In_ LONG lMaskDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulColor)
{
    const GK_V vColor = GkSet1(ulColor);
    const GK_W vF = GkLo(vColor);
    const GK_V vZero = GkSet1(0);
    const GK_V vOnes = GkSet1(0xFFFFFFFFu);
    LONG x;

    while (cy-- > 0)
    {
        PULONG pulD = (PULONG)pjDst;

        for (x = 0; x + GK_N <= cx; x += GK_N)
        {
            GK_V vM = GkSpreadMask(&pjMask[x]);
            GK_V vClear = (GK_V)(vM == vZero);
            GK_V vFull = (GK_V)(vM == vOnes);
            GK_V vD, vNew;
            GK_W vMLo, vMHi;
            int iClear = GkMoveMask(vClear);

            /* Between the strokes of a glyph, and inside them */
            if (iClear == GK_MASK_ALL)
                continue;

            if (GkMoveMask(vFull) == GK_MASK_ALL)
            {
                GkStore(&pulD[x], vColor);
                continue;
            }

            vD = GkLoad(&pulD[x]);
            vMLo = GkLo(vM);
            vMHi = GkHi(vM);

            /* bg + ((m * (fg - bg)) >> 8), the floor taken on the whole sum */
            vNew = GkPack((GkLo(vD) * ((unsigned short)256 - vMLo) + vF * vMLo) >> 8,
                          (GkHi(vD) * ((unsigned short)256 - vMHi) + vF * vMHi) >> 8) & 0x00FFFFFFu;

            vNew = GkSelect(vFull, vColor, vNew);
            if (iClear)
                vNew = GkSelect(vClear, vD, vNew);

            GkStore(&pulD[x], vNew);
        }

        for (; x < cx; x++)
            pulD[x] = GrepMaskPixel(pulD[x], pjMask[x], ulColor);

        pjDst += lDstDelta;
        pjMask += lMaskDelta;
    }
}

/* DIB_32BPP_TransparentBlt without stretching: pixels of the key colour are holes */
static GK_ATTR
VOID
GK_NAME(GrepKeyCopyRows)(
    _Inout_ PUCHAR pjDst,
    _In_ LONG lDstDelta,
    _In_ const UCHAR *pjSrc,
    _In_ LONG lSrcDelta,
    _In_ LONG cx,
    _In_ LONG cy,
    _In_ ULONG ulKey,
    _In_ BOOLEAN bSwapRB)
{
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
            GK_V vHole = (GK_V)((vS & vRgb) == vKey);
            int iHole = GkMoveMask(vHole);

            if (iHole == GK_MASK_ALL)
                continue;

            /* The key is a colour of the source, the translation comes after */
            if (bSwapRB)
                vS = GkSwapRB(vS);
            if (iHole)
                vS = GkSelect(vHole, GkLoad(&pulD[x]), vS);

            GkStore(&pulD[x], vS);
        }

        for (; x < cx; x++)
        {
            ULONG ulS = pulS[x];

            if ((ulS & 0x00FFFFFF) != ulKey)
                pulD[x] = bSwapRB ? GrepSwapRB(ulS) : ulS;
        }

        pjDst += lDstDelta;
        pjSrc += lSrcDelta;
    }
}
