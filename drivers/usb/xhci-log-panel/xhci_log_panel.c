#define UNICODE
#define _UNICODE
#define XHCI_DIAG_USER_MODE
#include <windows.h>
#include <stdio.h>
#include <xhci_diag_shared.h>

#define ID_FILTER_BASE 1000
#define FILTER_ALL 0
#define FILTER_ERRORS 1
#define FILTER_CONTROLLER 2
#define FILTER_HARDWARE 3
#define FILTER_PORT 4
#define FILTER_ENUMERATION 5
#define FILTER_COMMAND 6
#define FILTER_EVENT 7
#define FILTER_TRANSFER 8
#define FILTER_PNP 9
#define FILTER_MEMORY 10
#define PANEL_TIMER 1

static const WCHAR *FilterLabels[] =
{
    L"ALL", L"ERRORS", L"CTRL", L"HW", L"PORT", L"ENUM", L"CMD", L"EVENT", L"XFER", L"PNP", L"MEM"
};

static HWND gWindow;
static HWND gButtons[sizeof(FilterLabels) / sizeof(FilterLabels[0])];
static HANDLE gDevice = INVALID_HANDLE_VALUE;
static XHCI_DIAG_SNAPSHOT gSnapshot;
static HFONT gFont;
static ULONG gFilter = FILTER_ALL;
static BOOL gLinkOnline;
static DWORD gLastError;

static const char *CategoryName(ULONG Category)
{
    switch (Category)
    {
        case XHCI_DIAG_CAT_CONTROLLER: return "CTRL";
        case XHCI_DIAG_CAT_HARDWARE: return "HW";
        case XHCI_DIAG_CAT_PORT: return "PORT";
        case XHCI_DIAG_CAT_ENUMERATION: return "ENUM";
        case XHCI_DIAG_CAT_COMMAND: return "CMD";
        case XHCI_DIAG_CAT_EVENT: return "EVENT";
        case XHCI_DIAG_CAT_TRANSFER: return "XFER";
        case XHCI_DIAG_CAT_PNP: return "PNP";
        case XHCI_DIAG_CAT_MEMORY: return "MEM";
        default: return "OTHER";
    }
}

static const char *LevelName(ULONG Level)
{
    switch (Level)
    {
        case XHCI_DIAG_LEVEL_ERROR: return "ERROR";
        case XHCI_DIAG_LEVEL_INFO: return "INFO";
        default: return "TRACE";
    }
}

static const char *FilterName(ULONG Filter)
{
    switch (Filter)
    {
        case FILTER_ALL: return "ALL";
        case FILTER_ERRORS: return "ERRORS";
        case FILTER_CONTROLLER: return "CTRL";
        case FILTER_HARDWARE: return "HW";
        case FILTER_PORT: return "PORT";
        case FILTER_ENUMERATION: return "ENUM";
        case FILTER_COMMAND: return "CMD";
        case FILTER_EVENT: return "EVENT";
        case FILTER_TRANSFER: return "XFER";
        case FILTER_PNP: return "PNP";
        case FILTER_MEMORY: return "MEM";
        default: return "ALL";
    }
}

static BOOL PassesFilter(const XHCI_DIAG_RECORD *Record)
{
    if (gFilter == FILTER_ALL)
        return TRUE;
    if (gFilter == FILTER_ERRORS)
        return Record->Level == XHCI_DIAG_LEVEL_ERROR;

    switch (gFilter)
    {
        case FILTER_CONTROLLER: return Record->Category == XHCI_DIAG_CAT_CONTROLLER;
        case FILTER_HARDWARE: return Record->Category == XHCI_DIAG_CAT_HARDWARE;
        case FILTER_PORT: return Record->Category == XHCI_DIAG_CAT_PORT;
        case FILTER_ENUMERATION: return Record->Category == XHCI_DIAG_CAT_ENUMERATION;
        case FILTER_COMMAND: return Record->Category == XHCI_DIAG_CAT_COMMAND;
        case FILTER_EVENT: return Record->Category == XHCI_DIAG_CAT_EVENT;
        case FILTER_TRANSFER: return Record->Category == XHCI_DIAG_CAT_TRANSFER;
        case FILTER_PNP: return Record->Category == XHCI_DIAG_CAT_PNP;
        case FILTER_MEMORY: return Record->Category == XHCI_DIAG_CAT_MEMORY;
        default: return TRUE;
    }
}

static void CloseDiagnosticDevice(void)
{
    if (gDevice != INVALID_HANDLE_VALUE)
    {
        CloseHandle(gDevice);
        gDevice = INVALID_HANDLE_VALUE;
    }
}

