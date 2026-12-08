/*
 * PROJECT:     NocturnalOS Explorer
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NocturnalOS aero interface component- glass taskbar look, light and dark
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "precomp.h"

//# Must match win32ss/gdi/eng/dwm.h
#define DWM_GLASS_PROP      0x4E47
#define AERO_BLUR_RADIUS    28      /* flyout material: blur 28 */
#define DWM_CORNER_PROP     0x4E48
#define DWM_OUTLINE_PROP    0x4E49
#define DWM_OUTLINE_ENABLE  0x01000000

#define AERO_KEY            L"Software\\NocturnalOS\\Aero"

static BOOL g_bAeroOn = TRUE;
static volatile BOOL g_bAeroDark = TRUE;   /* read by the wallpaper thread */
static HICON g_hLogo;
static HFONT g_hFont, g_hFontBold;

//# Keys are odd values nothing else paints; alphas follow the mockup
static const COLORREF g_crKeyDark = RGB(0x0e, 0x19, 0x1f);  /* the window token, one step off so nothing else paints it */
static const BYTE g_bAlphaDark = 219;                       /* 86 % */
static const COLORREF g_crKeyLight = RGB(41, 71, 111);
static const BYTE g_bAlphaLight = 108;

static DWORD AeroReadDword(LPCWSTR pszName, DWORD dwDefault)
{
    DWORD dwValue = dwDefault, cb = sizeof(dwValue);

    if (SHGetValueW(HKEY_CURRENT_USER, AERO_KEY, pszName, NULL, &dwValue, &cb) != ERROR_SUCCESS)
        return dwDefault;
    return dwValue;
}

VOID AeroInit(VOID)
{
    g_bAeroOn = AeroReadDword(L"Enabled", 1) != 0;
    g_bAeroDark = AeroReadDword(L"Dark", 1) != 0;
}

BOOL AeroIsOn(VOID)
{
    return g_bAeroOn;
}

BOOL AeroIsDark(VOID)
{
    return g_bAeroDark;
}

//# Our own wallpaper follows the theme; one the user picked stays. An empty
//# one counts as ours: a set that went wrong must not stop it for good
static VOID AeroApplyWallpaper(BOOL bDark)
{
    WCHAR szCur[MAX_PATH] = L"", szNew[MAX_PATH];

    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, _countof(szCur), szCur, 0))
        szCur[0] = UNICODE_NULL;

    if (szCur[0] && !StrStrIW(szCur, L"\\Web\\Wallpaper\\nocturnal_"))
        return;

    ExpandEnvironmentStringsW(bDark ? L"%SystemRoot%\\Web\\Wallpaper\\nocturnal_dark.bmp"
                                    : L"%SystemRoot%\\Web\\Wallpaper\\nocturnal_light.bmp",
                              szNew, _countof(szNew));
    if (lstrcmpiW(szCur, szNew) == 0)
        return;

    SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, szNew, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
}

//# Loading a full screen bitmap and telling every window takes a while, and
//# while SPIF_SENDCHANGE waits the start menu thread handles messages: quick
//# clicks came back in here halfway and left half the UI in each theme. The
//# wallpaper is set off that thread now, always to the latest choice
static volatile LONG g_lWallpaperBusy = 0;

static DWORD WINAPI AeroWallpaperThread(LPVOID lpParam)
{
    UNREFERENCED_PARAMETER(lpParam);

    for (;;)
    {
        BOOL bDark = g_bAeroDark;

        AeroApplyWallpaper(bDark);

        InterlockedExchange(&g_lWallpaperBusy, 0);

        //# A click while we were busy: pick it up, unless another thread did
        if (bDark == g_bAeroDark ||
            InterlockedCompareExchange(&g_lWallpaperBusy, 1, 0) != 0)
        {
            break;
        }
    }

    return 0;
}

VOID AeroSetDark(BOOL bDark)
{
    DWORD dwValue = !!bDark;
    HANDLE hThread;

    g_bAeroDark = !!bDark;
    SHSetValueW(HKEY_CURRENT_USER, AERO_KEY, L"Dark", REG_DWORD, &dwValue, sizeof(dwValue));

    if (InterlockedCompareExchange(&g_lWallpaperBusy, 1, 0) != 0)
        return;     /* the running thread will see the new choice */

    hThread = CreateThread(NULL, 0, AeroWallpaperThread, NULL, 0, NULL);
    if (hThread)
    {
        CloseHandle(hThread);
    }
    else
    {
        AeroApplyWallpaper(g_bAeroDark);
        InterlockedExchange(&g_lWallpaperBusy, 0);
    }
}

