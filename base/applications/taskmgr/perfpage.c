/*
 * PROJECT:     ReactOS Task Manager
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Performance Page
 * COPYRIGHT:   Copyright 1999-2001 Brian Palmer <brianp@reactos.org>
 */

#include "precomp.h"
#include <shlwapi.h>

TM_GRAPH_CONTROL PerformancePageCpuUsageHistoryGraph;
TM_GRAPH_CONTROL PerformancePageMemUsageHistoryGraph;
TM_GRAPH_CONTROL PerformancePageGpuUsageHistoryGraph;
HWND hPerformancePageGpuUsageHistoryGraph;            /* GPU Usage History Graph, made at run time */

HWND hPerformancePage;                /* Performance Property Page */
static HWND hCpuUsageGraph;                  /* CPU Usage Graph */
static HWND hMemUsageGraph;                  /* MEM Usage Graph */
HWND hPerformancePageCpuUsageHistoryGraph;           /* CPU Usage History Graph */
HWND hPerformancePageMemUsageHistoryGraph;           /* Memory Usage History Graph */
static HWND hTotalsFrame;                    /* Totals Frame */
static HWND hCommitChargeFrame;              /* Commit Charge Frame */
static HWND hKernelMemoryFrame;              /* Kernel Memory Frame */
static HWND hPhysicalMemoryFrame;            /* Physical Memory Frame */
static HWND hCpuUsageFrame;
static HWND hMemUsageFrame;
static HWND hCpuUsageHistoryFrame;
static HWND hMemUsageHistoryFrame;
static HWND hCommitChargeTotalEdit;          /* Commit Charge Total Edit Control */
static HWND hCommitChargeLimitEdit;          /* Commit Charge Limit Edit Control */
static HWND hCommitChargePeakEdit;           /* Commit Charge Peak Edit Control */
static HWND hKernelMemoryTotalEdit;          /* Kernel Memory Total Edit Control */
static HWND hKernelMemoryPagedEdit;          /* Kernel Memory Paged Edit Control */
static HWND hKernelMemoryNonPagedEdit;       /* Kernel Memory NonPaged Edit Control */
static HWND hPhysicalMemoryTotalEdit;        /* Physical Memory Total Edit Control */
static HWND hPhysicalMemoryAvailableEdit;    /* Physical Memory Available Edit Control */
static HWND hPhysicalMemorySystemCacheEdit;  /* Physical Memory System Cache Edit Control */
static HWND hTotalsHandleCountEdit;          /* Total Handles Edit Control */
static HWND hTotalsProcessCountEdit;         /* Total Processes Edit Control */
static HWND hTotalsThreadCountEdit;          /* Total Threads Edit Control */

#ifdef RUN_PERF_PAGE
static HANDLE hPerformanceThread = NULL;
static DWORD  dwPerformanceThread;
#endif

static int nPerformancePageWidth;
static int nPerformancePageHeight;
static int lastX, lastY;
DWORD WINAPI PerformancePageRefreshThread(PVOID Parameter);

void AdjustFrameSize(HWND hCntrl, HWND hDlg, int nXDifference, int nYDifference, int pos)
{
    RECT  rc;
    int   cx, cy, sx, sy;

    GetClientRect(hCntrl, &rc);
    MapWindowPoints(hCntrl, hDlg, (LPPOINT)(PRECT)(&rc), sizeof(RECT)/sizeof(POINT));
    if (pos) {
        cx = rc.left;
        cy = rc.top;
        sx = rc.right - rc.left;
        switch (pos) {
        case 1:
            break;
        case 2:
            cy += nYDifference / 2;
            break;
        case 3:
            sx += nXDifference;
            break;
        case 4:
            cy += nYDifference / 2;
            sx += nXDifference;
            break;
        }
        sy = rc.bottom - rc.top + nYDifference / 2;
        SetWindowPos(hCntrl, NULL, cx, cy, sx, sy, SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_NOZORDER);
    } else {
        cx = rc.left + nXDifference;
        cy = rc.top + nYDifference;
        SetWindowPos(hCntrl, NULL, cx, cy, 0, 0, SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_NOSIZE|SWP_NOZORDER);
    }
    InvalidateRect(hCntrl, NULL, TRUE);
}

static inline
void AdjustControlPosition(HWND hCntrl, HWND hDlg, int nXDifference, int nYDifference)
{
    AdjustFrameSize(hCntrl, hDlg, nXDifference, nYDifference, 0);
}

static inline
void AdjustCntrlPos(int ctrl_id, HWND hDlg, int nXDifference, int nYDifference)
{
    AdjustFrameSize(GetDlgItem(hDlg, ctrl_id), hDlg, nXDifference, nYDifference, 0);
}

