/*
 * PROJECT:     NocturnalOS shell32
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NocturnalOS Aero component. colours for the shell menus
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

//# Same settings and colours as explorer's aero.cpp (HKCU\Software\NocturnalOS\Aero)

#define AEROMENU_CORNER_PROP    0x4E48
#define AEROMENU_RADIUS         6

struct AEROMENU_COLORS
{
    BOOL bOn;
    BOOL bDark;
    COLORREF crBack;
    COLORREF crText;
    COLORREF crTextDim;
    COLORREF crHot;
    COLORREF crBorder;
};

static inline const AEROMENU_COLORS *AeroMenuColors(VOID)
{
    static AEROMENU_COLORS s_Colors;
    static DWORD s_dwRead;
    DWORD dwNow = GetTickCount();

    //# Read again at most once a second, menus paint item by item
    if (!s_dwRead || dwNow - s_dwRead > 1000)
    {
        DWORD dwOn = 1, dwDark = 1, cb = sizeof(DWORD);

        SHGetValueW(HKEY_CURRENT_USER, L"Software\\NocturnalOS\\Aero", L"Enabled", NULL, &dwOn, &cb);
        cb = sizeof(DWORD);
        SHGetValueW(HKEY_CURRENT_USER, L"Software\\NocturnalOS\\Aero", L"Dark", NULL, &dwDark, &cb);

        s_Colors.bOn = dwOn != 0;
        s_Colors.bDark = dwDark != 0;
        s_Colors.crBack = s_Colors.bDark ? RGB(22, 23, 27) : RGB(255, 255, 255);
        s_Colors.crText = s_Colors.bDark ? RGB(232, 232, 236) : RGB(26, 26, 26);
        s_Colors.crTextDim = s_Colors.bDark ? RGB(110, 112, 120) : RGB(150, 150, 150);
        s_Colors.crHot = s_Colors.bDark ? RGB(34, 50, 74) : RGB(229, 240, 251);
        s_Colors.crBorder = s_Colors.bDark ? RGB(48, 50, 58) : RGB(190, 200, 215);
        s_dwRead = dwNow ? dwNow : 1;
    }
    return &s_Colors;
}

static inline VOID AeroMenuFill(HDC hdc, const RECT *prc, COLORREF cr)
{
    COLORREF crOld = SetBkColor(hdc, cr);
    ExtTextOutW(hdc, 0, 0, ETO_OPAQUE, prc, NULL, 0, NULL);
    SetBkColor(hdc, crOld);
}

static inline VOID AeroMenuRound(HDC hdc, const RECT *prc, INT iRadius, COLORREF cr)
{
    HBRUSH hbr = CreateSolidBrush(cr);
    HPEN hpen = CreatePen(PS_SOLID, 1, cr);
    HGDIOBJ hbrOld = SelectObject(hdc, hbr), hpenOld = SelectObject(hdc, hpen);

    RoundRect(hdc, prc->left, prc->top, prc->right, prc->bottom, 2 * iRadius, 2 * iRadius);
    SelectObject(hdc, hbrOld);
    SelectObject(hdc, hpenOld);
    DeleteObject(hbr);
    DeleteObject(hpen);
}
