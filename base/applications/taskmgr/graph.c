/*
 * PROJECT:     ReactOS Task Manager
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Performance Graph Meters.
 * COPYRIGHT:   Copyright 1999-2001 Brian Palmer <brianp@reactos.org>
 */

#include "precomp.h"

int      nlastBarsUsed = 0;

WNDPROC  OldGraphWndProc;

void     Graph_DrawCpuUsageGraph(HDC hDC, HWND hWnd);
void     Graph_DrawMemUsageGraph(HDC hDC, HWND hWnd);
void     Graph_DrawMemUsageHistoryGraph(HDC hDC, HWND hWnd);

INT_PTR CALLBACK
Graph_WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    HDC          hdc;
    PAINTSTRUCT  ps;
    LONG         WindowId;

    switch (message)
    {
    case WM_ERASEBKGND:
        return TRUE;

    /*
     * Filter out mouse & keyboard messages
     */
    /* case WM_APPCOMMAND: */
    case WM_CAPTURECHANGED:
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MOUSEACTIVATE:
    case WM_MOUSEHOVER:
    case WM_MOUSELEAVE:
    case WM_MOUSEMOVE:
    /* case WM_MOUSEWHEEL: */
    case WM_NCHITTEST:
    case WM_NCLBUTTONDBLCLK:
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONUP:
    case WM_NCMBUTTONDBLCLK:
    case WM_NCMBUTTONDOWN:
    case WM_NCMBUTTONUP:
    /* case WM_NCMOUSEHOVER: */
    /* case WM_NCMOUSELEAVE: */
    case WM_NCMOUSEMOVE:
    case WM_NCRBUTTONDBLCLK:
    case WM_NCRBUTTONDOWN:
    case WM_NCRBUTTONUP:
    /* case WM_NCXBUTTONDBLCLK: */
    /* case WM_NCXBUTTONDOWN: */
    /* case WM_NCXBUTTONUP: */
    case WM_RBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    /* case WM_XBUTTONDBLCLK: */
    /* case WM_XBUTTONDOWN: */
    /* case WM_XBUTTONUP: */
    case WM_ACTIVATE:
    case WM_CHAR:
    case WM_DEADCHAR:
    case WM_GETHOTKEY:
    case WM_HOTKEY:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_KILLFOCUS:
    case WM_SETFOCUS:
    case WM_SETHOTKEY:
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:

    case WM_NCCALCSIZE:
        return 0;

    case WM_PAINT:
        hdc = BeginPaint(hWnd, &ps);

        WindowId = GetWindowLongPtrW(hWnd, GWLP_ID);

        switch (WindowId)
        {
        case IDC_CPU_USAGE_GRAPH:
            Graph_DrawCpuUsageGraph(hdc, hWnd);
            break;
        case IDC_MEM_USAGE_GRAPH:
            Graph_DrawMemUsageGraph(hdc, hWnd);
            break;
        case IDC_MEM_USAGE_HISTORY_GRAPH:
            Graph_DrawMemUsageHistoryGraph(hdc, hWnd);
            break;
        }

        EndPaint(hWnd, &ps);
        return 0;
    }

    /*
     * Pass on all non-handled messages
     */
    return CallWindowProcW(OldGraphWndProc, hWnd, message, wParam, lParam);
}