//# Nocturnal: the page is drawn as cards; of the dialog's controls only the
//# two history graphs stay, placed inside their cards
#define NP_PAGE     RGB(20, 22, 29)
#define NP_CARD     RGB(25, 28, 36)
#define NP_EDGE     RGB(38, 42, 54)
#define NP_LABEL    RGB(141, 148, 165)
#define NP_TEXT     RGB(205, 210, 222)

static RECT rcNpCpu, rcNpMem, rcNpCpuHist, rcNpMemHist, rcNpTotals, rcNpPhys, rcNpGpu, rcNpGpuHist;

//# A string resource, or the English text when the language has none yet
static void NpString(UINT id, LPCWSTR pszFallback, LPWSTR psz, int cch)
{
    if (!LoadStringW(hInst, id, psz, cch))
        StringCchCopyW(psz, cch, pszFallback);
}

static HFONT NpFont(int iPx, BOOL bBold)
{
    LOGFONTW lf;
    GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf);
    lf.lfHeight = -iPx;
    lf.lfWeight = bBold ? FW_SEMIBOLD : FW_NORMAL;
    lf.lfQuality = ANTIALIASED_QUALITY;
    return CreateFontIndirectW(&lf);
}

static void NpLayout(HWND hDlg)
{
    RECT rc;
    int pad = 6, gap = 8, col = 110, bottom = 100, w, h, rowH;

    GetClientRect(hDlg, &rc);
    w = rc.right; h = rc.bottom;
    //# Three rows now: CPU, memory, GPU
    rowH = (h - 2 * pad - 3 * gap - bottom) / 3;
    if (rowH < 40) rowH = 40;

    SetRect(&rcNpCpu, pad, pad, pad + col, pad + rowH);
    SetRect(&rcNpCpuHist, pad + col + gap, pad, w - pad, pad + rowH);
    SetRect(&rcNpMem, pad, rcNpCpu.bottom + gap, pad + col, rcNpCpu.bottom + gap + rowH);
    SetRect(&rcNpMemHist, pad + col + gap, rcNpMem.top, w - pad, rcNpMem.bottom);
    SetRect(&rcNpGpu, pad, rcNpMem.bottom + gap, pad + col, rcNpMem.bottom + gap + rowH);
    SetRect(&rcNpGpuHist, pad + col + gap, rcNpGpu.top, w - pad, rcNpGpu.bottom);
    SetRect(&rcNpTotals, pad, rcNpGpu.bottom + gap, pad + col, h - pad);
    SetRect(&rcNpPhys, pad + col + gap, rcNpTotals.top, w - pad, h - pad);

    SetWindowPos(hPerformancePageCpuUsageHistoryGraph, NULL, rcNpCpuHist.left + 12, rcNpCpuHist.top + 30,
                 rcNpCpuHist.right - rcNpCpuHist.left - 24, rcNpCpuHist.bottom - rcNpCpuHist.top - 42,
                 SWP_NOACTIVATE | SWP_NOZORDER);
    SetWindowPos(hPerformancePageMemUsageHistoryGraph, NULL, rcNpMemHist.left + 12, rcNpMemHist.top + 30,
                 rcNpMemHist.right - rcNpMemHist.left - 24, rcNpMemHist.bottom - rcNpMemHist.top - 42,
                 SWP_NOACTIVATE | SWP_NOZORDER);
    if (hPerformancePageGpuUsageHistoryGraph)
        SetWindowPos(hPerformancePageGpuUsageHistoryGraph, NULL, rcNpGpuHist.left + 12, rcNpGpuHist.top + 30,
                     rcNpGpuHist.right - rcNpGpuHist.left - 24, rcNpGpuHist.bottom - rcNpGpuHist.top - 42,
                     SWP_NOACTIVATE | SWP_NOZORDER);
    InvalidateRect(hDlg, NULL, FALSE);
}

