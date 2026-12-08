/*
 * PROJECT:     NocturnalOS Explorer
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NocturnalOS aero interface component- glass taskbar look, light and dark
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

//# Settings live in HKCU\Software\NocturnalOS\Aero: Enabled, Dark (DWORD)

#define TWM_AEROCHANGED     (WM_USER + 340)

//# The floating bar: 54 px tall, its buttons 38 px with 8 px around them,
//# lifted 12 px off the screen edge, 16 px radius. Spec: tile 10, flyout/bar 16
#define AERO_TASKBAR_HEIGHT 54
#define AERO_BTN_HEIGHT     38
#define AERO_BTN_INSET      ((AERO_TASKBAR_HEIGHT - AERO_BTN_HEIGHT) / 2)
#define AERO_FLOAT_MARGIN   12
#define AERO_FLOAT_MIN_W    760

enum AERO_STATE
{
    AS_NORMAL,
    AS_HOT,
    AS_PRESSED,
    AS_CHECKED
};

VOID AeroInit(VOID);
BOOL AeroIsOn(VOID);
BOOL AeroIsDark(VOID);
VOID AeroSetDark(BOOL bDark);

//# The glass key: painted where glass shows, never used for anything else
COLORREF AeroGlassKey(VOID);
COLORREF AeroText(VOID);
COLORREF AeroTextDim(VOID);

//# Light content panel (start menu list) and its text
COLORREF AeroPanel(VOID);
COLORREF AeroPanelText(VOID);
COLORREF AeroPanelTextDim(VOID);
COLORREF AeroPanelHot(VOID);
COLORREF AeroAccent(VOID);

//# The colour tokens of the shell (see the spec sheet "Shell effects & states")
#define NT_BASE         RGB(0x0a, 0x12, 0x16)
#define NT_WINDOW       RGB(0x0e, 0x19, 0x1e)
#define NT_CHROME       RGB(0x17, 0x27, 0x2d)
#define NT_RAISED       RGB(0x14, 0x23, 0x2a)
#define NT_FIELD        RGB(0x1a, 0x2a, 0x30)
#define NT_LINE         RGB(0x21, 0x33, 0x3a)
#define NT_LINE_STRONG  RGB(0x2d, 0x43, 0x4a)
#define NT_TEXT         RGB(0xe6, 0xec, 0xe8)
#define NT_TEXT2        RGB(0xb9, 0xc6, 0xc3)
#define NT_MUTED        RGB(0x8f, 0x9c, 0x9b)
#define NT_LIME         RGB(0xc5, 0xe7, 0x7d)
#define NT_MINT         RGB(0x74, 0xc8, 0xb8)
#define NT_BLUE         RGB(0x8a, 0xa4, 0xf0)
#define NT_WARNING      RGB(0xe3, 0xa0, 0x6f)
#define NT_ERROR        RGB(0xe5, 0x8a, 0x80)

//# Radii: 6 kbd/tag, 8 button/row, 10 tile/pill, 12 window/card, 16 flyout/bar
#define NT_R_TAG        6
#define NT_R_BUTTON     8
#define NT_R_TILE       10
#define NT_R_WINDOW     12
#define NT_R_FLYOUT     16

//# The 1 px line on the round corners, drawn by the compositor along the arc
COLORREF AeroOutline(VOID);

VOID AeroApplyGlass(HWND hwnd);
VOID AeroRemoveGlass(HWND hwnd);

#define AC_TOPLEFT      1
#define AC_TOPRIGHT     2
#define AC_BOTTOMLEFT   4
#define AC_BOTTOMRIGHT  8
#define AC_ALL          15
VOID AeroSetCorners(HWND hwnd, INT iRadius, UINT fCorners);

VOID AeroFillGlass(HDC hdc, const RECT *prc);
VOID AeroDrawEdgeTop(HDC hdc, const RECT *prc);
VOID AeroDrawPill(HDC hdc, const RECT *prc, INT iRadius, AERO_STATE State);
VOID AeroDrawTaskPill(HDC hdc, const RECT *prc, INT iRadius, AERO_STATE State);
VOID AeroFillRound(HDC hdc, const RECT *prc, INT iRadius, COLORREF crFill, COLORREF crBorder);
VOID AeroDrawLogo(HDC hdc, const RECT *prc);
VOID AeroDrawGlyph(HDC hdc, INT iId, INT x, INT y, INT iSize, COLORREF cr);

HFONT AeroGetFont(BOOL bBold);

//# aerostart.cpp: start menu, user tile and user menu
BOOL AeroStartCreate(HWND hwndTray, HWND hwndStartButton);
BOOL AeroStartIsOpen(VOID);
VOID AeroStartFocus(VOID);
VOID AeroStartToggle(VOID);
VOID AeroStartShow(VOID);
VOID AeroStartHide(VOID);
VOID AeroStartRefresh(VOID);
