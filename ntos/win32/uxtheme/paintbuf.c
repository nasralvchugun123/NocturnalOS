/*
 * PROJECT:     NocturnalOS uxtheme.dll
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Buffered paint: flicker free drawing into a 32 bpp buffer
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "uxtheme_stub.h"

/*
 * Nothing here needs a theme, and comctl32 and the shell paint through it,
 * so this part stays real. The caller draws into a memory DC in the same
 * coordinates as the target; the end copies the rectangle across in one go.
 */

#define PAINTBUF_MAGIC      0x46425055  /* 'UPBF' */

#define BPPF_ERASE          0x0001

typedef struct _BP_PAINTPARAMS_ABI
{
    DWORD cbSize;
    DWORD dwFlags;
    const RECT *prcExclude;
    const BLENDFUNCTION *pBlend;
} BP_PAINTPARAMS_ABI;

typedef struct _PAINTBUF
{
    ULONG Magic;
    HDC hdcTarget;
    RECT rcTarget;
    HDC hdcMem;
    HBITMAP hbm;
    HGDIOBJ hbmOld;
    HGDIOBJ hfontOld;
    PULONG pulBits;             /* top down, cx pixels a row */
    LONG cx;
    LONG cy;
} PAINTBUF, *PPAINTBUF;

static
PPAINTBUF
PaintBufFromHandle(
    _In_ HPAINTBUFFER hBuffer)
{
    PPAINTBUF pb = (PPAINTBUF)hBuffer;

    return (pb && pb->Magic == PAINTBUF_MAGIC) ? pb : NULL;
}

/* The part of prc (target coordinates, NULL for all) inside the buffer, in
 * buffer pixels */
static
BOOL
PaintBufPixels(
    _In_ const PAINTBUF *pb,
    _In_opt_ const RECT *prc,
    _Out_ RECT *prcPix)
{
    RECT rc = prc ? *prc : pb->rcTarget;

    if (!IntersectRect(&rc, &rc, &pb->rcTarget))
        return FALSE;
    OffsetRect(&rc, -pb->rcTarget.left, -pb->rcTarget.top);
    *prcPix = rc;
    return TRUE;
}

HRESULT WINAPI BufferedPaintInit(VOID)
{
    return S_OK;
}

HRESULT WINAPI BufferedPaintUnInit(VOID)
{
    return S_OK;
}

HPAINTBUFFER WINAPI BeginBufferedPaint(HDC hdcTarget, const RECT *prc, INT eFormat,
                                       const BP_PAINTPARAMS_ABI *pParams, HDC *phdc)
{
    BITMAPINFO bmi;
    PPAINTBUF pb;
    PVOID pvBits = NULL;

    UNREFERENCED_PARAMETER(eFormat);

    if (phdc)
        *phdc = NULL;
    if (!hdcTarget || !prc || !phdc || IsRectEmpty(prc))
        return NULL;

    pb = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*pb));
    if (!pb)
        return NULL;

    pb->hdcTarget = hdcTarget;
    pb->rcTarget = *prc;
    pb->cx = prc->right - prc->left;
    pb->cy = prc->bottom - prc->top;

    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = pb->cx;
    bmi.bmiHeader.biHeight = -pb->cy;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    pb->hdcMem = CreateCompatibleDC(hdcTarget);
    if (pb->hdcMem)
        pb->hbm = CreateDIBSection(hdcTarget, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0);
    if (!pb->hbm || !pvBits)
    {
        if (pb->hdcMem)
            DeleteDC(pb->hdcMem);
        HeapFree(GetProcessHeap(), 0, pb);
        return NULL;
    }
    pb->pulBits = pvBits;
    pb->hbmOld = SelectObject(pb->hdcMem, pb->hbm);

    /* Draws like the target would: same origin, font and text colours */
    SetWindowOrgEx(pb->hdcMem, prc->left, prc->top, NULL);
    pb->hfontOld = SelectObject(pb->hdcMem, GetCurrentObject(hdcTarget, OBJ_FONT));
    SetTextColor(pb->hdcMem, GetTextColor(hdcTarget));
    SetBkColor(pb->hdcMem, GetBkColor(hdcTarget));
    SetBkMode(pb->hdcMem, GetBkMode(hdcTarget));
    SetTextAlign(pb->hdcMem, GetTextAlign(hdcTarget));

    /* A new DIB section is all zero, which is what BPPF_ERASE asks for.
     * Without it, start from what the target shows, so that a caller that
     * paints only part of the rectangle does not punch black holes */
    if (!pParams || pParams->cbSize < sizeof(DWORD) * 2 || !(pParams->dwFlags & BPPF_ERASE))
    {
        BitBlt(pb->hdcMem, prc->left, prc->top, pb->cx, pb->cy, hdcTarget, prc->left, prc->top, SRCCOPY);
    }

    pb->Magic = PAINTBUF_MAGIC;
    *phdc = pb->hdcMem;
    return (HPAINTBUFFER)pb;
}

