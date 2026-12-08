/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     uxengine.exe: choose the theme the engine draws the shell with
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <strsafe.h>

#include <uxengine.h>

#define APP_CLASS       L"NocturnalOS.UXEngine.App"
#define APP_TITLE       L"UXEngine"

#define MAX_THEMES      128

#define WIN_W           600
#define WIN_H           520
#define MIN_W           460
#define MIN_H           380

#define PAD             24
#define HEADER_H        100
#define FOOTER_H        72
#define ROW_H           60
#define ROW_GAP         8
#define ROW_RADIUS      12
#define BUTTON_H        34
#define BUTTON_RADIUS   10
#define APPLY_W         96
#define RESTORE_W       128
#define PILL_H          20

/* The shell palette */
#define C_BASE          RGB(13, 22, 26)
#define C_SURFACE       RGB(23, 36, 41)
#define C_RAISED        RGB(30, 45, 51)
#define C_LINE          RGB(46, 61, 66)
#define C_TEXT          RGB(230, 236, 232)
#define C_MUTED         RGB(154, 168, 164)
#define C_LIME          RGB(200, 232, 122)
#define C_LIME_DARK     RGB(44, 58, 34)
#define C_MINT          RGB(110, 196, 180)
#define C_BLUE          RGB(138, 164, 240)
#define C_WARN          RGB(224, 150, 110)
#define C_ON_LIME       RGB(18, 28, 20)

enum { HIT_NONE = -1, HIT_APPLY = -2, HIT_RESTORE = -3 };

static HINSTANCE ghInst;
static HWND ghWnd;
static HFONT ghfCaps, ghfTitle, ghfBody, ghfBold, ghfSmall;
static UINT guChangeMsg;

static UXE_THEME_INFO gaThemes[MAX_THEMES];
static ULONG gcThemes;
static int giSel = -1;
static int giHot = HIT_NONE;
static int giScroll;
static BOOL gbTracking;
static HRESULT ghrEngine = S_OK;
static WCHAR gszStatus[160];
static COLORREF gcrStatus = C_MUTED;

/* Layout */

static VOID ListRect(_Out_ RECT *prc)
{
    GetClientRect(ghWnd, prc);
    prc->left += PAD;
    prc->right -= PAD;
    prc->top += HEADER_H;
    prc->bottom -= FOOTER_H;
    if (prc->bottom < prc->top)
        prc->bottom = prc->top;
}

static int ContentHeight(VOID)
{
    return gcThemes ? (int)gcThemes * (ROW_H + ROW_GAP) - ROW_GAP : 0;
}

static VOID ClampScroll(VOID)
{
    RECT rc;
    int iMax;

    ListRect(&rc);
    iMax = ContentHeight() - (rc.bottom - rc.top);
    if (giScroll > iMax)
        giScroll = iMax;
    if (giScroll < 0)
        giScroll = 0;
}

static BOOL RowRect(_In_ int i, _Out_ RECT *prc)
{
    RECT rcList;

    ListRect(&rcList);
    prc->left = rcList.left;
    prc->right = rcList.right;
    prc->top = rcList.top + i * (ROW_H + ROW_GAP) - giScroll;
    prc->bottom = prc->top + ROW_H;
    return prc->bottom > rcList.top && prc->top < rcList.bottom;
}

static VOID ButtonRect(_In_ int iHit, _Out_ RECT *prc)
{
    RECT rc;

    GetClientRect(ghWnd, &rc);
    prc->bottom = rc.bottom - (FOOTER_H - BUTTON_H) / 2;
    prc->top = prc->bottom - BUTTON_H;
    prc->right = rc.right - PAD;
    prc->left = prc->right - APPLY_W;
    if (iHit == HIT_RESTORE)
    {
        prc->right = prc->left - 10;
        prc->left = prc->right - RESTORE_W;
    }
}

static BOOL CanApply(VOID)
{
    if (giSel < 0 || giSel >= (int)gcThemes)
        return FALSE;
    return (gaThemes[giSel].Flags & UXE_TF_AVAILABLE) && !(gaThemes[giSel].Flags & UXE_TF_ACTIVE);
}

