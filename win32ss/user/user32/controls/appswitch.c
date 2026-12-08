/*
 * PROJECT:     ReactOS user32.dll
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     App switching functionality
 * COPYRIGHT:   Copyright Johannes Anderwald (johannes.anderwald@reactos.org)
 *              Copyright David Quintana (gigaherz@gmail.com)
 *              Copyright Katayama Hirofumi MZ (katayama.hirofumi.mz@gmail.com)
 */

//
// TODO:
//       Move to Win32k.
//       Add registry support.
//
//

#include <user32.h>

WINE_DEFAULT_DEBUG_CHANNEL(user32);

#define DIALOG_MARGIN   8       // margin of dialog contents

#define CX_ICON         32      // width of icon
#define CY_ICON         32      // height of icon
#define ICON_MARGIN     4       // margin width around an icon

#define CX_ITEM         (CX_ICON + 2 * ICON_MARGIN)
#define CY_ITEM         (CY_ICON + 2 * ICON_MARGIN)
#define ITEM_MARGIN     4       // margin width around an item

#define CX_ITEM_SPACE   (CX_ITEM + 2 * ITEM_MARGIN)
#define CY_ITEM_SPACE   (CY_ITEM + 2 * ITEM_MARGIN)

#define CY_TEXT_MARGIN  4       // margin height around text

// limit the number of windows shown in the alt-tab window
// 120 windows results in (12*40) by (10*40) pixels worth of icons.
#define MAX_WINDOWS 120

// Global variables
HWND switchdialog = NULL;
HFONT dialogFont;
int selectedWindow = 0;
BOOL isOpen = FALSE;

int fontHeight=0;

WCHAR windowText[1024];

HWND windowList[MAX_WINDOWS];
HICON iconList[MAX_WINDOWS];
int windowCount = 0;

int cxBorder, cyBorder;
int nItems, nCols, nRows;
int itemsW, itemsH;
int totalW, totalH;
int xOffset, yOffset;
POINT ptStart;

int nShift = 0;

BOOL Esc = FALSE;

enum { DefSwitchRows = 3, DefSwitchColumns = 7 };
BOOL CoolSwitch = TRUE;
int CoolSwitchRows = DefSwitchRows;
int CoolSwitchColumns = DefSwitchColumns;
BOOL SettingsLoaded = FALSE;

// window style
const DWORD Style = WS_POPUP | WS_DISABLED;
const DWORD ExStyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;

static int GetRegInt(HKEY hKey, PCWSTR Name, int DefVal)
{
    WCHAR buf[sizeof("-2147483648")];
    DWORD cb = sizeof(buf), type;
    DWORD err = RegQueryValueExW(hKey, Name, NULL, &type, (BYTE*)buf, &cb);
    if (err == ERROR_SUCCESS && cb <= sizeof(buf) - sizeof(*buf))
    {
        buf[cb / sizeof(*buf)] = UNICODE_NULL;
        if (type == REG_SZ || type == REG_EXPAND_SZ)
        {
            WCHAR *pszEnd;
            long Value = wcstol(buf, &pszEnd, 10);
            return pszEnd > buf ? Value : DefVal;
        }
        if ((type == REG_DWORD || type == REG_BINARY) && cb == sizeof(DWORD))
        {
            return *(DWORD*)buf;
        }
    }
    return DefVal;
}

static void LoadCoolSwitchSettings(void)
{
    HKEY hKey;

    if (SettingsLoaded
#if DBG
        && !(GetKeyState(VK_SCROLL) & 1) // If Scroll-Lock is on, always read the settings
#endif
        )
    {
        return;
    }

    SettingsLoaded = TRUE;
    // TODO: Should read from win.ini instead when IniFileMapping is implemented
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_READ, &hKey))
    {
        CoolSwitch = GetRegInt(hKey, L"CoolSwitch", TRUE);
        CoolSwitchRows = GetRegInt(hKey, L"CoolSwitchRows", DefSwitchRows);
        CoolSwitchColumns = GetRegInt(hKey, L"CoolSwitchColumns", DefSwitchColumns);
        RegCloseKey(hKey);
    }

    if (CoolSwitchRows * CoolSwitchColumns < 3)
    {
        CoolSwitchRows = DefSwitchRows;
        CoolSwitchColumns = DefSwitchColumns;
    }

    TRACE("CoolSwitch: %d\n", CoolSwitch);
    TRACE("CoolSwitchRows: %d\n", CoolSwitchRows);
    TRACE("CoolSwitchColumns: %d\n", CoolSwitchColumns);
}

