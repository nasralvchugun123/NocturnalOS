/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Shadow surface: GDI draws in cached memory, changed rectangles go to the frame buffer
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "framebuf.h"

/* The frame buffer is write combined: writes are cheap, reads back are not.
 * Everything GDI reads comes from the shadow, the frame buffer is only written */

static
BOOL
FbIsScreen(
    _In_opt_ SURFOBJ *pso)
{
    return pso && pso->dhpdev && ((PPDEV)pso->dhpdev)->hSurfEng == pso->hsurf;
}

VOID
FbFlushRect(
    _In_ PPDEV ppdev,
    _In_ const RECTL *prcl,
    _In_opt_ CLIPOBJ *pco)
{
    LONG Left, Top, Right, Bottom, y;
    ULONG Bytes;
    PUCHAR Src, Dst;

    if (!ppdev->ShadowPtr || !ppdev->ScreenPtr || ppdev->bPresentOwnsScreen)
        return;

    Left = min(prcl->left, prcl->right);
    Right = max(prcl->left, prcl->right);
    Top = min(prcl->top, prcl->bottom);
    Bottom = max(prcl->top, prcl->bottom);

    if (pco && pco->iDComplexity != DC_TRIVIAL)
    {
        Left = max(Left, pco->rclBounds.left);
        Top = max(Top, pco->rclBounds.top);
        Right = min(Right, pco->rclBounds.right);
        Bottom = min(Bottom, pco->rclBounds.bottom);
    }

    Left = max(Left, 0);
    Top = max(Top, 0);
    Right = min(Right, (LONG)ppdev->ScreenWidth);
    Bottom = min(Bottom, (LONG)ppdev->ScreenHeight);
    if (Left >= Right || Top >= Bottom)
        return;

    Bytes = (Right - Left) * ppdev->BytesPerPixel;
    Src = (PUCHAR)ppdev->ShadowPtr + Top * ppdev->ShadowDelta + Left * ppdev->BytesPerPixel;
    Dst = (PUCHAR)ppdev->ScreenPtr + Top * ppdev->ScreenDelta + Left * ppdev->BytesPerPixel;

    for (y = Top; y < Bottom; y++)
    {
        memcpy(Dst, Src, Bytes);
        Src += ppdev->ShadowDelta;
        Dst += ppdev->ScreenDelta;
    }
}

VOID
FbFlushAll(
    _In_ PPDEV ppdev)
{
    RECTL Full = { 0, 0, (LONG)ppdev->ScreenWidth, (LONG)ppdev->ScreenHeight };

    FbFlushRect(ppdev, &Full, NULL);
}

/* win32k keeps its own shadow (present.c): it takes the frame buffer and
 * writes it directly, one copy per frame instead of two */
ULONG APIENTRY
DrvEscape(
    IN SURFOBJ *pso,
    IN ULONG iEsc,
    IN ULONG cjIn,
    IN PVOID pvIn,
    IN ULONG cjOut,
    OUT PVOID pvOut)
{
    PPDEV ppdev = pso ? (PPDEV)pso->dhpdev : NULL;
    PFB_PRESENT_SCREEN pScreen = pvOut;

    UNREFERENCED_PARAMETER(cjIn);
    UNREFERENCED_PARAMETER(pvIn);

    if (!ppdev)
        return 0;

    switch (iEsc)
    {
        case FB_ESC_PRESENT_TAKE:
            if (!ppdev->ScreenPtr || (LONG)ppdev->ScreenDelta <= 0 ||
                cjOut < sizeof(*pScreen) || !pScreen)
                return 0;

            pScreen->cjSize = sizeof(*pScreen);
            pScreen->pvScreen = ppdev->ScreenPtr;
            pScreen->lDelta = (LONG)ppdev->ScreenDelta;
            pScreen->cx = ppdev->ScreenWidth;
            pScreen->cy = ppdev->ScreenHeight;
            pScreen->iFormat = ppdev->iDitherFormat;
            ppdev->bPresentOwnsScreen = TRUE;
            return 1;

        case FB_ESC_PRESENT_RELEASE:
            ppdev->bPresentOwnsScreen = FALSE;
            return 1;
    }

    return 0;
}

BOOL APIENTRY
DrvBitBlt(
    IN SURFOBJ *psoTrg,
    IN SURFOBJ *psoSrc,
    IN SURFOBJ *psoMask,
    IN CLIPOBJ *pco,
    IN XLATEOBJ *pxlo,
    IN RECTL *prclTrg,
    IN POINTL *pptlSrc,
    IN POINTL *pptlMask,
    IN BRUSHOBJ *pbo,
    IN POINTL *pptlBrush,
    IN ROP4 rop4)
{
    BOOL Ret = EngBitBlt(psoTrg, psoSrc, psoMask, pco, pxlo, prclTrg, pptlSrc,
                         pptlMask, pbo, pptlBrush, rop4);

    if (Ret && FbIsScreen(psoTrg))
        FbFlushRect((PPDEV)psoTrg->dhpdev, prclTrg, pco);

    return Ret;
}