static int HitTest(_In_ int x, _In_ int y)
{
    POINT pt = { x, y };
    RECT rc, rcList;
    int i;

    ButtonRect(HIT_APPLY, &rc);
    if (PtInRect(&rc, pt))
        return HIT_APPLY;
    ButtonRect(HIT_RESTORE, &rc);
    if (PtInRect(&rc, pt))
        return HIT_RESTORE;

    ListRect(&rcList);
    if (!PtInRect(&rcList, pt))
        return HIT_NONE;
    for (i = 0; i < (int)gcThemes; i++)
    {
        if (RowRect(i, &rc) && PtInRect(&rc, pt))
            return i;
    }
    return HIT_NONE;
}

/* Engine */

static VOID SetStatus(_In_ COLORREF cr, _In_ PCWSTR pszFormat, ...)
{
    va_list args;

    va_start(args, pszFormat);
    StringCchVPrintfW(gszStatus, ARRAYSIZE(gszStatus), pszFormat, args);
    va_end(args);
    gcrStatus = cr;
}

static VOID Reload(VOID)
{
    WCHAR szSel[UXE_MAX_ID] = L"";
    ULONG i, c = 0;

    if (giSel >= 0 && giSel < (int)gcThemes)
        StringCchCopyW(szSel, ARRAYSIZE(szSel), gaThemes[giSel].szId);

    ghrEngine = UxeEnumThemes(gaThemes, MAX_THEMES, &c);
    gcThemes = SUCCEEDED(ghrEngine) ? min(c, MAX_THEMES) : 0;

    /* Keep the selection on the same theme, else on the active one */
    giSel = -1;
    for (i = 0; i < gcThemes && szSel[0]; i++)
    {
        if (lstrcmpiW(gaThemes[i].szId, szSel) == 0)
            giSel = (int)i;
    }
    for (i = 0; i < gcThemes && giSel < 0; i++)
    {
        if (gaThemes[i].Flags & UXE_TF_ACTIVE)
            giSel = (int)i;
    }
    if (giSel < 0 && gcThemes)
        giSel = 0;

    if (FAILED(ghrEngine))
        SetStatus(C_WARN, L"The engine is not running (0x%08lX)", ghrEngine);
    else if (!gszStatus[0])
        SetStatus(C_MUTED, L"%lu themes", gcThemes);

    ClampScroll();
    InvalidateRect(ghWnd, NULL, FALSE);
}

static VOID ApplySelected(VOID)
{
    UXE_THEME_INFO Info;
    HRESULT hr;

    if (giSel < 0 || giSel >= (int)gcThemes)
        return;
    Info = gaThemes[giSel];

    if (Info.Flags & UXE_TF_ACTIVE)
        return;
    if (!(Info.Flags & UXE_TF_AVAILABLE))
    {
        SetStatus(C_WARN, L"%s cannot be applied on this system", Info.szName);
        InvalidateRect(ghWnd, NULL, FALSE);
        return;
    }

    SetStatus(C_MUTED, L"Applying %s...", Info.szName);
    InvalidateRect(ghWnd, NULL, FALSE);
    UpdateWindow(ghWnd);

    hr = UxeApplyTheme(Info.szId);
    if (SUCCEEDED(hr))
        SetStatus(C_LIME, L"%s applied", Info.szName);
    else
        SetStatus(C_WARN, L"Could not apply %s (0x%08lX)", Info.szName, hr);
    Reload();
}

static VOID RestoreStock(VOID)
{
    HRESULT hr = UxeRestoreStock();

    if (SUCCEEDED(hr))
        SetStatus(C_LIME, L"Stock look restored");
    else
        SetStatus(C_WARN, L"Could not restore the stock look (0x%08lX)", hr);
    Reload();
}

static VOID Select(_In_ int i)
{
    RECT rc, rcList;

    if (!gcThemes)
        return;
    giSel = max(0, min(i, (int)gcThemes - 1));

    /* Into view */
    ListRect(&rcList);
    RowRect(giSel, &rc);
    if (rc.top < rcList.top)
        giScroll -= rcList.top - rc.top;
    else if (rc.bottom > rcList.bottom)
        giScroll += rc.bottom - rcList.bottom;
    ClampScroll();
    InvalidateRect(ghWnd, NULL, FALSE);
}

/* Painting */