void ResizeAndCenter(HWND hwnd, int width, int height)
{
   int x, y;
   RECT Rect;

   int screenwidth = GetSystemMetrics(SM_CXSCREEN);
   int screenheight = GetSystemMetrics(SM_CYSCREEN);

   x = (screenwidth - width) / 2;
   y = (screenheight - height) / 2;

   SetRect(&Rect, x, y, x + width, y + height);
   AdjustWindowRectEx(&Rect, Style, FALSE, ExStyle);

   x = Rect.left;
   y = Rect.top;
   width = Rect.right - Rect.left;
   height = Rect.bottom - Rect.top;
   MoveWindow(hwnd, x, y, width, height, FALSE);

   ptStart.x = x;
   ptStart.y = y;
}

void CompleteSwitch(BOOL doSwitch)
{
   if (!isOpen)
      return;

   isOpen = FALSE;

   TRACE("[ATbot] CompleteSwitch Hiding Window.\n");
   ShowWindowAsync(switchdialog, SW_HIDE);

   if(doSwitch)
   {
      if(selectedWindow >= windowCount)
         return;

      // FIXME: workaround because reactos fails to activate the previous window correctly.
      //if(selectedWindow != 0)
      {
         HWND hwnd = windowList[selectedWindow];

         GetWindowTextW(hwnd, windowText, _countof(windowText));

         TRACE("[ATbot] CompleteSwitch Switching to 0x%08x (%ls)\n", hwnd, windowText);

         SwitchToThisWindow(hwnd, TRUE);
      }
   }

   windowCount = 0;
}

BOOL CALLBACK EnumerateCallback(HWND window, LPARAM lParam)
{
    HICON hIcon = NULL;
    LRESULT bAlive;

    UNREFERENCED_PARAMETER(lParam);

    // First try to get the big icon assigned to the window
#define ICON_TIMEOUT 100 // in milliseconds
    bAlive = SendMessageTimeoutW(window, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK,
                                 ICON_TIMEOUT, (PDWORD_PTR)&hIcon);
    if (!hIcon)
    {
        // If no icon is assigned, try to get the icon assigned to the windows' class
        hIcon = (HICON)GetClassLongPtrW(window, GCL_HICON);
        if (!hIcon)
        {
            // If we still don't have an icon, see if we can do with the small icon,
            // or a default application icon
            if (bAlive)
            {
                SendMessageTimeoutW(window, WM_GETICON, ICON_SMALL2, 0,
                                    SMTO_ABORTIFHUNG | SMTO_BLOCK, ICON_TIMEOUT,
                                    (PDWORD_PTR)&hIcon);
            }
#undef ICON_TIMEOUT
            if (!hIcon)
            {
                // using windows logo icon as default
                hIcon = gpsi->hIconWindows;
                if (!hIcon)
                {
                    //if all attempts to get icon fails go to the next window
                    return TRUE;
                }
            }
        }
    }

    windowList[windowCount] = window;
    iconList[windowCount] = CopyIcon(hIcon);
    windowCount++;

    // If we got to the max number of windows, we won't be able to add any more
    return (windowCount < MAX_WINDOWS);
}