HRESULT WINAPI EndBufferedPaint(HPAINTBUFFER hBuffer, BOOL bUpdateTarget)
{
    PPAINTBUF pb = PaintBufFromHandle(hBuffer);

    if (!pb)
        return E_INVALIDARG;

    if (bUpdateTarget)
    {
        BitBlt(pb->hdcTarget, pb->rcTarget.left, pb->rcTarget.top, pb->cx, pb->cy,
               pb->hdcMem, pb->rcTarget.left, pb->rcTarget.top, SRCCOPY);
    }

    SelectObject(pb->hdcMem, pb->hfontOld);
    SelectObject(pb->hdcMem, pb->hbmOld);
    DeleteObject(pb->hbm);
    DeleteDC(pb->hdcMem);
    pb->Magic = 0;
    HeapFree(GetProcessHeap(), 0, pb);
    return S_OK;
}

HRESULT WINAPI BufferedPaintClear(HPAINTBUFFER hBuffer, const RECT *prc)
{
    PPAINTBUF pb = PaintBufFromHandle(hBuffer);
    RECT rc;
    LONG y;

    if (!pb)
        return E_INVALIDARG;
    if (!PaintBufPixels(pb, prc, &rc))
        return S_OK;

    GdiFlush();
    for (y = rc.top; y < rc.bottom; y++)
        ZeroMemory(pb->pulBits + y * pb->cx + rc.left, (rc.right - rc.left) * sizeof(ULONG));
    return S_OK;
}

HRESULT WINAPI BufferedPaintSetAlpha(HPAINTBUFFER hBuffer, const RECT *prc, BYTE bAlpha)
{
    PPAINTBUF pb = PaintBufFromHandle(hBuffer);
    ULONG ulAlpha = (ULONG)bAlpha << 24;
    RECT rc;
    LONG x, y;

    if (!pb)
        return E_INVALIDARG;
    if (!PaintBufPixels(pb, prc, &rc))
        return S_OK;

    GdiFlush();
    for (y = rc.top; y < rc.bottom; y++)
    {
        PULONG pul = pb->pulBits + y * pb->cx;
        for (x = rc.left; x < rc.right; x++)
            pul[x] = (pul[x] & 0x00FFFFFF) | ulAlpha;
    }
    return S_OK;
}

HRESULT WINAPI GetBufferedPaintBits(HPAINTBUFFER hBuffer, RGBQUAD **ppBits, INT *pcxRow)
{
    PPAINTBUF pb = PaintBufFromHandle(hBuffer);

    if (!pb || !ppBits || !pcxRow)
        return E_INVALIDARG;

    GdiFlush();
    *ppBits = (RGBQUAD *)pb->pulBits;
    *pcxRow = pb->cx;
    return S_OK;
}

HDC WINAPI GetBufferedPaintDC(HPAINTBUFFER hBuffer)
{
    PPAINTBUF pb = PaintBufFromHandle(hBuffer);

    return pb ? pb->hdcMem : NULL;
}

HDC WINAPI GetBufferedPaintTargetDC(HPAINTBUFFER hBuffer)
{
    PPAINTBUF pb = PaintBufFromHandle(hBuffer);

    return pb ? pb->hdcTarget : NULL;
}

HRESULT WINAPI GetBufferedPaintTargetRect(HPAINTBUFFER hBuffer, RECT *prc)
{
    PPAINTBUF pb = PaintBufFromHandle(hBuffer);

    if (!pb || !prc)
        return E_INVALIDARG;
    *prc = pb->rcTarget;
    return S_OK;
}

/* Animations: callers fall back to painting the final state at once */

HANIMATIONBUFFER WINAPI BeginBufferedAnimation(HWND hWnd, HDC hdcTarget, const RECT *prc, DWORD dwFormat,
                                               PVOID pPaintParams, PVOID pAnimParams, HDC *phdcFrom, HDC *phdcTo)
{
    UNREFERENCED_PARAMETER(hWnd);
    UNREFERENCED_PARAMETER(hdcTarget);
    UNREFERENCED_PARAMETER(prc);
    UNREFERENCED_PARAMETER(dwFormat);
    UNREFERENCED_PARAMETER(pPaintParams);
    UNREFERENCED_PARAMETER(pAnimParams);
    if (phdcFrom)
        *phdcFrom = NULL;
    if (phdcTo)
        *phdcTo = NULL;
    return NULL;
}

BOOL WINAPI BufferedPaintRenderAnimation(HWND hWnd, HDC hdcTarget)
{
    UNREFERENCED_PARAMETER(hWnd);
    UNREFERENCED_PARAMETER(hdcTarget);
    return FALSE;
}

HRESULT WINAPI BufferedPaintStopAllAnimations(HWND hWnd)
{
    UNREFERENCED_PARAMETER(hWnd);
    return S_OK;
}

HRESULT WINAPI EndBufferedAnimation(HANIMATIONBUFFER hAnimation, BOOL bUpdateTarget)
{
    UNREFERENCED_PARAMETER(hAnimation);
    UNREFERENCED_PARAMETER(bUpdateTarget);
    return E_INVALIDARG;
}