//# Nocturnal: a dark card, the value large in the accent, a slim rounded meter
static void Graph_DrawMeter(HDC hDC, HWND hWnd, LPCWSTR Text, int Percent, COLORREF crAccent)
{
    RECT rc, rcText, rcBar;
    HFONT hFont, hOldFont;
    HBRUSH hbr, hOldBrush;
    HPEN hOldPen;
    LOGFONTW lf;
    int w;

    GetClientRect(hWnd, &rc);
    FillSolidRect(hDC, &rc, RGB(25, 28, 36));

    GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf);
    lf.lfHeight = -((rc.bottom - rc.top) / 4);
    lf.lfQuality = CLEARTYPE_QUALITY;
    hFont = CreateFontIndirectW(&lf);
    hOldFont = SelectObject(hDC, hFont);
    SetBkMode(hDC, TRANSPARENT);
    SetTextColor(hDC, crAccent);
    rcText = rc;
    rcText.bottom = rc.bottom - 16;
    DrawTextW(hDC, Text, -1, &rcText, DT_VCENTER | DT_CENTER | DT_NOPREFIX | DT_SINGLELINE);
    SelectObject(hDC, hOldFont);
    DeleteObject(hFont);

    if (Percent < 0) Percent = 0;
    if (Percent > 100) Percent = 100;
    rcBar.left = rc.left + 8;
    rcBar.right = rc.right - 8;
    rcBar.bottom = rc.bottom - 8;
    rcBar.top = rcBar.bottom - 6;

    hOldPen = SelectObject(hDC, GetStockObject(NULL_PEN));
    hbr = CreateSolidBrush(RGB(42, 46, 58));
    hOldBrush = SelectObject(hDC, hbr);
    RoundRect(hDC, rcBar.left, rcBar.top, rcBar.right + 1, rcBar.bottom + 1, 6, 6);
    SelectObject(hDC, hOldBrush);
    DeleteObject(hbr);

    w = (rcBar.right - rcBar.left) * Percent / 100;
    if (w > 0)
    {
        hbr = CreateSolidBrush(crAccent);
        hOldBrush = SelectObject(hDC, hbr);
        RoundRect(hDC, rcBar.left, rcBar.top, rcBar.left + max(w, 6) + 1, rcBar.bottom + 1, 6, 6);
        SelectObject(hDC, hOldBrush);
        DeleteObject(hbr);
    }
    SelectObject(hDC, hOldPen);
}

void Graph_DrawCpuUsageGraph(HDC hDC, HWND hWnd)
{
    WCHAR Text[32];
    ULONG CpuUsage = PerfDataGetProcessorUsage();

    wsprintfW(Text, L"%d%%", (int)CpuUsage);
    Graph_DrawMeter(hDC, hWnd, Text, (int)CpuUsage, NOCT_CPU);
}

void Graph_DrawMemUsageGraph(HDC hDC, HWND hWnd)
{
    WCHAR Text[32];
    ULONGLONG Total = (ULONGLONG)PerfDataGetCommitChargeTotalK();
    ULONGLONG Limit = (ULONGLONG)PerfDataGetCommitChargeLimitK();

    if (Total > 1024)
        wsprintfW(Text, L"%d MB", (int)(Total / 1024));
    else
        wsprintfW(Text, L"%d K", (int)Total);
    Graph_DrawMeter(hDC, hWnd, Text, Limit ? (int)(Total * 100 / Limit) : 0, NOCT_MEM);
}
void Graph_DrawMemUsageHistoryGraph(HDC hDC, HWND hWnd)
{
    RECT        rcClient;
    //ULONGLONG   CommitChargeLimit;
    int         i;
    static int  offset = 0;

    if (offset++ >= 10)
        offset = 0;

    /*
     * Get the client area rectangle
     */
    GetClientRect(hWnd, &rcClient);

    /*
     * Fill it with blackness
     */
    FillSolidRect(hDC, &rcClient, RGB(0, 0, 0));

    /*
     * Get the memory usage
     */
    //CommitChargeLimit = (ULONGLONG)PerfDataGetCommitChargeLimitK();

    /*
     * Draw the graph background and horizontal bars
     */
    for (i=0; i<rcClient.bottom; i++)
    {
        if ((i % 11) == 0)
        {
            //FillSolidRect2(hDC, 0, i, rcClient.right, 1, DARK_GREEN);
        }
    }

    /*
     * Draw the vertical bars
     */
    for (i=11; i<rcClient.right + offset; i++)
    {
        if ((i % 11) == 0)
        {
            //FillSolidRect2(hDC, i - offset, 0, 1, rcClient.bottom, DARK_GREEN);
        }
    }

    /*
     * Draw the memory usage
     */
    for (i=rcClient.right; i>=0; i--)
    {
    }
}