static HWND GetNiceRootOwner(HWND hwnd)
{
    HWND hwndOwner;
    DWORD ExStyle, OwnerExStyle;

    for (;;)
    {
        // A window with WS_EX_APPWINDOW is treated as if it has no owner
        ExStyle = GetWindowLong(hwnd, GWL_EXSTYLE);
        if (ExStyle & WS_EX_APPWINDOW)
            break;

        // Is the owner visible?
        // An window with WS_EX_TOOLWINDOW is treated as if it weren't visible
        hwndOwner = GetWindow(hwnd, GW_OWNER);
        OwnerExStyle = GetWindowLong(hwndOwner, GWL_EXSTYLE);
        if (!IsWindowVisible(hwndOwner) || (OwnerExStyle & WS_EX_TOOLWINDOW))
            break;

        hwnd = hwndOwner;
    }

    return hwnd;
}

// c.f. https://devblogs.microsoft.com/oldnewthing/20071008-00/?p=24863
BOOL IsAltTabWindow(HWND hwnd)
{
    LONG_PTR ExStyle, ClassStyle;
    RECT rc;
    HWND hwndTry, hwndWalk;
    WCHAR szClass[64];

    // must be visible
    if (!IsWindowVisible(hwnd))
        return FALSE;

    // must not be WS_EX_TOOLWINDOW nor WS_EX_NOACTIVATE
    ExStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ExStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))
        return FALSE;

    // must be not empty rect
    GetWindowRect(hwnd, &rc);
    if (IsRectEmpty(&rc))
        return FALSE;

    // check special windows
    if (!GetClassNameW(hwnd, szClass, _countof(szClass)) ||
        wcscmp(szClass, L"Shell_TrayWnd") == 0 ||
        wcscmp(szClass, L"Progman") == 0)
    {
        return TRUE;
    }

    // must not be an IME-related window
    ClassStyle = GetClassLongPtrW(hwnd, GCL_STYLE);
    if (ClassStyle & CS_IME)
        return FALSE;

    // get 'nice' root owner
    hwndWalk = GetNiceRootOwner(hwnd);

    // walk back from hwndWalk toward hwnd
    for (;;)
    {
        hwndTry = GetLastActivePopup(hwndWalk);
        if (hwndTry == hwndWalk)
            break;

        ExStyle = GetWindowLong(hwndTry, GWL_EXSTYLE);
        if (IsWindowVisible(hwndTry) && !(ExStyle & WS_EX_TOOLWINDOW))
            break;

        hwndWalk = hwndTry;
    }

    return hwnd == hwndTry;     // Reached?
}

static BOOL CALLBACK
EnumWindowsProc(HWND hwnd, LPARAM lParam)
{
    if (IsAltTabWindow(hwnd))
    {
        if (!EnumerateCallback(hwnd, lParam))
            return FALSE;
    }
    return TRUE;
}

/* The switcher is part of the shell and drawn in its palette */
#define AS_WINDOW       RGB(0x0E, 0x19, 0x1E)
#define AS_CHROME       RGB(0x17, 0x27, 0x2D)
#define AS_RAISED       RGB(0x14, 0x23, 0x2A)
#define AS_FIELD        RGB(0x1A, 0x2A, 0x30)
#define AS_LINE         RGB(0x21, 0x33, 0x3A)
#define AS_LINE_STRONG  RGB(0x2D, 0x43, 0x4A)
#define AS_TEXT         RGB(0xE6, 0xEC, 0xE8)
#define AS_MUTED        RGB(0x8F, 0x9C, 0x9B)
#define AS_LIME         RGB(0xC5, 0xE7, 0x7D)
#define AS_LIME_FILL    RGB(0x28, 0x3A, 0x35)   /* lime at 10 % over the chrome */

#define PANEL_PAD       24
#define PANEL_RADIUS    20
#define CARD_W          200
#define CARD_H          148
#define CARD_GAP        16
#define CARD_RADIUS     14
#define HINT_HEIGHT     44
#define MAX_COLS        6
#define MAX_ROWS        2

/* The compositor rounds what carries this property, see win32k's dwm.h */
#define DWM_CORNER_PROP 0x4E48
#define DWM_OUTLINE_PROP 0x4E49
#define DWM_OUTLINE_ENABLE 0x01000000

static HFONT titleFont, hintFont, keyFont;