static void PollDiagnosticDevice(void)
{
    DWORD BytesReturned = 0;

    if (gDevice == INVALID_HANDLE_VALUE)
    {
        gDevice = CreateFileW(XHCI_DIAG_USER_PATH,
                              GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL,
                              OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL,
                              NULL);
        if (gDevice == INVALID_HANDLE_VALUE)
        {
            gLinkOnline = FALSE;
            gLastError = GetLastError();
            InvalidateRect(gWindow, NULL, FALSE);
            return;
        }
    }

    ZeroMemory(&gSnapshot, sizeof(gSnapshot));
    if (!DeviceIoControl(gDevice,
                         XHCI_DIAG_IOCTL_GET_LOGS,
                         NULL,
                         0,
                         &gSnapshot,
                         sizeof(gSnapshot),
                         &BytesReturned,
                         NULL))
    {
        gLastError = GetLastError();
        gLinkOnline = FALSE;
        CloseDiagnosticDevice();
    }
    else
    {
        gLinkOnline = TRUE;
        gLastError = ERROR_SUCCESS;
    }

    InvalidateRect(gWindow, NULL, FALSE);
}

static void LayoutButtons(HWND Window)
{
    RECT Client;
    int Width;
    int Margin = 8;
    int Gap = 4;
    int Columns = 6;
    int ButtonWidth;
    int ButtonHeight = 25;
    int i;

    GetClientRect(Window, &Client);
    Width = Client.right - Client.left;
    ButtonWidth = (Width - Margin * 2 - Gap * (Columns - 1)) / Columns;

    for (i = 0; i < (int)(sizeof(gButtons) / sizeof(gButtons[0])); i++)
    {
        int Row = i / Columns;
        int Column = i % Columns;
        MoveWindow(gButtons[i],
                   Margin + Column * (ButtonWidth + Gap),
                   10 + Row * (ButtonHeight + Gap),
                   ButtonWidth,
                   ButtonHeight,
                   TRUE);
    }
}

static void PaintPanel(HWND Window)
{
    PAINTSTRUCT Paint;
    HDC Dc = BeginPaint(Window, &Paint);
    RECT Client;
    HBRUSH Background = CreateSolidBrush(RGB(12, 16, 22));
    HGDIOBJ OldFont;
    int Y;
    int RowHeight = 17;
    int FirstRow = 112;
    int MaxRows;
    int Matches = 0;
    int Start;
    int i;
    char StatusLine[160];

    GetClientRect(Window, &Client);
    FillRect(Dc, &Client, Background);
    DeleteObject(Background);
    OldFont = SelectObject(Dc, gFont);
    SetBkMode(Dc, TRANSPARENT);

    SetTextColor(Dc, RGB(100, 210, 255));
    TextOutA(Dc, 10, 72, "NOCTURNALOS / XHCI DIAGNOSTICS", 30);

    if (gLinkOnline)
        wsprintfA(StatusLine, "DIAG LINK: ONLINE   RECORDS: %lu   FILTER: %s", gSnapshot.Count, FilterName(gFilter));
    else
        wsprintfA(StatusLine, "DIAG LINK: OFFLINE   ERROR: %lu   RETRYING", gLastError);
    SetTextColor(Dc, gLinkOnline ? RGB(100, 230, 150) : RGB(255, 100, 100));
    TextOutA(Dc, 10, 91, StatusLine, lstrlenA(StatusLine));

    for (i = 0; i < (int)gSnapshot.Count && i < XHCI_DIAG_MAX_RECORDS; i++)
    {
        if (PassesFilter(&gSnapshot.Records[i]))
            Matches++;
    }

    MaxRows = (Client.bottom - FirstRow - 32) / RowHeight;
    if (MaxRows < 1)
        MaxRows = 1;
    Start = Matches > MaxRows ? Matches - MaxRows : 0;
    Y = FirstRow;
    Matches = 0;

    for (i = 0; i < (int)gSnapshot.Count && i < XHCI_DIAG_MAX_RECORDS; i++)
    {
        XHCI_DIAG_RECORD *Record = &gSnapshot.Records[i];
        char Row[512];

        if (!PassesFilter(Record))
            continue;
        if (Matches++ < Start)
            continue;
        if (Y + RowHeight > Client.bottom - 28)
            break;

        if (Record->Level == XHCI_DIAG_LEVEL_ERROR)
            SetTextColor(Dc, RGB(255, 105, 105));
        else if (Record->Level == XHCI_DIAG_LEVEL_INFO)
            SetTextColor(Dc, RGB(225, 225, 225));
        else
            SetTextColor(Dc, RGB(130, 150, 170));

        wsprintfA(Row, "[%08lu] %-5s %-5s %s",
                  Record->TickMs,
                  CategoryName(Record->Category),
                  LevelName(Record->Level),
                  Record->Text);
        TextOutA(Dc, 10, Y, Row, lstrlenA(Row));
        Y += RowHeight;
    }

    if (gSnapshot.Count == 0 && Y + RowHeight < Client.bottom)
    {
        const char *Message = gLinkOnline ? "Waiting for xHCI log entries..." : "Waiting for the xHCI driver diagnostic device...";
        SetTextColor(Dc, RGB(200, 200, 200));
        TextOutA(Dc, 10, Y, Message, lstrlenA(Message));
    }
    else if (Matches == 0 && Y + RowHeight < Client.bottom)
    {
        const char *Message = "No records match this filter.";
        SetTextColor(Dc, RGB(180, 180, 180));
        TextOutA(Dc, 10, Y, Message, lstrlenA(Message));
    }

    SetTextColor(Dc, RGB(120, 145, 165));
    {
        const char *Footer = "Newest events are retained; filters never stop capture.";
        TextOutA(Dc, 10, Client.bottom - 20, Footer, lstrlenA(Footer));
    }
    SelectObject(Dc, OldFont);
    EndPaint(Window, &Paint);
}