BOOL APIENTRY
DrvCopyBits(
    IN SURFOBJ *psoDest,
    IN SURFOBJ *psoSrc,
    IN CLIPOBJ *pco,
    IN XLATEOBJ *pxlo,
    IN RECTL *prclDest,
    IN POINTL *pptlSrc)
{
    BOOL Ret = EngCopyBits(psoDest, psoSrc, pco, pxlo, prclDest, pptlSrc);

    if (Ret && FbIsScreen(psoDest))
        FbFlushRect((PPDEV)psoDest->dhpdev, prclDest, pco);

    return Ret;
}

BOOL APIENTRY
DrvLineTo(
    IN SURFOBJ *pso,
    IN CLIPOBJ *pco,
    IN BRUSHOBJ *pbo,
    IN LONG x1,
    IN LONG y1,
    IN LONG x2,
    IN LONG y2,
    IN RECTL *prclBounds,
    IN MIX mix)
{
    BOOL Ret = EngLineTo(pso, pco, pbo, x1, y1, x2, y2, prclBounds, mix);

    if (Ret && FbIsScreen(pso))
    {
        /* The bounds exclude the end point */
        RECTL Rect = { min(x1, x2), min(y1, y2), max(x1, x2) + 1, max(y1, y2) + 1 };

        FbFlushRect((PPDEV)pso->dhpdev, &Rect, pco);
    }

    return Ret;
}

BOOL APIENTRY
DrvStretchBlt(
    IN SURFOBJ *psoDest,
    IN SURFOBJ *psoSrc,
    IN SURFOBJ *psoMask,
    IN CLIPOBJ *pco,
    IN XLATEOBJ *pxlo,
    IN COLORADJUSTMENT *pca,
    IN POINTL *pptlHTOrg,
    IN RECTL *prclDest,
    IN RECTL *prclSrc,
    IN POINTL *pptlMask,
    IN ULONG iMode)
{
    BOOL Ret = EngStretchBlt(psoDest, psoSrc, psoMask, pco, pxlo, pca, pptlHTOrg,
                             prclDest, prclSrc, pptlMask, iMode);

    if (Ret && FbIsScreen(psoDest))
        FbFlushRect((PPDEV)psoDest->dhpdev, prclDest, pco);

    return Ret;
}

BOOL APIENTRY
DrvStretchBltROP(
    IN SURFOBJ *psoDest,
    IN SURFOBJ *psoSrc,
    IN SURFOBJ *psoMask,
    IN CLIPOBJ *pco,
    IN XLATEOBJ *pxlo,
    IN COLORADJUSTMENT *pca,
    IN POINTL *pptlHTOrg,
    IN RECTL *prclDest,
    IN RECTL *prclSrc,
    IN POINTL *pptlMask,
    IN ULONG iMode,
    IN BRUSHOBJ *pbo,
    IN DWORD rop4)
{
    BOOL Ret = EngStretchBltROP(psoDest, psoSrc, psoMask, pco, pxlo, pca, pptlHTOrg,
                                prclDest, prclSrc, pptlMask, iMode, pbo, rop4);

    if (Ret && FbIsScreen(psoDest))
        FbFlushRect((PPDEV)psoDest->dhpdev, prclDest, pco);

    return Ret;
}

BOOL APIENTRY
DrvAlphaBlend(
    IN SURFOBJ *psoDest,
    IN SURFOBJ *psoSrc,
    IN CLIPOBJ *pco,
    IN XLATEOBJ *pxlo,
    IN RECTL *prclDest,
    IN RECTL *prclSrc,
    IN BLENDOBJ *pBlendObj)
{
    BOOL Ret = EngAlphaBlend(psoDest, psoSrc, pco, pxlo, prclDest, prclSrc, pBlendObj);

    if (Ret && FbIsScreen(psoDest))
        FbFlushRect((PPDEV)psoDest->dhpdev, prclDest, pco);

    return Ret;
}

BOOL APIENTRY
DrvTransparentBlt(
    IN SURFOBJ *psoDst,
    IN SURFOBJ *psoSrc,
    IN CLIPOBJ *pco,
    IN XLATEOBJ *pxlo,
    IN RECTL *prclDst,
    IN RECTL *prclSrc,
    IN ULONG iTransColor,
    IN ULONG ulReserved)
{
    BOOL Ret = EngTransparentBlt(psoDst, psoSrc, pco, pxlo, prclDst, prclSrc,
                                 iTransColor, ulReserved);

    if (Ret && FbIsScreen(psoDst))
        FbFlushRect((PPDEV)psoDst->dhpdev, prclDst, pco);

    return Ret;
}

BOOL APIENTRY
DrvGradientFill(
    IN SURFOBJ *psoDest,
    IN CLIPOBJ *pco,
    IN XLATEOBJ *pxlo,
    IN TRIVERTEX *pVertex,
    IN ULONG nVertex,
    IN PVOID pMesh,
    IN ULONG nMesh,
    IN RECTL *prclExtents,
    IN POINTL *pptlDitherOrg,
    IN ULONG ulMode)
{
    BOOL Ret = EngGradientFill(psoDest, pco, pxlo, pVertex, nVertex, pMesh, nMesh,
                               prclExtents, pptlDitherOrg, ulMode);

    if (Ret && FbIsScreen(psoDest))
        FbFlushRect((PPDEV)psoDest->dhpdev, prclExtents, pco);

    return Ret;
}