/* Where card i of the ones shown sits; the last row is centred */
static void GetCardRect(int i, RECT *prc)
{
    int row = i / nCols, col = i % nCols;
    int inRow = min(nCols, nItems - row * nCols);
    int x = PANEL_PAD + col * (CARD_W + CARD_GAP) + (nCols - inRow) * (CARD_W + CARD_GAP) / 2;
    int y = PANEL_PAD + row * (CARD_H + CARD_GAP);

    SetRect(prc, x, y, x + CARD_W, y + CARD_H);
}

void ProcessMouseMessage(UINT message, LPARAM lParam)
{
   POINT pt = { (SHORT)LOWORD(lParam), (SHORT)HIWORD(lParam) };
   RECT rc;
   int i;

   for (i = 0; i < nItems; i++)
   {
      GetCardRect(i, &rc);
      if (PtInRect(&rc, pt))
         break;
   }
   if (i == nItems)
      return;

   selectedWindow = i + nShift;
   if (message == WM_MOUSEMOVE)
      InvalidateRect(switchdialog, NULL, FALSE);
   else
      CompleteSwitch(TRUE);
}

static void FillRound(HDC hdc, const RECT *prc, int radius, COLORREF crFill, COLORREF crLine, int line)
{
    HBRUSH hbr = CreateSolidBrush(crFill);
    HPEN hpen = CreatePen(PS_INSIDEFRAME, line, crLine);
    HGDIOBJ hbrOld = SelectObject(hdc, hbr), hpenOld = SelectObject(hdc, hpen);

    RoundRect(hdc, prc->left, prc->top, prc->right, prc->bottom, radius, radius);
    SelectObject(hdc, hbrOld);
    SelectObject(hdc, hpenOld);
    DeleteObject(hbr);
    DeleteObject(hpen);
}