static VOID FillRound(
    _In_ HDC hdc,
    _In_ const RECT *prc,
    _In_ int iRadius,
    _In_ COLORREF crFill,
    _In_ COLORREF crLine)
{
    HBRUSH hbr = CreateSolidBrush(crFill);
    HPEN hpen = CreatePen(PS_SOLID, 1, crLine);
    HGDIOBJ hbrOld = SelectObject(hdc, hbr);
    HGDIOBJ hpenOld = SelectObject(hdc, hpen);

    RoundRect(hdc, prc->left, prc->top, prc->right, prc->bottom, iRadius, iRadius);

    SelectObject(hdc, hbrOld);
    SelectObject(hdc, hpenOld);
    DeleteObject(hbr);
    DeleteObject(hpen);
}

static VOID Text(
    _In_ HDC hdc,
    _In_ HFONT hf,
    _In_ COLORREF cr,
    _In_ PCWSTR psz,
    _In_ RECT *prc,
    _In_ UINT uFormat)
{
    SelectObject(hdc, hf);
    SetTextColor(hdc, cr);
    DrawTextW(hdc, psz, -1, prc, uFormat | DT_NOPREFIX);
}

static int TextWidth(_In_ HDC hdc, _In_ HFONT hf, _In_ PCWSTR psz)
{
    SIZE size = { 0, 0 };

    SelectObject(hdc, hf);
    GetTextExtentPoint32W(hdc, psz, lstrlenW(psz), &size);
    return size.cx;
}