static LRESULT CALLBACK WindowProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    switch (Message)
    {
        case WM_CREATE:
        {
            int i;
            gWindow = Window;
            gFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
            for (i = 0; i < (int)(sizeof(gButtons) / sizeof(gButtons[0])); i++)
            {
                gButtons[i] = CreateWindowExW(0,
                                               L"BUTTON",
                                               FilterLabels[i],
                                               WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                               0, 0, 1, 1,
                                               Window,
                                               (HMENU)(INT_PTR)(ID_FILTER_BASE + i),
                                               GetModuleHandleW(NULL),
                                               NULL);
                if (gButtons[i] && gFont)
                    SendMessageW(gButtons[i], WM_SETFONT, (WPARAM)gFont, TRUE);
            }
            LayoutButtons(Window);
            SetTimer(Window, PANEL_TIMER, 500, NULL);
            PollDiagnosticDevice();
            return 0;
        }

        case WM_SIZE:
            LayoutButtons(Window);
            InvalidateRect(Window, NULL, FALSE);
            return 0;

        case WM_TIMER:
            if (WParam == PANEL_TIMER)
                PollDiagnosticDevice();
            return 0;

        case WM_COMMAND:
            if (LOWORD(WParam) >= ID_FILTER_BASE &&
                LOWORD(WParam) < ID_FILTER_BASE + (sizeof(gButtons) / sizeof(gButtons[0])))
            {
                gFilter = LOWORD(WParam) - ID_FILTER_BASE;
                InvalidateRect(Window, NULL, FALSE);
            }
            return 0;

        case WM_PAINT:
            PaintPanel(Window);
            return 0;

        case WM_DESTROY:
            KillTimer(Window, PANEL_TIMER);
            CloseDiagnosticDevice();
            if (gFont)
                DeleteObject(gFont);
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(Window, Message, WParam, LParam);
    }
}

int WINAPI wWinMain(HINSTANCE Instance, HINSTANCE Previous, PWSTR CommandLine, int ShowCommand)
{
    WNDCLASSW WindowClass;
    int ScreenWidth = GetSystemMetrics(SM_CXSCREEN);
    int ScreenHeight = GetSystemMetrics(SM_CYSCREEN);
    int PanelWidth = ScreenWidth * 46 / 100;
    int PanelHeight = ScreenHeight * 84 / 100;
    int X = ScreenWidth - PanelWidth - 8;
    int Y = ScreenHeight - PanelHeight - 8;
    MSG Message;

    UNREFERENCED_PARAMETER(Previous);
    UNREFERENCED_PARAMETER(CommandLine);
    UNREFERENCED_PARAMETER(ShowCommand);

    ZeroMemory(&WindowClass, sizeof(WindowClass));
    WindowClass.lpfnWndProc = WindowProc;
    WindowClass.hInstance = Instance;
    WindowClass.hCursor = LoadCursorW(NULL, IDC_ARROW);
    WindowClass.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    WindowClass.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    WindowClass.lpszClassName = L"NocturnalXhciDiagnosticPanel";
    if (!RegisterClassW(&WindowClass))
        return 1;

    if (X < 0)
        X = 0;
    if (Y < 0)
        Y = 0;
    gWindow = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                              WindowClass.lpszClassName,
                              L"NocturnalOS xHCI diagnostic panel",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
                              X, Y, PanelWidth, PanelHeight,
                              NULL, NULL, Instance, NULL);
    if (!gWindow)
        return 2;

    ShowWindow(gWindow, SW_SHOWNORMAL);
    UpdateWindow(gWindow);

    while (GetMessageW(&Message, NULL, 0, 0) > 0)
    {
        TranslateMessage(&Message);
        DispatchMessageW(&Message);
    }
    return (int)Message.wParam;
}