/* "Alt" "+" "Tab" Next  "Shift" Previous  "Esc" Cancel, centred */
static void PaintHints(HDC hdc, const RECT *prcRow)
{
    static const struct { PCWSTR key; PCWSTR label; } hints[] =
    {
        { L"Alt", NULL }, { NULL, L"+" }, { L"Tab", L"Next" },
        { L"Shift", L"Previous" }, { L"Esc", L"Cancel" }
    };
    int widths[_countof(hints)], total = 0, x, i;
    SIZE size;

    for (i = 0; i < (int)_countof(hints); i++)
    {
        widths[i] = 0;
        if (hints[i].key)
        {
            SelectObject(hdc, keyFont);
            GetTextExtentPoint32W(hdc, hints[i].key, lstrlenW(hints[i].key), &size);
            widths[i] += size.cx + 16;
        }
        if (hints[i].label)
        {
            SelectObject(hdc, hintFont);
            GetTextExtentPoint32W(hdc, hints[i].label, lstrlenW(hints[i].label), &size);
            widths[i] += size.cx + (hints[i].key ? 8 : 0);
        }
        total += widths[i] + (i ? 14 : 0);
    }

    x = prcRow->left + (prcRow->right - prcRow->left - total) / 2;
    for (i = 0; i < (int)_countof(hints); i++)
    {
        int yMid = (prcRow->top + prcRow->bottom) / 2;
        RECT rc;

        if (i)
            x += 14;
        if (hints[i].key)
        {
            SelectObject(hdc, keyFont);
            GetTextExtentPoint32W(hdc, hints[i].key, lstrlenW(hints[i].key), &size);
            SetRect(&rc, x, yMid - 12, x + size.cx + 16, yMid + 12);
            FillRound(hdc, &rc, 8, AS_FIELD, AS_LINE_STRONG, 1);
            SetTextColor(hdc, AS_TEXT);
            DrawTextW(hdc, hints[i].key, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            x = rc.right + 8;
        }
        if (hints[i].label)
        {
            SelectObject(hdc, hintFont);
            GetTextExtentPoint32W(hdc, hints[i].label, lstrlenW(hints[i].label), &size);
            SetRect(&rc, x, yMid - 12, x + size.cx, yMid + 12);
            SetTextColor(hdc, AS_MUTED);
            DrawTextW(hdc, hints[i].label, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            x = rc.right;
        }
    }
}

void OnPaint(HWND hWnd)
{
    PAINTSTRUCT paint;
    HDC dialogDC, hdc;
    HBITMAP hbm;
    HGDIOBJ hbmOld, hfOld;
    RECT cRC, rc, rcPreview;
    HBRUSH hbr;
    int i;

    if (nCols == 0 || nItems == 0)
        return;

    dialogDC = BeginPaint(hWnd, &paint);
    if (dialogDC == NULL)
        return;

    GetClientRect(hWnd, &cRC);
    hdc = CreateCompatibleDC(dialogDC);
    hbm = CreateCompatibleBitmap(dialogDC, cRC.right, cRC.bottom);
    hbmOld = SelectObject(hdc, hbm);
    hfOld = SelectObject(hdc, titleFont);
    SetBkMode(hdc, TRANSPARENT);

    /* The compositor rounds the window; the outline is drawn just inside */
    hbr = CreateSolidBrush(AS_CHROME);
    FillRect(hdc, &cRC, hbr);
    DeleteObject(hbr);
    FillRound(hdc, &cRC, PANEL_RADIUS * 2, AS_CHROME, AS_LINE_STRONG, 1);

    /* Scroll when the selection is past what fits */
    if (selectedWindow >= nItems)
        nShift = selectedWindow - nItems + 1;
    else
        nShift = 0;

    for (i = 0; i < nItems; ++i)
    {
        BOOL bSelected = (selectedWindow == i + nShift);
        HWND hwnd = windowList[i + nShift];
        int len;

        GetCardRect(i, &rc);
        FillRound(hdc, &rc, CARD_RADIUS, bSelected ? AS_LIME_FILL : AS_RAISED,
                  bSelected ? AS_LIME : AS_LINE, bSelected ? 2 : 1);

        /* Header: the small icon and the title */
        DrawIconEx(hdc, rc.left + 12, rc.top + 12, iconList[i + nShift], 16, 16, 0, NULL, DI_NORMAL);
        len = GetWindowTextW(hwnd, windowText, _countof(windowText));
        SetRect(&rcPreview, rc.left + 36, rc.top + 6, rc.right - 12, rc.top + 34);
        SelectObject(hdc, titleFont);
        SetTextColor(hdc, AS_TEXT);
        DrawTextW(hdc, windowText, len, &rcPreview,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

        /* The body: the window's large icon on its own background */
        SetRect(&rcPreview, rc.left + 10, rc.top + 40, rc.right - 10, rc.bottom - 10);
        FillRound(hdc, &rcPreview, 10, AS_WINDOW, AS_WINDOW, 1);
        DrawIconEx(hdc, (rcPreview.left + rcPreview.right - CX_ICON) / 2,
                   (rcPreview.top + rcPreview.bottom - CY_ICON) / 2,
                   iconList[i + nShift], CX_ICON, CY_ICON, 0, NULL, DI_NORMAL);
    }

    SetRect(&rc, PANEL_PAD, cRC.bottom - HINT_HEIGHT - PANEL_PAD / 2, cRC.right - PANEL_PAD, cRC.bottom - PANEL_PAD / 2);
    PaintHints(hdc, &rc);

    BitBlt(dialogDC, 0, 0, cRC.right, cRC.bottom, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, hfOld);
    SelectObject(hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdc);

    EndPaint(hWnd, &paint);
}

DWORD CreateSwitcherWindow(HINSTANCE hInstance)
{
    switchdialog = CreateWindowExW(ExStyle,
                                   WC_SWITCH,
                                   L"",
                                   Style,
                                   CW_USEDEFAULT,
                                   CW_USEDEFAULT,
                                   400, 150,
                                   NULL, NULL,
                                   hInstance, NULL);
    if (!switchdialog)
    {
       TRACE("[ATbot] Task Switcher Window failed to create.\n");
       return 0;
    }

    SetPropW(switchdialog, MAKEINTATOM(DWM_CORNER_PROP), (HANDLE)(ULONG_PTR)(PANEL_RADIUS | (0xF << 8)));
    /* The 1 px line along the arc (line strong), see DWM_OUTLINE_PROP */
    SetPropW(switchdialog, MAKEINTATOM(DWM_OUTLINE_PROP), (HANDLE)(ULONG_PTR)(0x4A432D | DWM_OUTLINE_ENABLE));
    SetClassLongPtrW(switchdialog, GCL_STYLE, GetClassLongPtrW(switchdialog, GCL_STYLE) | CS_DROPSHADOW);

    isOpen = FALSE;
    return 1;
}

static HFONT CreateShellFont(int height, int weight, PCWSTR face)
{
    return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                       DEFAULT_PITCH | FF_SWISS, face);
}

DWORD GetDialogFont(VOID)
{
   /* Each weight by the name of its own face, so nothing is emboldened */
   if (!titleFont)
      titleFont = CreateShellFont(13, FW_SEMIBOLD, L"Inter 18pt SemiBold");
   if (!keyFont)
      keyFont = CreateShellFont(12, FW_SEMIBOLD, L"Inter 18pt SemiBold");
   if (!hintFont)
      hintFont = CreateShellFont(13, FW_NORMAL, L"Inter 18pt");

   dialogFont = titleFont ? titleFont : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
   return 1;
}

void PrepareWindow(VOID)
{
   nItems = min(windowCount, MAX_COLS * MAX_ROWS);
   nCols = min(nItems, MAX_COLS);
   nRows = (nItems + MAX_COLS - 1) / MAX_COLS;

   itemsW = nCols * CARD_W + (nCols - 1) * CARD_GAP;
   itemsH = nRows * CARD_H + (nRows - 1) * CARD_GAP;

   totalW = itemsW + 2 * PANEL_PAD;
   totalH = itemsH + 2 * PANEL_PAD + HINT_HEIGHT;

   ResizeAndCenter(switchdialog, totalW, totalH);
}


BOOL ProcessHotKey(VOID)
{
   if (!isOpen)
   {
      windowCount = 0;
      EnumWindows(EnumWindowsProc, 0);

      if (windowCount == 0)
         return FALSE;

      if (windowCount == 1)
      {
         SwitchToThisWindow(windowList[0], TRUE);
         return FALSE;
      }

      if (!CreateSwitcherWindow(User32Instance))
         return FALSE;

      selectedWindow = 1;

      TRACE("[ATbot] HotKey Received. Opening window.\n");
      ShowWindowAsync(switchdialog, SW_SHOWNORMAL);
      SwitchToThisWindow(switchdialog, TRUE);
      isOpen = TRUE;
   }
   else
   {
      TRACE("[ATbot] HotKey Received  Rotating.\n");
      selectedWindow = (selectedWindow + 1)%windowCount;
      InvalidateRect(switchdialog, NULL, TRUE);
   }
   return TRUE;
}

void RotateTasks(BOOL bShift)
{
    HWND hwndFirst, hwndLast;
    DWORD Size;

    if (windowCount < 2 || !Esc)
        return;

    hwndFirst = windowList[0];
    hwndLast = windowList[windowCount - 1];

    if (bShift)
    {
        SetWindowPos(hwndLast, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE |
                     SWP_NOOWNERZORDER | SWP_NOREPOSITION | SWP_ASYNCWINDOWPOS);

        SwitchToThisWindow(hwndLast, TRUE);

        Size = (windowCount - 1) * sizeof(HWND);
        MoveMemory(&windowList[1], &windowList[0], Size);
        windowList[0] = hwndLast;
    }
    else
    {
        SetWindowPos(hwndFirst, hwndLast, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE |
                     SWP_NOOWNERZORDER | SWP_NOREPOSITION | SWP_ASYNCWINDOWPOS);

        SwitchToThisWindow(windowList[1], TRUE);

        Size = (windowCount - 1) * sizeof(HWND);
        MoveMemory(&windowList[0], &windowList[1], Size);
        windowList[windowCount - 1] = hwndFirst;
    }
}

static void MoveLeft(void)
{
    selectedWindow = selectedWindow - 1;
    if (selectedWindow < 0)
        selectedWindow = windowCount - 1;
    InvalidateRect(switchdialog, NULL, TRUE);
}

static void MoveRight(void)
{
    selectedWindow = (selectedWindow + 1) % windowCount;
    InvalidateRect(switchdialog, NULL, TRUE);
}

static void MoveUp(void)
{
    INT iRow = selectedWindow / nCols;
    INT iCol = selectedWindow % nCols;

    --iRow;
    if (iRow < 0)
        iRow = nRows - 1;

    selectedWindow = iRow * nCols + iCol;
    if (selectedWindow >= windowCount)
        selectedWindow = windowCount - 1;
    InvalidateRect(switchdialog, NULL, TRUE);
}

static void MoveDown(void)
{
    INT iRow = selectedWindow / nCols;
    INT iCol = selectedWindow % nCols;

    ++iRow;
    if (iRow >= nRows)
        iRow = 0;

    selectedWindow = iRow * nCols + iCol;
    if (selectedWindow >= windowCount)
        selectedWindow = windowCount - 1;
    InvalidateRect(switchdialog, NULL, TRUE);
}

VOID
DestroyAppWindows(VOID)
{
    // for every item of the icon list:
    INT i;
    for (i = 0; i < windowCount; ++i)
    {
        // destroy the icon
        DestroyIcon(iconList[i]);
        iconList[i] = NULL;
    }
}

LRESULT WINAPI DoAppSwitch( WPARAM wParam, LPARAM lParam )
{
   HWND hwndActive;
   MSG msg;

   // FIXME: Is loading timing OK?
   LoadCoolSwitchSettings();

   if (!CoolSwitch)
      return 0;

   // Already in the loop.
   if (switchdialog || Esc) return 0;

   if (lParam == VK_ESCAPE)
   {
      Esc = TRUE;

      windowCount = 0;
      EnumWindows(EnumWindowsProc, 0);

      if (windowCount < 2)
          return 0;

      RotateTasks(GetAsyncKeyState(VK_SHIFT) < 0);

      hwndActive = GetActiveWindow();

      if (hwndActive == NULL)
      {
          Esc = FALSE;
          return 0;
      }
   }

   // Capture current active window.
   hwndActive = GetActiveWindow();
   if (hwndActive)
       SetCapture(hwndActive);

   switch (lParam)
   {
      case VK_TAB:
         if (!GetDialogFont() || !ProcessHotKey())
             goto Exit;
         break;

      case VK_ESCAPE:
         break;

      default:
         goto Exit;
   }

   if (!hwndActive)
       goto Exit;

   // Main message loop:
   while (1)
   {
      for (;;)
      {
         if (PeekMessageW( &msg, 0, 0, 0, PM_NOREMOVE ))
         {
             if (!CallMsgFilterW( &msg, MSGF_NEXTWINDOW )) break;
             /* remove the message from the queue */
             PeekMessageW( &msg, 0, msg.message, msg.message, PM_REMOVE );
         }
         else
             WaitMessage();
      }

      switch (msg.message)
      {
        case WM_KEYUP:
        {
          PeekMessageW( &msg, 0, msg.message, msg.message, PM_REMOVE );
          if (msg.wParam == VK_MENU)
          {
             CompleteSwitch(TRUE);
          }
          else if (msg.wParam == VK_RETURN)
          {
             CompleteSwitch(TRUE);
          }
          else if (msg.wParam == VK_ESCAPE)
          {
             TRACE("DoAppSwitch VK_ESCAPE 2\n");
             CompleteSwitch(FALSE);
          }
          goto Exit; //break;
        }

        case WM_SYSKEYDOWN:
        {
          PeekMessageW( &msg, 0, msg.message, msg.message, PM_REMOVE );
          if (HIWORD(msg.lParam) & KF_ALTDOWN)
          {
             if ( msg.wParam == VK_TAB )
             {
                if (Esc) break;
                if (GetKeyState(VK_SHIFT) < 0)
                {
                    MoveLeft();
                }
                else
                {
                    MoveRight();
                }
             }
             else if ( msg.wParam == VK_ESCAPE )
             {
                if (!Esc) break;
                RotateTasks(GetKeyState(VK_SHIFT) < 0);
             }
             else if ( msg.wParam == VK_LEFT )
             {
                MoveLeft();
             }
             else if ( msg.wParam == VK_RIGHT )
             {
                MoveRight();
             }
             else if ( msg.wParam == VK_UP )
             {
                MoveUp();
             }
             else if ( msg.wParam == VK_DOWN )
             {
                MoveDown();
             }
          }
          break;
        }

        case WM_LBUTTONUP:
          PeekMessageW( &msg, 0, msg.message, msg.message, PM_REMOVE );
          ProcessMouseMessage(msg.message, msg.lParam);
          goto Exit;

        default:
          if (PeekMessageW( &msg, 0, msg.message, msg.message, PM_REMOVE ))
          {
             TranslateMessage(&msg);
             DispatchMessageW(&msg);
          }
          break;
      }
   }
Exit:
   ReleaseCapture();
   if (switchdialog) DestroyWindow(switchdialog);
   if (Esc) DestroyAppWindows();
   switchdialog = NULL;
   selectedWindow = 0;
   windowCount = 0;
   Esc = FALSE;
   return 0;
}

//
// Switch System Class Window Proc.
//
LRESULT WINAPI SwitchWndProc_common(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, BOOL unicode )
{
   PWND pWnd;
   PALTTABINFO ati;
   pWnd = ValidateHwnd(hWnd);
   if (pWnd)
   {
      if (!pWnd->fnid)
      {
         NtUserSetWindowFNID(hWnd, FNID_SWITCH);
      }
   }

   switch (uMsg)
   {
      case WM_NCCREATE:
         if (!(ati = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ati))))
            return 0;
         SetWindowLongPtrW( hWnd, 0, (LONG_PTR)ati );
         return TRUE;

      case WM_SHOWWINDOW:
         if (wParam)
         {
            PrepareWindow();
            ati = (PALTTABINFO)GetWindowLongPtrW(hWnd, 0);
            ati->cbSize = sizeof(ALTTABINFO);
            ati->cItems = nItems;
            ati->cColumns = nCols;
            ati->cRows = nRows;
            if (nCols)
            {
               ati->iColFocus = (selectedWindow - nShift) % nCols;
               ati->iRowFocus = (selectedWindow - nShift) / nCols;
            }
            else
            {
               ati->iColFocus = 0;
               ati->iRowFocus = 0;
            }
            ati->cxItem = CARD_W + CARD_GAP;
            ati->cyItem = CARD_H + CARD_GAP;
            ati->ptStart = ptStart;
         }
         return 0;

      case WM_MOUSEMOVE:
         ProcessMouseMessage(uMsg, lParam);
         return 0;

      case WM_ACTIVATE:
         if (wParam == WA_INACTIVE)
         {
            CompleteSwitch(FALSE);
         }
         return 0;

      case WM_PAINT:
         OnPaint(hWnd);
         return 0;

      case WM_DESTROY:
         isOpen = FALSE;
         ati = (PALTTABINFO)GetWindowLongPtrW(hWnd, 0);
         HeapFree( GetProcessHeap(), 0, ati );
         SetWindowLongPtrW( hWnd, 0, 0 );
         DestroyAppWindows();
         NtUserSetWindowFNID(hWnd, FNID_DESTROY);
         return 0;
   }
   return DefWindowProcW(hWnd, uMsg, wParam, lParam);
}

LRESULT WINAPI SwitchWndProcA(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
   return SwitchWndProc_common(hWnd, uMsg, wParam, lParam, FALSE);
}

LRESULT WINAPI SwitchWndProcW(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
   return SwitchWndProc_common(hWnd, uMsg, wParam, lParam, TRUE);
}