COLORREF AeroGlassKey(VOID)
{
    return g_bAeroDark ? g_crKeyDark : g_crKeyLight;
}

COLORREF AeroText(VOID)
{
    return g_bAeroDark ? NT_TEXT : RGB(255, 255, 255);
}

COLORREF AeroTextDim(VOID)
{
    return g_bAeroDark ? NT_MUTED : RGB(205, 220, 240);
}

COLORREF AeroOutline(VOID)
{
    return g_bAeroDark ? NT_LINE_STRONG : RGB(190, 200, 208);
}

COLORREF AeroPanel(VOID)
{
    return g_bAeroDark ? NT_WINDOW : RGB(255, 255, 255);
}

COLORREF AeroPanelText(VOID)
{
    return g_bAeroDark ? NT_TEXT : RGB(26, 26, 26);
}

COLORREF AeroPanelTextDim(VOID)
{
    return g_bAeroDark ? NT_MUTED : RGB(102, 102, 102);
}

//# Hover is the text colour at 4.5 %; the lime nav selection (10 %) is AeroAccent mixed in
COLORREF AeroPanelHot(VOID)
{
    return g_bAeroDark ? RGB(0x0e + (0xe6 - 0x0e) * 45 / 1000, 0x19 + (0xec - 0x19) * 45 / 1000, 0x1e + (0xe8 - 0x1e) * 45 / 1000)
                       : RGB(229, 240, 251);
}

//# Lime marks where you are: navigation, the focused app, the chosen option
COLORREF AeroAccent(VOID)
{
    return g_bAeroDark ? NT_LIME : RGB(94, 130, 20);
}

static VOID AeroApplyOutline(HWND hwnd)
{
    SetPropW(hwnd, MAKEINTATOM(DWM_OUTLINE_PROP),
             (HANDLE)(ULONG_PTR)((AeroOutline() & 0x00FFFFFF) | DWM_OUTLINE_ENABLE));
}

VOID AeroApplyGlass(HWND hwnd)
{
    ULONG_PTR ulValue = (ULONG_PTR)AeroGlassKey() |
                        ((ULONG_PTR)(g_bAeroDark ? g_bAlphaDark : g_bAlphaLight) << 24);
#ifdef _WIN64
    ulValue |= (ULONG_PTR)AERO_BLUR_RADIUS << 32;
#endif

    SetPropW(hwnd, MAKEINTATOM(DWM_GLASS_PROP), (HANDLE)ulValue);

    //# A theme change comes through here: the line on the corners follows it
    if (GetPropW(hwnd, MAKEINTATOM(DWM_CORNER_PROP)))
        AeroApplyOutline(hwnd);
}

//# Smooth round corners, drawn by the compositor (DWM_CORNER_PROP)
VOID AeroSetCorners(HWND hwnd, INT iRadius, UINT fCorners)
{
    SetPropW(hwnd, MAKEINTATOM(DWM_CORNER_PROP), (HANDLE)(ULONG_PTR)((iRadius & 0xFF) | ((fCorners & 0xF) << 8)));

    //# The window draws its border as a rectangle, which the rounded corners
    //# cut off: the compositor carries the line round the arc
    AeroApplyOutline(hwnd);
}

VOID AeroRemoveGlass(HWND hwnd)
{
    RemovePropW(hwnd, MAKEINTATOM(DWM_GLASS_PROP));
}

static COLORREF AeroMix(COLORREF cr1, COLORREF cr2, INT iWeight2)
{
    INT iWeight1 = 255 - iWeight2;

    return RGB((GetRValue(cr1) * iWeight1 + GetRValue(cr2) * iWeight2) / 255,
               (GetGValue(cr1) * iWeight1 + GetGValue(cr2) * iWeight2) / 255,
               (GetBValue(cr1) * iWeight1 + GetBValue(cr2) * iWeight2) / 255);
}

VOID AeroFillGlass(HDC hdc, const RECT *prc)
{
    COLORREF crOld = SetBkColor(hdc, AeroGlassKey());

    ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, prc, NULL, 0, NULL);
    SetBkColor(hdc, crOld);
}