static void NpCardText(HDC hdc, const RECT *prc, LPCWSTR pszLabel, HFONT hfLabel)
{
    HBRUSH hbr = CreateSolidBrush(NP_CARD);
    HPEN hpen = CreatePen(PS_SOLID, 1, NP_EDGE);
    HGDIOBJ ob = SelectObject(hdc, hbr), op = SelectObject(hdc, hpen);

    RoundRect(hdc, prc->left, prc->top, prc->right, prc->bottom, 14, 14);
    SelectObject(hdc, ob); SelectObject(hdc, op);
    DeleteObject(hbr); DeleteObject(hpen);

    if (pszLabel && *pszLabel)
    {
        RECT r = *prc;
        HGDIOBJ of = SelectObject(hdc, hfLabel);
        r.left += 12; r.top += 10; r.right -= 12;
        SetTextColor(hdc, NP_LABEL);
        DrawTextW(hdc, pszLabel, -1, &r, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(hdc, of);
    }
}

static void NpCard(HDC hdc, const RECT *prc, HWND hLabelFrom, HFONT hfLabel)
{
    WCHAR sz[128];

    if (!hLabelFrom || !GetWindowTextW(hLabelFrom, sz, _countof(sz)))
        sz[0] = UNICODE_NULL;
    NpCardText(hdc, prc, sz, hfLabel);
}

//# The GPU row: the busiest engine of the hardware driver, or a plain note without one
static void NpPaintGpu(HDC hdc, HFONT hfLabel, HFONT hfBig)
{
    WCHAR szLabel[64], szHist[64], szNone[96], sz[192];
    LPCWSTR pszName = GpuDataGetName();
    ULONG nEngines = GpuDataGetEngineCount();
    HGDIOBJ of;
    RECT r;

    NpString(IDS_GPU_USAGE, L"GPU", szLabel, _countof(szLabel));
    NpString(IDS_GPU_HISTORY, L"GPU Usage History", szHist, _countof(szHist));
    NpString(IDS_GPU_NO_ENGINES, L"no hardware engines, the processor draws", szNone, _countof(szNone));

    NpCardText(hdc, &rcNpGpu, szLabel, hfLabel);

    if (nEngines && *pszName)
        StringCchPrintfW(sz, _countof(sz), L"%s \x00B7 %s", szHist, pszName);
    else if (nEngines)
        StringCchCopyW(sz, _countof(sz), szHist);
    else
        StringCchPrintfW(sz, _countof(sz), L"%s \x00B7 %s", szHist, szNone);
    NpCardText(hdc, &rcNpGpuHist, sz, hfLabel);

    of = SelectObject(hdc, hfBig);
    if (nEngines)
        StringCchPrintfW(sz, _countof(sz), L"%lu%%", GpuDataGetUsage());
    else
        StringCchCopyW(sz, _countof(sz), L"\x2014");
    r = rcNpGpu; r.left += 12; r.top += 30;
    SetTextColor(hdc, nEngines ? NOCT_GPU : NP_LABEL);
    DrawTextW(hdc, sz, -1, &r, DT_LEFT | DT_TOP | DT_SINGLELINE);
    SelectObject(hdc, of);
}

//# One "name ..... value" row; the name comes from the hidden static
static void NpRow(HWND hDlg, HDC hdc, const RECT *prc, int y, int idName, HWND hValue)
{
    WCHAR szN[64], szV[64];
    RECT r;

    GetDlgItemTextW(hDlg, idName, szN, _countof(szN));
    GetWindowTextW(hValue, szV, _countof(szV));
    {
        //# Digits grouped like the locale wants: 4 187 836
        WCHAR szG[64];
        NUMBERFMTW nf = { 0, 0, 3, L".", L"\x00A0", 0 };
        if (GetNumberFormatW(LOCALE_USER_DEFAULT, 0, szV, &nf, szG, _countof(szG)))
            StringCchCopyW(szV, _countof(szV), szG);
    }
    SetRect(&r, prc->left + 12, y, prc->right - 12, y + 18);
    SetTextColor(hdc, NP_TEXT);
    DrawTextW(hdc, szN, -1, &r, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(hdc, szV, -1, &r, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);
}

static void NpPaint(HWND hDlg)
{
    PAINTSTRUCT ps;
    RECT rc, r;
    HDC hdcWnd = BeginPaint(hDlg, &ps), hdc;
    HBITMAP hbm, hbmOld;
    HFONT hfLabel = NpFont(12, FALSE), hfBig = NpFont(22, FALSE), hfOld;
    WCHAR sz[64];
    ULONGLONG ull;
    HBRUSH hbr;
    int y;

    GetClientRect(hDlg, &rc);
    hdc = CreateCompatibleDC(hdcWnd);
    hbm = CreateCompatibleBitmap(hdcWnd, rc.right, rc.bottom);
    hbmOld = SelectObject(hdc, hbm);
    hbr = CreateSolidBrush(NP_PAGE);
    FillRect(hdc, &rc, hbr);
    DeleteObject(hbr);
    SetBkMode(hdc, TRANSPARENT);

    NpCard(hdc, &rcNpCpu, hCpuUsageFrame, hfLabel);
    NpCard(hdc, &rcNpMem, hMemUsageFrame, hfLabel);
    NpCard(hdc, &rcNpCpuHist, hCpuUsageHistoryFrame, hfLabel);
    NpCard(hdc, &rcNpMemHist, hMemUsageHistoryFrame, hfLabel);
    NpCard(hdc, &rcNpTotals, hTotalsFrame, hfLabel);
    NpCard(hdc, &rcNpPhys, hPhysicalMemoryFrame, hfLabel);
    NpPaintGpu(hdc, hfLabel, hfBig);

    hfOld = SelectObject(hdc, hfBig);
    wsprintfW(sz, L"%d%%", (int)PerfDataGetProcessorUsage());
    r = rcNpCpu; r.left += 12; r.top += 30;
    SetTextColor(hdc, NOCT_CPU);
    DrawTextW(hdc, sz, -1, &r, DT_LEFT | DT_TOP | DT_SINGLELINE);

    ull = PerfDataGetCommitChargeTotalK();
    wsprintfW(sz, L"%d MB", (int)(ull / 1024));
    r = rcNpMem; r.left += 12; r.top += 30;
    SetTextColor(hdc, NOCT_MEM);
    DrawTextW(hdc, sz, -1, &r, DT_LEFT | DT_TOP | DT_SINGLELINE);

    SelectObject(hdc, hfLabel);
    y = rcNpTotals.top + 34;
    NpRow(hDlg, hdc, &rcNpTotals, y, IDS_TOTALS_HANDLE_COUNT, hTotalsHandleCountEdit);
    NpRow(hDlg, hdc, &rcNpTotals, y + 20, IDS_TOTALS_THREAD_COUNT, hTotalsThreadCountEdit);
    NpRow(hDlg, hdc, &rcNpTotals, y + 40, IDS_TOTALS_PROCESS_COUNT, hTotalsProcessCountEdit);
    y = rcNpPhys.top + 34;
    NpRow(hDlg, hdc, &rcNpPhys, y, IDS_PHYSICAL_MEMORY_TOTAL, hPhysicalMemoryTotalEdit);
    NpRow(hDlg, hdc, &rcNpPhys, y + 20, IDS_PHYSICAL_MEMORY_AVAILABLE, hPhysicalMemoryAvailableEdit);
    NpRow(hDlg, hdc, &rcNpPhys, y + 40, IDS_PHYSICAL_MEMORY_SYSTEM_CACHE, hPhysicalMemorySystemCacheEdit);

    SelectObject(hdc, hfOld);
    BitBlt(hdcWnd, 0, 0, rc.right, rc.bottom, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdc);
    DeleteObject(hfLabel);
    DeleteObject(hfBig);
    EndPaint(hDlg, &ps);
}

static BOOL CALLBACK NpHideChild(HWND hwnd, LPARAM lParam)
{
    if (hwnd != hPerformancePageCpuUsageHistoryGraph && hwnd != hPerformancePageMemUsageHistoryGraph)
        ShowWindow(hwnd, SW_HIDE);
    return TRUE;
}

INT_PTR CALLBACK
PerformancePageWndProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    RECT rc;

    switch (message)
    {
        case WM_DESTROY:
            GraphCtrl_Dispose(&PerformancePageCpuUsageHistoryGraph);
            GraphCtrl_Dispose(&PerformancePageMemUsageHistoryGraph);
            GraphCtrl_Dispose(&PerformancePageGpuUsageHistoryGraph);
            GpuDataTerminate();
#ifdef RUN_PERF_PAGE
            EndLocalThread(&hPerformanceThread, dwPerformanceThread);
#endif
            break;

        case WM_INITDIALOG:
        {
            BOOL bGraph;
            TM_FORMAT fmt;

            /* Save the width and height */
            GetClientRect(hDlg, &rc);
            nPerformancePageWidth = rc.right;
            nPerformancePageHeight = rc.bottom;

            /* Update window position */
            SetWindowPos(hDlg, NULL, 15, 30, 0, 0, SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_NOSIZE|SWP_NOZORDER);

            /*
             * Get handles to all the controls
             */
            hTotalsFrame = GetDlgItem(hDlg, IDC_TOTALS_FRAME);
            hCommitChargeFrame = GetDlgItem(hDlg, IDC_COMMIT_CHARGE_FRAME);
            hKernelMemoryFrame = GetDlgItem(hDlg, IDC_KERNEL_MEMORY_FRAME);
            hPhysicalMemoryFrame = GetDlgItem(hDlg, IDC_PHYSICAL_MEMORY_FRAME);

            hCpuUsageFrame = GetDlgItem(hDlg, IDC_CPU_USAGE_FRAME);
            hMemUsageFrame = GetDlgItem(hDlg, IDC_MEM_USAGE_FRAME);
            hCpuUsageHistoryFrame = GetDlgItem(hDlg, IDC_CPU_USAGE_HISTORY_FRAME);
            hMemUsageHistoryFrame = GetDlgItem(hDlg, IDC_MEMORY_USAGE_HISTORY_FRAME);

            hCommitChargeTotalEdit = GetDlgItem(hDlg, IDC_COMMIT_CHARGE_TOTAL);
            hCommitChargeLimitEdit = GetDlgItem(hDlg, IDC_COMMIT_CHARGE_LIMIT);
            hCommitChargePeakEdit = GetDlgItem(hDlg, IDC_COMMIT_CHARGE_PEAK);
            hKernelMemoryTotalEdit = GetDlgItem(hDlg, IDC_KERNEL_MEMORY_TOTAL);
            hKernelMemoryPagedEdit = GetDlgItem(hDlg, IDC_KERNEL_MEMORY_PAGED);
            hKernelMemoryNonPagedEdit = GetDlgItem(hDlg, IDC_KERNEL_MEMORY_NONPAGED);
            hPhysicalMemoryTotalEdit = GetDlgItem(hDlg, IDC_PHYSICAL_MEMORY_TOTAL);
            hPhysicalMemoryAvailableEdit = GetDlgItem(hDlg, IDC_PHYSICAL_MEMORY_AVAILABLE);
            hPhysicalMemorySystemCacheEdit = GetDlgItem(hDlg, IDC_PHYSICAL_MEMORY_SYSTEM_CACHE);
            hTotalsHandleCountEdit = GetDlgItem(hDlg, IDC_TOTALS_HANDLE_COUNT);
            hTotalsProcessCountEdit = GetDlgItem(hDlg, IDC_TOTALS_PROCESS_COUNT);
            hTotalsThreadCountEdit = GetDlgItem(hDlg, IDC_TOTALS_THREAD_COUNT);

            hCpuUsageGraph = GetDlgItem(hDlg, IDC_CPU_USAGE_GRAPH);
            hMemUsageGraph = GetDlgItem(hDlg, IDC_MEM_USAGE_GRAPH);
            hPerformancePageMemUsageHistoryGraph = GetDlgItem(hDlg, IDC_MEM_USAGE_HISTORY_GRAPH);
            hPerformancePageCpuUsageHistoryGraph = GetDlgItem(hDlg, IDC_CPU_USAGE_HISTORY_GRAPH);

            /* Create the controls */
            fmt.clrBack = RGB(25, 28, 36);
            fmt.clrGrid = RGB(25, 28, 36);
            fmt.clrPlot0 = NOCT_CPU;
            fmt.clrPlot1 = RGB(232, 96, 96);
            fmt.GridCellWidth = fmt.GridCellHeight = 12;
            fmt.DrawSecondaryPlot = TaskManagerSettings.ShowKernelTimes;
            bGraph = GraphCtrl_Create(&PerformancePageCpuUsageHistoryGraph, hPerformancePageCpuUsageHistoryGraph, hDlg, &fmt);
            if (!bGraph)
            {
                EndDialog(hDlg, 0);
                return FALSE;
            }

            fmt.clrPlot0 = NOCT_MEM;
            fmt.clrPlot1 = RGB(110, 200, 230);
            fmt.DrawSecondaryPlot = FALSE;
            bGraph = GraphCtrl_Create(&PerformancePageMemUsageHistoryGraph, hPerformancePageMemUsageHistoryGraph, hDlg, &fmt);
            if (!bGraph)
            {
                EndDialog(hDlg, 0);
                return FALSE;
            }

            /* Start our refresh thread */
#ifdef RUN_PERF_PAGE
            hPerformanceThread = CreateThread(NULL, 0, PerformancePageRefreshThread, NULL, 0, &dwPerformanceThread);
#endif

            /*
             * Subclass graph buttons
             */
            OldGraphWndProc = (WNDPROC)SetWindowLongPtrW(hCpuUsageGraph, GWLP_WNDPROC, (LONG_PTR)Graph_WndProc);
            SetWindowLongPtrW(hMemUsageGraph, GWLP_WNDPROC, (LONG_PTR)Graph_WndProc);
            OldGraphCtrlWndProc = (WNDPROC)SetWindowLongPtrW(hPerformancePageMemUsageHistoryGraph, GWLP_WNDPROC, (LONG_PTR)GraphCtrl_WndProc);
            SetWindowLongPtrW(hPerformancePageCpuUsageHistoryGraph, GWLP_WNDPROC, (LONG_PTR)GraphCtrl_WndProc);

            EnumChildWindows(hDlg, NpHideChild, 0);

            //# The GPU graph has no dialog control of its own: a button like the others, made here
            hPerformancePageGpuUsageHistoryGraph = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                                                  0, 0, 100, 40, hDlg,
                                                                  (HMENU)(ULONG_PTR)IDC_GPU_USAGE_HISTORY_GRAPH,
                                                                  hInst, NULL);
            if (hPerformancePageGpuUsageHistoryGraph)
            {
                fmt.clrPlot0 = NOCT_GPU;
                fmt.clrPlot1 = NOCT_GPU;
                fmt.DrawSecondaryPlot = FALSE;
                if (GraphCtrl_Create(&PerformancePageGpuUsageHistoryGraph, hPerformancePageGpuUsageHistoryGraph, hDlg, &fmt))
                {
                    SetWindowLongPtrW(hPerformancePageGpuUsageHistoryGraph, GWLP_WNDPROC, (LONG_PTR)GraphCtrl_WndProc);
                }
                else
                {
                    DestroyWindow(hPerformancePageGpuUsageHistoryGraph);
                    hPerformancePageGpuUsageHistoryGraph = NULL;
                }
            }

            NpLayout(hDlg);
            return TRUE;
        }

        case WM_COMMAND:
            break;

        case WM_ERASEBKGND:
            SetWindowLongPtrW(hDlg, DWLP_MSGRESULT, TRUE);
            return TRUE;

        case WM_PAINT:
            NpPaint(hDlg);
            return TRUE;

        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED)
                NpLayout(hDlg);
            return 0;

        case WM_USER + 77: //# the old layout code, unused
        {
            int  cx, cy;
            int  nXDifference;
            int  nYDifference;

            if (wParam == SIZE_MINIMIZED)
                return 0;

            cx = LOWORD(lParam);
            cy = HIWORD(lParam);
            nXDifference = cx - nPerformancePageWidth;
            nYDifference = cy - nPerformancePageHeight;
            nPerformancePageWidth = cx;
            nPerformancePageHeight = cy;

            /* Reposition the performance page's controls */
            AdjustFrameSize(hTotalsFrame, hDlg, 0, nYDifference, 0);
            AdjustFrameSize(hCommitChargeFrame, hDlg, 0, nYDifference, 0);
            AdjustFrameSize(hKernelMemoryFrame, hDlg, 0, nYDifference, 0);
            AdjustFrameSize(hPhysicalMemoryFrame, hDlg, 0, nYDifference, 0);
            AdjustCntrlPos(IDS_COMMIT_CHARGE_TOTAL, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_COMMIT_CHARGE_LIMIT, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_COMMIT_CHARGE_PEAK, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_KERNEL_MEMORY_TOTAL, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_KERNEL_MEMORY_PAGED, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_KERNEL_MEMORY_NONPAGED, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_PHYSICAL_MEMORY_TOTAL, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_PHYSICAL_MEMORY_AVAILABLE, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_PHYSICAL_MEMORY_SYSTEM_CACHE, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_TOTALS_HANDLE_COUNT, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_TOTALS_PROCESS_COUNT, hDlg, 0, nYDifference);
            AdjustCntrlPos(IDS_TOTALS_THREAD_COUNT, hDlg, 0, nYDifference);

            AdjustControlPosition(hCommitChargeTotalEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hCommitChargeLimitEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hCommitChargePeakEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hKernelMemoryTotalEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hKernelMemoryPagedEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hKernelMemoryNonPagedEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hPhysicalMemoryTotalEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hPhysicalMemoryAvailableEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hPhysicalMemorySystemCacheEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hTotalsHandleCountEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hTotalsProcessCountEdit, hDlg, 0, nYDifference);
            AdjustControlPosition(hTotalsThreadCountEdit, hDlg, 0, nYDifference);

            nXDifference += lastX;
            nYDifference += lastY;
            lastX = lastY = 0;
            if (nXDifference % 2)
            {
                if (nXDifference > 0)
                {
                    nXDifference--;
                    lastX++;
                }
                else
                {
                    nXDifference++;
                    lastX--;
                }
            }
            if (nYDifference % 2)
            {
                if (nYDifference > 0)
                {
                    nYDifference--;
                    lastY++;
                }
                else
                {
                    nYDifference++;
                    lastY--;
                }
            }
            AdjustFrameSize(hCpuUsageFrame, hDlg, nXDifference, nYDifference, 1);
            AdjustFrameSize(hMemUsageFrame, hDlg, nXDifference, nYDifference, 2);
            AdjustFrameSize(hCpuUsageHistoryFrame, hDlg, nXDifference, nYDifference, 3);
            AdjustFrameSize(hMemUsageHistoryFrame, hDlg, nXDifference, nYDifference, 4);
            AdjustFrameSize(hCpuUsageGraph, hDlg, nXDifference, nYDifference, 1);
            AdjustFrameSize(hMemUsageGraph, hDlg, nXDifference, nYDifference, 2);
            AdjustFrameSize(hPerformancePageCpuUsageHistoryGraph, hDlg, nXDifference, nYDifference, 3);
            AdjustFrameSize(hPerformancePageMemUsageHistoryGraph, hDlg, nXDifference, nYDifference, 4);
            break;
        }
    }
    return 0;
}