/* A pill at the right of prc->right; returns its left edge */
static int Pill(
    _In_ HDC hdc,
    _In_ int xRight,
    _In_ int yMid,
    _In_ PCWSTR psz,
    _In_ COLORREF cr,
    _In_ COLORREF crFill)
{
    RECT rc;
    int cx = TextWidth(hdc, ghfSmall, psz) + 20;

    rc.right = xRight;
    rc.left = xRight - cx;
    rc.top = yMid - PILL_H / 2;
    rc.bottom = rc.top + PILL_H;
    FillRound(hdc, &rc, PILL_H, crFill, cr);
    Text(hdc, ghfSmall, cr, psz, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    return rc.left;
}

static VOID PaintRow(_In_ HDC hdc, _In_ int i)
{
    const UXE_THEME_INFO *pInfo = &gaThemes[i];
    BOOL bSel = (i == giSel), bHot = (i == giHot);
    BOOL bActive = (pInfo->Flags & UXE_TF_ACTIVE) != 0;
    BOOL bAvail = (pInfo->Flags & UXE_TF_AVAILABLE) != 0;
    PCWSTR pszKind;
    COLORREF crKind;
    RECT rc, rcText;
    int x, yMid;

    if (!RowRect(i, &rc))
        return;

    FillRound(hdc, &rc, ROW_RADIUS,
              bSel ? C_RAISED : (bHot ? RGB(27, 41, 46) : C_SURFACE),
              bSel ? C_LIME : C_LINE);
    yMid = (rc.top + rc.bottom) / 2;

    /* The dot of the active theme */
    if (bActive)
    {
        RECT rcDot = { rc.left + 16, yMid - 4, rc.left + 24, yMid + 4 };
        FillRound(hdc, &rcDot, 8, C_LIME, C_LIME);
    }

    switch (pInfo->Kind)
    {
        case UXE_KIND_CLASSIC:      pszKind = L"Stock";         crKind = C_MINT; break;
        case UXE_KIND_NATIVE:       pszKind = L"UXEngine";      crKind = C_LIME; break;
        default:                    pszKind = L"Unknown";       crKind = C_MUTED; break;
    }

    x = Pill(hdc, rc.right - 14, yMid, pszKind, crKind, bSel ? C_RAISED : C_SURFACE);
    if (bActive)
        x = Pill(hdc, x - 8, yMid, L"Active", C_LIME, C_LIME_DARK);
    else if (!bAvail)
        x = Pill(hdc, x - 8, yMid, L"Unavailable", C_MUTED, bSel ? C_RAISED : C_SURFACE);

    rcText.left = rc.left + 36;
    rcText.right = x - 12;
    rcText.top = rc.top + 11;
    rcText.bottom = rcText.top + 20;
    Text(hdc, ghfBold, bAvail ? C_TEXT : C_MUTED, pInfo->szName, &rcText, DT_SINGLELINE | DT_END_ELLIPSIS);

    rcText.top = rcText.bottom + 2;
    rcText.bottom = rc.bottom - 8;
    if (pInfo->szAuthor[0])
    {
        WCHAR sz[UXE_MAX_TEXT + UXE_MAX_NAME + 4];
        StringCchPrintfW(sz, ARRAYSIZE(sz), L"%s \x00B7 %s", pInfo->szDescription, pInfo->szAuthor);
        Text(hdc, ghfSmall, C_MUTED, sz, &rcText, DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    else
    {
        Text(hdc, ghfSmall, C_MUTED, pInfo->szDescription, &rcText, DT_SINGLELINE | DT_END_ELLIPSIS);
    }
}

static VOID PaintButton(_In_ HDC hdc, _In_ int iHit, _In_ PCWSTR psz, _In_ BOOL bPrimary, _In_ BOOL bEnabled)
{
    BOOL bHot = bEnabled && giHot == iHit;
    COLORREF crFill, crLine, crText;
    RECT rc;

    ButtonRect(iHit, &rc);
    if (bPrimary && bEnabled)
    {
        crFill = bHot ? RGB(216, 242, 150) : C_LIME;
        crLine = crFill;
        crText = C_ON_LIME;
    }
    else
    {
        crFill = bHot ? C_LINE : C_RAISED;
        crLine = C_LINE;
        crText = bEnabled ? C_TEXT : C_MUTED;
    }
    FillRound(hdc, &rc, BUTTON_RADIUS, crFill, crLine);
    Text(hdc, ghfBold, crText, psz, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static VOID Paint(_In_ HDC hdcWnd)
{
    HDC hdc;
    HBITMAP hbm;
    HGDIOBJ hbmOld;
    HBRUSH hbr;
    HRGN hrgn;
    RECT rcClient, rc, rcList;
    int i, cx, cy;

    GetClientRect(ghWnd, &rcClient);
    cx = max(1, rcClient.right);
    cy = max(1, rcClient.bottom);

    hdc = CreateCompatibleDC(hdcWnd);
    hbm = CreateCompatibleBitmap(hdcWnd, cx, cy);
    hbmOld = SelectObject(hdc, hbm);
    SetBkMode(hdc, TRANSPARENT);

    hbr = CreateSolidBrush(C_BASE);
    FillRect(hdc, &rcClient, hbr);
    DeleteObject(hbr);

    /* Header */
    SetRect(&rc, PAD, 20, cx - PAD, 34);
    Text(hdc, ghfCaps, C_MUTED, L"NOCTURNALOS / UXENGINE", &rc, DT_SINGLELINE);
    SetRect(&rc, PAD, 36, cx - PAD, 64);
    Text(hdc, ghfTitle, C_TEXT, L"Themes", &rc, DT_SINGLELINE);
    SetRect(&rc, PAD, 66, cx - PAD, 84);
    Text(hdc, ghfSmall, C_MUTED, L"Choose how the shell is drawn. Changes apply to the whole system.", &rc,
         DT_SINGLELINE | DT_END_ELLIPSIS);

    SetRect(&rc, PAD, HEADER_H - 10, cx - PAD, HEADER_H - 9);
    hbr = CreateSolidBrush(C_LINE);
    FillRect(hdc, &rc, hbr);
    DeleteObject(hbr);

    /* The list, clipped to its rectangle */
    ListRect(&rcList);
    hrgn = CreateRectRgnIndirect(&rcList);
    SelectClipRgn(hdc, hrgn);
    if (gcThemes)
    {
        for (i = 0; i < (int)gcThemes; i++)
            PaintRow(hdc, i);
    }
    else
    {
        Text(hdc, ghfBody, C_MUTED,
             FAILED(ghrEngine) ? L"UXEngine could not be reached." : L"No themes found.",
             &rcList, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectClipRgn(hdc, NULL);
    DeleteObject(hrgn);

    /* Footer */
    SetRect(&rc, PAD, cy - FOOTER_H, cx - PAD, cy - FOOTER_H + 1);
    hbr = CreateSolidBrush(C_LINE);
    FillRect(hdc, &rc, hbr);
    DeleteObject(hbr);

    ButtonRect(HIT_RESTORE, &rc);
    rc.right = rc.left - 12;
    rc.left = PAD;
    Text(hdc, ghfSmall, gcrStatus, gszStatus, &rc, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    PaintButton(hdc, HIT_RESTORE, L"Restore stock", FALSE, SUCCEEDED(ghrEngine));
    PaintButton(hdc, HIT_APPLY, L"Apply", TRUE, CanApply());

    BitBlt(hdcWnd, 0, 0, cx, cy, hdc, 0, 0, SRCCOPY);

    SelectObject(hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdc);
}

/* Window */

static VOID SetHot(_In_ int iHot)
{
    if (iHot != giHot)
    {
        giHot = iHot;
        InvalidateRect(ghWnd, NULL, FALSE);
    }
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    int iHit;

    if (guChangeMsg && uMsg == guChangeMsg)
    {
        Reload();
        return 0;
    }

    switch (uMsg)
    {
        case WM_CREATE:
            ghWnd = hWnd;
            Reload();
            return 0;

        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);
            Paint(hdc);
            EndPaint(hWnd, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE:
            ClampScroll();
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;

        case WM_GETMINMAXINFO:
        {
            PMINMAXINFO pmmi = (PMINMAXINFO)lParam;
            pmmi->ptMinTrackSize.x = MIN_W;
            pmmi->ptMinTrackSize.y = MIN_H;
            return 0;
        }

        case WM_MOUSEMOVE:
            if (!gbTracking)
            {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hWnd, 0 };
                gbTracking = TrackMouseEvent(&tme);
            }
            SetHot(HitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)));
            return 0;

        case WM_MOUSELEAVE:
            gbTracking = FALSE;
            SetHot(HIT_NONE);
            return 0;

        case WM_LBUTTONDOWN:
            SetFocus(hWnd);
            iHit = HitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (iHit >= 0)
                Select(iHit);
            else if (iHit == HIT_APPLY && CanApply())
                ApplySelected();
            else if (iHit == HIT_RESTORE && SUCCEEDED(ghrEngine))
                RestoreStock();
            return 0;

        case WM_LBUTTONDBLCLK:
            iHit = HitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (iHit >= 0)
            {
                Select(iHit);
                ApplySelected();
            }
            return 0;

        case WM_MOUSEWHEEL:
            giScroll -= GET_WHEEL_DELTA_WPARAM(wParam) * (ROW_H + ROW_GAP) / WHEEL_DELTA;
            ClampScroll();
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;

        case WM_KEYDOWN:
            switch (wParam)
            {
                case VK_UP:     Select(giSel - 1); return 0;
                case VK_DOWN:   Select(giSel + 1); return 0;
                case VK_HOME:   Select(0); return 0;
                case VK_END:    Select((int)gcThemes - 1); return 0;
                case VK_RETURN: ApplySelected(); return 0;
                case VK_F5:     UxeRefresh(); Reload(); return 0;
                case VK_ESCAPE: DestroyWindow(hWnd); return 0;
            }
            break;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
}

static HFONT MakeFont(_In_ int iHeight, _In_ int iWeight)
{
    return CreateFontW(-iHeight, 0, 0, 0, iWeight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Tahoma");
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR pszCmdLine, int nShowCmd)
{
    WNDCLASSW wc;
    HWND hWnd;
    MSG msg;
    RECT rc;

    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(pszCmdLine);

    /* One window: a second start brings it up */
    hWnd = FindWindowW(APP_CLASS, NULL);
    if (hWnd)
    {
        if (IsIconic(hWnd))
            ShowWindow(hWnd, SW_RESTORE);
        SetForegroundWindow(hWnd);
        return 0;
    }

    ghInst = hInstance;
    ghfCaps = MakeFont(10, FW_BOLD);
    ghfTitle = MakeFont(24, FW_BOLD);
    ghfBody = MakeFont(13, FW_NORMAL);
    ghfBold = MakeFont(13, FW_BOLD);
    ghfSmall = MakeFont(11, FW_NORMAL);
    guChangeMsg = UxeGetChangeMessage();

    ZeroMemory(&wc, sizeof(wc));
    wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(NULL, (PCWSTR)IDI_APPLICATION);
    wc.hCursor = LoadCursorW(NULL, (PCWSTR)IDC_ARROW);
    wc.lpszClassName = APP_CLASS;
    if (!RegisterClassW(&wc))
        return 1;

    SetRect(&rc, 0, 0, WIN_W, WIN_H);
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX, FALSE);

    hWnd = CreateWindowExW(0, APP_CLASS, APP_TITLE, WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX,
                           CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                           NULL, NULL, hInstance, NULL);
    if (!hWnd)
        return 1;

    ShowWindow(hWnd, nShowCmd);
    UpdateWindow(hWnd);

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DeleteObject(ghfCaps);
    DeleteObject(ghfTitle);
    DeleteObject(ghfBody);
    DeleteObject(ghfBold);
    DeleteObject(ghfSmall);
    return (int)msg.wParam;
}