//# A 1 px light line on the top edge, like the edge of a pane of glass
VOID AeroDrawEdgeTop(HDC hdc, const RECT *prc)
{
    RECT rc = { prc->left, prc->top, prc->right, prc->top + 1 };
    COLORREF crOld = SetBkColor(hdc, AeroMix(AeroGlassKey(), RGB(255, 255, 255), g_bAeroDark ? 60 : 110));

    ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, &rc, NULL, 0, NULL);
    SetBkColor(hdc, crOld);
}

//# Coverage 0..255 of pixel (x, y) in a w x h rounded rectangle of radius r,
//# 4x4 samples per pixel, the same rule the compositor uses for corners
static UINT AeroCoverage(INT x, INT y, INT w, INT h, INT r)
{
    INT cx, cy, i, j, cIn = 0;

    if (x < 0 || y < 0 || x >= w || y >= h)
        return 0;
    if (r <= 0)
        return 255;

    //# Fold into the top left corner
    cx = (x < r) ? x : (x >= w - r ? w - 1 - x : r);
    cy = (y < r) ? y : (y >= h - r ? h - 1 - y : r);
    if (cx >= r || cy >= r)
        return 255;

    for (j = 0; j < 4; j++)
    {
        for (i = 0; i < 4; i++)
        {
            INT dx = r * 8 - (cx * 8 + 1 + 2 * i);
            INT dy = r * 8 - (cy * 8 + 1 + 2 * j);
            if (dx <= 0 || dy <= 0 || dx * dx + dy * dy <= r * r * 64)
                cIn++;
        }
    }
    return cIn * 255 / 16;
}

//# An antialiased rounded rectangle with a 1 px border, blended onto hdc
VOID AeroFillRound(HDC hdc, const RECT *prc, INT iRadius, COLORREF crFill, COLORREF crBorder)
{
    INT w = prc->right - prc->left, h = prc->bottom - prc->top;
    BITMAPINFO bmi = { { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB } };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    PULONG pulBits;
    HBITMAP hbm;
    HDC hdcMem;
    INT x, y;

    if (w <= 0 || h <= 0)
        return;

    iRadius = min(iRadius, min(w, h) / 2);

    hdcMem = CreateCompatibleDC(hdc);
    hbm = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, (PVOID *)&pulBits, NULL, 0);
    if (!hdcMem || !hbm)
    {
        if (hbm)
            DeleteObject(hbm);
        if (hdcMem)
            DeleteDC(hdcMem);
        return;
    }

    for (y = 0; y < h; y++)
    {
        for (x = 0; x < w; x++)
        {
            UINT uOuter = AeroCoverage(x, y, w, h, iRadius);
            UINT uInner = AeroCoverage(x - 1, y - 1, w - 2, h - 2, max(iRadius - 1, 0));
            COLORREF cr = AeroMix(crBorder, crFill, uInner);

            //# premultiplied BGRA
            pulBits[y * w + x] = (uOuter << 24) |
                                 ((GetRValue(cr) * uOuter / 255) << 16) |
                                 ((GetGValue(cr) * uOuter / 255) << 8) |
                                 (GetBValue(cr) * uOuter / 255);
        }
    }

    HGDIOBJ hbmOld = SelectObject(hdcMem, hbm);
    GdiAlphaBlend(hdc, prc->left, prc->top, w, h, hdcMem, 0, 0, w, h, bf);
    SelectObject(hdcMem, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdcMem);
}

//# Buttons on glass, states of the spec sheet: rest is quiet, hover is the
//# text colour at 4.5 %, pressed 7.5 %, on (start open, chosen) lime at 10 %
VOID AeroDrawPill(HDC hdc, const RECT *prc, INT iRadius, AERO_STATE State)
{
    COLORREF crKey = AeroGlassKey();
    COLORREF crText = AeroText(), crLime = AeroAccent();
    COLORREF crFill, crBorder;

    switch (State)
    {
        case AS_HOT:
            crFill = AeroMix(crKey, crText, 12);
            crBorder = AeroMix(crKey, crText, 40);
            break;
        case AS_PRESSED:
            crFill = AeroMix(crKey, crText, 19);
            crBorder = AeroMix(crKey, crText, 50);
            break;
        case AS_CHECKED:
            crFill = AeroMix(crKey, crLime, 26);
            crBorder = AeroMix(crKey, crLime, 70);
            break;
        default:
            crFill = AeroMix(crKey, crText, 6);
            crBorder = AeroMix(crKey, crText, 28);
            break;
    }

    AeroFillRound(hdc, prc, iRadius, crFill, crBorder);
}