void RefreshPerformancePage(void)
{
#ifdef RUN_PERF_PAGE
    /* Signal the event so that our refresh thread
     * will wake up and refresh the performance page */
    PostThreadMessage(dwPerformanceThread, WM_TIMER, 0, 0);
#endif
}

DWORD WINAPI PerformancePageRefreshThread(PVOID Parameter)
{
    ULONGLONG CommitChargeTotal;
    ULONGLONG CommitChargeLimit;
    ULONGLONG CommitChargePeak;

    ULONG CpuUsage;
    ULONG CpuKernelUsage;

    ULONGLONG KernelMemoryTotal;
    ULONGLONG KernelMemoryPaged;
    ULONGLONG KernelMemoryNonPaged;

    ULONGLONG PhysicalMemoryTotal;
    ULONGLONG PhysicalMemoryAvailable;
    ULONGLONG PhysicalMemorySystemCache;

    ULONG TotalHandles;
    ULONG TotalThreads;
    ULONG TotalProcesses;

    MSG msg;

    WCHAR Text[260];
    WCHAR szMemUsage[256], szCpuUsage[256], szProcesses[256];

    LoadStringW(hInst, IDS_STATUS_CPUUSAGE, szCpuUsage, _countof(szCpuUsage));
    LoadStringW(hInst, IDS_STATUS_MEMUSAGE, szMemUsage, _countof(szMemUsage));
    LoadStringW(hInst, IDS_STATUS_PROCESSES, szProcesses, _countof(szProcesses));

    while (1)
    {
        extern BOOL bTrackMenu; // From taskmgr.c

        int nBarsUsed1;
        int nBarsUsed2;

        WCHAR szChargeTotalFormat[256];
        WCHAR szChargeLimitFormat[256];

        /* Wait for an the event or application close */
        if (GetMessage(&msg, NULL, 0, 0) <= 0)
            return 0;

        if (msg.message == WM_TIMER)
        {
            /*
             * Update the commit charge info
             */
            CommitChargeTotal = PerfDataGetCommitChargeTotalK();
            CommitChargeLimit = PerfDataGetCommitChargeLimitK();
            CommitChargePeak  = PerfDataGetCommitChargePeakK();
            _ultow(CommitChargeTotal, Text, 10);
            SetWindowTextW(hCommitChargeTotalEdit, Text);
            _ultow(CommitChargeLimit, Text, 10);
            SetWindowTextW(hCommitChargeLimitEdit, Text);
            _ultow(CommitChargePeak, Text, 10);
            SetWindowTextW(hCommitChargePeakEdit, Text);

            StrFormatByteSizeW(CommitChargeTotal * 1024,
                               szChargeTotalFormat,
                               _countof(szChargeTotalFormat));

            StrFormatByteSizeW(CommitChargeLimit * 1024,
                               szChargeLimitFormat,
                               _countof(szChargeLimitFormat));

            if (!bTrackMenu)
            {
                wsprintfW(Text, szMemUsage, szChargeTotalFormat, szChargeLimitFormat,
                    (CommitChargeLimit ? ((CommitChargeTotal * 100) / CommitChargeLimit) : 0));
                SendMessageW(hStatusWnd, SB_SETTEXT, 2, (LPARAM)Text);
            }

            /*
             * Update the kernel memory info
             */
            KernelMemoryTotal = PerfDataGetKernelMemoryTotalK();
            KernelMemoryPaged = PerfDataGetKernelMemoryPagedK();
            KernelMemoryNonPaged = PerfDataGetKernelMemoryNonPagedK();
            _ultow(KernelMemoryTotal, Text, 10);
            SetWindowTextW(hKernelMemoryTotalEdit, Text);
            _ultow(KernelMemoryPaged, Text, 10);
            SetWindowTextW(hKernelMemoryPagedEdit, Text);
            _ultow(KernelMemoryNonPaged, Text, 10);
            SetWindowTextW(hKernelMemoryNonPagedEdit, Text);

            /*
             * Update the physical memory info
             */
            PhysicalMemoryTotal = PerfDataGetPhysicalMemoryTotalK();
            PhysicalMemoryAvailable = PerfDataGetPhysicalMemoryAvailableK();
            PhysicalMemorySystemCache = PerfDataGetPhysicalMemorySystemCacheK();
            _ultow(PhysicalMemoryTotal, Text, 10);
            SetWindowTextW(hPhysicalMemoryTotalEdit, Text);
            _ultow(PhysicalMemoryAvailable, Text, 10);
            SetWindowTextW(hPhysicalMemoryAvailableEdit, Text);
            _ultow(PhysicalMemorySystemCache, Text, 10);
            SetWindowTextW(hPhysicalMemorySystemCacheEdit, Text);

            /*
             * Update the totals info
             */
            TotalHandles = PerfDataGetSystemHandleCount();
            TotalThreads = PerfDataGetTotalThreadCount();
            TotalProcesses = PerfDataGetProcessCount();
            _ultow(TotalHandles, Text, 10);
            SetWindowTextW(hTotalsHandleCountEdit, Text);
            _ultow(TotalThreads, Text, 10);
            SetWindowTextW(hTotalsThreadCountEdit, Text);
            _ultow(TotalProcesses, Text, 10);
            SetWindowTextW(hTotalsProcessCountEdit, Text);
            if (!bTrackMenu)
            {
                wsprintfW(Text, szProcesses, TotalProcesses);
                SendMessageW(hStatusWnd, SB_SETTEXT, 0, (LPARAM)Text);
            }

            /*
             * Redraw the graphs
             */
            InvalidateRect(hCpuUsageGraph, NULL, FALSE);
            InvalidateRect(hMemUsageGraph, NULL, FALSE);

            /*
             * Get the CPU usage
             */
            CpuUsage = PerfDataGetProcessorUsage();
            CpuKernelUsage = PerfDataGetProcessorSystemUsage();

            if (!bTrackMenu)
            {
                wsprintfW(Text, szCpuUsage, CpuUsage);
                SendMessageW(hStatusWnd, SB_SETTEXT, 1, (LPARAM)Text);
            }

            /*
             * Get the memory usage
             */
            CommitChargeTotal = PerfDataGetCommitChargeTotalK();
            CommitChargeLimit = PerfDataGetCommitChargeLimitK();
            nBarsUsed1 = CommitChargeLimit ? ((CommitChargeTotal * 100) / CommitChargeLimit) : 0;

            PhysicalMemoryTotal = PerfDataGetPhysicalMemoryTotalK();
            PhysicalMemoryAvailable = PerfDataGetPhysicalMemoryAvailableK();
            nBarsUsed2 = PhysicalMemoryTotal ? ((PhysicalMemoryAvailable * 100) / PhysicalMemoryTotal) : 0;

            GraphCtrl_AddPoint(&PerformancePageCpuUsageHistoryGraph, CpuUsage, CpuKernelUsage);
            GraphCtrl_AddPoint(&PerformancePageMemUsageHistoryGraph, nBarsUsed1, nBarsUsed2);
            InvalidateRect(hPerformancePageMemUsageHistoryGraph, NULL, FALSE);
            InvalidateRect(hPerformancePageCpuUsageHistoryGraph, NULL, FALSE);

            GpuDataRefresh();
            if (hPerformancePageGpuUsageHistoryGraph)
            {
                GraphCtrl_AddPoint(&PerformancePageGpuUsageHistoryGraph, (BYTE)GpuDataGetUsage(), 0);
                InvalidateRect(hPerformancePageGpuUsageHistoryGraph, NULL, FALSE);
            }
            InvalidateRect(hPerformancePage, NULL, FALSE);
        }
    }
    return 0;
}

void PerformancePage_OnViewShowKernelTimes(void)
{
    HMENU hMenu;
    HMENU hViewMenu;

    hMenu = GetMenu(hMainWnd);
    hViewMenu = GetSubMenu(hMenu, 2);

    /* Check or uncheck the show 16-bit tasks menu item */
    if (GetMenuState(hViewMenu, ID_VIEW_SHOWKERNELTIMES, MF_BYCOMMAND) & MF_CHECKED)
    {
        CheckMenuItem(hViewMenu, ID_VIEW_SHOWKERNELTIMES, MF_BYCOMMAND|MF_UNCHECKED);
        TaskManagerSettings.ShowKernelTimes = FALSE;
        PerformancePageCpuUsageHistoryGraph.DrawSecondaryPlot = FALSE;
    }
    else
    {
        CheckMenuItem(hViewMenu, ID_VIEW_SHOWKERNELTIMES, MF_BYCOMMAND|MF_CHECKED);
        TaskManagerSettings.ShowKernelTimes = TRUE;
        PerformancePageCpuUsageHistoryGraph.DrawSecondaryPlot = TRUE;
    }

    GraphCtrl_RedrawBitmap(&PerformancePageCpuUsageHistoryGraph, PerformancePageCpuUsageHistoryGraph.BitmapHeight);
    RefreshPerformancePage();
}