//# Running apps: no fill at rest (the running dot and the lime bar are drawn
//# by the task list), 4.5 % on hover, 7.5 % pressed, the focused one lime 10 %
VOID AeroDrawTaskPill(HDC hdc, const RECT *prc, INT iRadius, AERO_STATE State)
{
    COLORREF crKey = AeroGlassKey();
    COLORREF crText = AeroText(), crLime = AeroAccent();
    COLORREF crFill, crBorder;

    switch (State)
    {
        case AS_HOT:     crFill = AeroMix(crKey, crText, 12); crBorder = AeroMix(crKey, crText, 12); break;
        case AS_PRESSED: crFill = AeroMix(crKey, crText, 19); crBorder = AeroMix(crKey, crText, 19); break;
        case AS_CHECKED: crFill = AeroMix(crKey, crLime, 26); crBorder = AeroMix(crKey, crLime, 26); break;
        default:         return;
    }

    AeroFillRound(hdc, prc, iRadius, crFill, crBorder);
}

//# An outline glyph (white with alpha) drawn in any colour
VOID AeroDrawGlyph(HDC hdc, INT iId, INT x, INT y, INT iSize, COLORREF cr)
{
    BITMAPINFO bmi = { { sizeof(BITMAPINFOHEADER), iSize, -iSize, 1, 32, BI_RGB } };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    HICON hIcon = (HICON)LoadImageW(hExplorerInstance, MAKEINTRESOURCEW(iId), IMAGE_ICON, iSize, iSize, LR_SHARED);
    ICONINFO ii;
    PULONG pulBits;
    HBITMAP hbm;
    HDC hdcMem;

    if (!hIcon || !GetIconInfo(hIcon, &ii))
        return;

    hdcMem = CreateCompatibleDC(hdc);
    hbm = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, (PVOID *)&pulBits, NULL, 0);
    if (hbm && ii.hbmColor && GetDIBits(hdcMem, ii.hbmColor, 0, iSize, pulBits, &bmi, DIB_RGB_COLORS))
    {
        for (INT i = 0; i < iSize * iSize; i++)
        {
            UINT a = pulBits[i] >> 24;
            pulBits[i] = (a << 24) | ((GetRValue(cr) * a / 255) << 16) |
                         ((GetGValue(cr) * a / 255) << 8) | (GetBValue(cr) * a / 255);
        }
        HGDIOBJ hbmOld = SelectObject(hdcMem, hbm);
        GdiAlphaBlend(hdc, x, y, iSize, iSize, hdcMem, 0, 0, iSize, iSize, bf);
        SelectObject(hdcMem, hbmOld);
    }

    if (hbm)
        DeleteObject(hbm);
    DeleteDC(hdcMem);
    if (ii.hbmColor)
        DeleteObject(ii.hbmColor);
    if (ii.hbmMask)
        DeleteObject(ii.hbmMask);
}

VOID AeroDrawLogo(HDC hdc, const RECT *prc)
{
    INT cx = prc->right - prc->left, cy = prc->bottom - prc->top;
    INT iSize = (min(cx, cy) >= 30) ? 24 : 18;

    if (!g_hLogo)
        g_hLogo = (HICON)LoadImageW(hExplorerInstance, MAKEINTRESOURCEW(IDI_NOCTLOGO), IMAGE_ICON, iSize, iSize, 0);
    if (!g_hLogo)
        return;

    DrawIconEx(hdc, prc->left + (cx - iSize) / 2, prc->top + (cy - iSize) / 2,
               g_hLogo, iSize, iSize, 0, NULL, DI_NORMAL);
}

HFONT AeroGetFont(BOOL bBold)
{
    HFONT *phFont = bBold ? &g_hFontBold : &g_hFont;

    if (!*phFont)
    {
        NONCLIENTMETRICSW ncm = { sizeof(ncm) };

        if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
            return (HFONT)GetStockObject(DEFAULT_GUI_FONT);

        ncm.lfMessageFont.lfWeight = bBold ? FW_SEMIBOLD : FW_NORMAL;
        *phFont = CreateFontIndirectW(&ncm.lfMessageFont);
    }
    return *phFont;
}