void PerformancePage_OnViewCPUHistoryOneGraphAll(void)
{
    HMENU hMenu;
    HMENU hViewMenu;
    HMENU hCPUHistoryMenu;

    hMenu = GetMenu(hMainWnd);
    hViewMenu = GetSubMenu(hMenu, 2);
    hCPUHistoryMenu = GetSubMenu(hViewMenu, 3);

    TaskManagerSettings.CPUHistory_OneGraphPerCPU = FALSE;
    CheckMenuRadioItem(hCPUHistoryMenu, ID_VIEW_CPUHISTORY_ONEGRAPHALL, ID_VIEW_CPUHISTORY_ONEGRAPHPERCPU, ID_VIEW_CPUHISTORY_ONEGRAPHALL, MF_BYCOMMAND);
}

void PerformancePage_OnViewCPUHistoryOneGraphPerCPU(void)
{
    HMENU hMenu;
    HMENU hViewMenu;
    HMENU hCPUHistoryMenu;

    hMenu = GetMenu(hMainWnd);
    hViewMenu = GetSubMenu(hMenu, 2);
    hCPUHistoryMenu = GetSubMenu(hViewMenu, 3);

    TaskManagerSettings.CPUHistory_OneGraphPerCPU = TRUE;
    CheckMenuRadioItem(hCPUHistoryMenu, ID_VIEW_CPUHISTORY_ONEGRAPHALL, ID_VIEW_CPUHISTORY_ONEGRAPHPERCPU, ID_VIEW_CPUHISTORY_ONEGRAPHPERCPU, MF_BYCOMMAND);
}
