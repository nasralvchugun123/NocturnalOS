#define WIN32_NO_STATUS
#include <windows.h>
#include <string.h>
#define NTOS_MODE_USER
#include <ndk/ntndk.h>

#define MAX_LINES       4096
#define LINE_CHARS      240
#define READ_BYTES      0x10000

#define PANEL_X         12
#define PANEL_Y         12
#define PANEL_MIN_W     340
#define USER_MIN_W      220
#define USER_MIN_H      98
#define SCREEN_MARGIN   8
#define EDGE_GRIP       5
#define CORNER_GRIP     14
#define HEADER_H        42
#define BOTTOM_PAD      8
#define ROW_H           24
#define TEXT_X          10
#define CORNER          28
#define PILL_LEFT       9
#define PILL_TOP        11
#define PILL_W          81
#define PILL_H          25
#define PILL_RADIUS     24
#define BUTTON_RIGHT    7
#define BUTTON_TOP      12
#define BUTTON_W        56
#define BUTTON_H        23
#define BUTTON_RADIUS   18
#define COMPACT_W       (PILL_LEFT + PILL_W + 8 + BUTTON_W + BUTTON_RIGHT)
#define GUTTER          18
#define THUMB_MIN_H     26
#define WHEEL_ROWS      3

#define TIMER_POLL      1
#define TIMER_ANIM      2
#define POLL_MS         100
#define ANIM_MS         16

#define COLOR_TINT      RGB(13, 33, 53)
#define TINT_ALPHA      205
#define COLOR_PILL      RGB(0, 0, 0)
#define COLOR_TEXT      RGB(232, 240, 248)
#define COLOR_WARN      RGB(255, 205, 110)
#define COLOR_ERROR     RGB(255, 125, 125)
#define COLOR_TRACK     RGB(32, 56, 80)
#define COLOR_THUMB     RGB(112, 196, 255)
#define COLOR_THUMB_HOT RGB(170, 224, 255)

typedef enum
{
    KIND_INFO,
    KIND_WARN,
    KIND_ERROR
} LINE_KIND;

typedef struct
{
    LINE_KIND Kind;
    int Length;
    char Text[LINE_CHARS];
} LOG_LINE;

static LOG_LINE gLines[MAX_LINES];
static int gFirstLine, gLineCount;

static HWND gWindow;
static HFONT gFont, gBoldFont, gButtonFont;
static HDC gMeasureDc;
static ULONGLONG gCursor;
static BOOL gAccessDenied;
static UCHAR gReadBuffer[READ_BYTES];

/* Line assembly, may span several reads */
static char gPartial[LINE_CHARS];
static int gPartialLength;
static int gStampDigits;
static DWORD gStampMs;
static BOOL gHaveStamp;

static int gWidth = PANEL_MIN_W, gHeight = HEADER_H;
static int gTargetWidth = PANEL_MIN_W, gTargetHeight = HEADER_H;
static int gMaxWidth, gMaxHeight, gWidestLine;
static int gScroll;
static BOOL gFollow = TRUE, gHidden, gAnimating;
static BOOL gDragging, gThumbHot, gButtonHot, gTracking;
static int gDragOffset;
static BOOL gUserSized, gResizeX, gResizeY;
static int gUserWidth, gUserHeight, gResizeOffsetX, gResizeOffsetY;

static const LOG_LINE *LineAt(int Index)
{
    return &gLines[(gFirstLine + Index) % MAX_LINES];
}

static int ViewHeight(void)
{
    int View = gHeight - HEADER_H - BOTTOM_PAD;
    return View > 0 ? View : 0;
}

static int MaxScroll(void)
{
    int Extra = gLineCount * ROW_H - ViewHeight();
    return Extra > 0 ? Extra : 0;
}

static void ClampScroll(void)
{
    int Max = MaxScroll();

    if (gFollow || gScroll > Max)
        gScroll = Max;
    if (gScroll < 0)
        gScroll = 0;
}

static BOOL ThumbRect(RECT *Rect)
{
    int View = ViewHeight();
    int Max = MaxScroll();
    int Height;

    if (Max <= 0 || gHidden || View < THUMB_MIN_H)
        return FALSE;

    Height = View * View / (gLineCount * ROW_H);
    if (Height < THUMB_MIN_H)
        Height = THUMB_MIN_H;

    Rect->left = gWidth - GUTTER + 5;
    Rect->right = gWidth - 6;
    Rect->top = HEADER_H + (View - Height) * gScroll / Max;
    Rect->bottom = Rect->top + Height;
    return TRUE;
}

static void ButtonRect(RECT *Rect)
{
    Rect->right = gWidth - BUTTON_RIGHT;
    Rect->left = Rect->right - BUTTON_W;
    Rect->top = BUTTON_TOP;
    Rect->bottom = BUTTON_TOP + BUTTON_H;
}

/* Fully collapsed: only the two pills stay on screen */
static BOOL PillsOnly(void)
{
    return gHidden && gWidth == gTargetWidth && gHeight == gTargetHeight;
}

static HRGN MakeRegion(void)
{
    RECT Button;
    HRGN Region, ButtonRegion;

    if (!PillsOnly())
        return CreateRoundRectRgn(0, 0, gWidth + 1, gHeight + 1, CORNER, CORNER);

    ButtonRect(&Button);
    Region = CreateRoundRectRgn(PILL_LEFT, PILL_TOP,
                                PILL_LEFT + PILL_W + 1, PILL_TOP + PILL_H + 1,
                                PILL_RADIUS, PILL_RADIUS);
    ButtonRegion = CreateRoundRectRgn(Button.left, Button.top,
                                      Button.right + 1, Button.bottom + 1,
                                      BUTTON_RADIUS, BUTTON_RADIUS);
    CombineRgn(Region, Region, ButtonRegion, RGN_OR);
    DeleteObject(ButtonRegion);
    return Region;
}

static void ApplyGeometry(void)
{
    /* Both calls must redraw, or the area we uncover keeps our old pixels */
    SetWindowPos(gWindow, NULL, 0, 0, gWidth, gHeight,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowRgn(gWindow, MakeRegion(), TRUE);
    ClampScroll();
    InvalidateRect(gWindow, NULL, FALSE);
}

static void UpdateTargets(void)
{
    int Rows = gLineCount > 0 ? gLineCount : 1;

    gTargetWidth = COMPACT_W;
    gTargetHeight = HEADER_H;

    if (!gHidden && gUserSized)
    {
        gTargetWidth = gUserWidth;
        gTargetHeight = gUserHeight;
    }
    else if (!gHidden)
    {
        gTargetWidth = TEXT_X + gWidestLine + GUTTER + 6;
        gTargetHeight = HEADER_H + BOTTOM_PAD +
                        (Rows > gMaxHeight / ROW_H ? gMaxHeight / ROW_H : Rows) * ROW_H;
        if (gTargetWidth < PANEL_MIN_W)
            gTargetWidth = PANEL_MIN_W;
        if (gTargetWidth > gMaxWidth)
            gTargetWidth = gMaxWidth;
    }

    if ((gTargetWidth != gWidth || gTargetHeight != gHeight) && !gAnimating)
    {
        gAnimating = TRUE;
        SetTimer(gWindow, TIMER_ANIM, ANIM_MS, NULL);
    }
}

static int Ease(int Current, int Target)
{
    int Delta = Target - Current;
    int Step = Delta / 4;

    if (Delta == 0)
        return Current;
    if (Step == 0)
        Step = Delta > 0 ? 1 : -1;
    return Current + Step;
}

static void AnimateFrame(void)
{
    gWidth = Ease(gWidth, gTargetWidth);
    gHeight = Ease(gHeight, gTargetHeight);
    ApplyGeometry();

    if (gWidth == gTargetWidth && gHeight == gTargetHeight)
    {
        KillTimer(gWindow, TIMER_ANIM);
        gAnimating = FALSE;
    }
}

static LINE_KIND ClassifyLine(const char *Text)
{
    char Lower[LINE_CHARS];

    lstrcpynA(Lower, Text, LINE_CHARS);
    CharLowerA(Lower);

    if (strstr(Lower, "err:") || strstr(Lower, "error") || strstr(Lower, "fail") ||
        strstr(Lower, "assert") || strstr(Lower, "timed out"))
        return KIND_ERROR;
    if (strstr(Lower, "warn") || strstr(Lower, "fixme"))
        return KIND_WARN;
    return KIND_INFO;
}

static void FormatStamp(DWORD UptimeMs, SYSTEMTIME *Stamp)
{
    SYSTEMTIME Now;
    FILETIME File;
    ULARGE_INTEGER Value;

    GetLocalTime(&Now);
    SystemTimeToFileTime(&Now, &File);
    Value.LowPart = File.dwLowDateTime;
    Value.HighPart = File.dwHighDateTime;
    Value.QuadPart -= (ULONGLONG)(GetTickCount() - UptimeMs) * 10000;
    File.dwLowDateTime = Value.LowPart;
    File.dwHighDateTime = Value.HighPart;
    FileTimeToSystemTime(&File, Stamp);
}

static void AddLine(DWORD UptimeMs, const char *Text)
{
    static const char *KindNames[] = { "INFO", "WARN", "ERROR" };
    LOG_LINE *Line;
    SYSTEMTIME Stamp;
    SIZE Extent;

    if (gLineCount == MAX_LINES)
    {
        gFirstLine = (gFirstLine + 1) % MAX_LINES;
        gLineCount--;
        if (!gFollow)
            gScroll -= ROW_H;
    }

    Line = &gLines[(gFirstLine + gLineCount) % MAX_LINES];
    gLineCount++;

    FormatStamp(UptimeMs, &Stamp);
    Line->Kind = ClassifyLine(Text);
    wsprintfA(Line->Text, "%02u:%02u:%02u.%03u [%s] ",
              Stamp.wHour, Stamp.wMinute, Stamp.wSecond, Stamp.wMilliseconds,
              KindNames[Line->Kind]);
    Line->Length = lstrlenA(Line->Text);
    lstrcpynA(Line->Text + Line->Length, Text, LINE_CHARS - Line->Length);
    Line->Length = lstrlenA(Line->Text);

    if (GetTextExtentPoint32A(gMeasureDc, Line->Text, Line->Length, &Extent) &&
        Extent.cx > gWidestLine)
    {
        gWidestLine = Extent.cx;
    }
}

static void FlushPartial(void)
{
    gPartial[gPartialLength] = '\0';
    if (gPartialLength > 0)
        AddLine(gStampMs, gPartial);
    gPartialLength = 0;
    gHaveStamp = FALSE;
}

static void FeedBytes(const char *Data, ULONG Length)
{
    ULONG i;

    for (i = 0; i < Length; i++)
    {
        char Current = Data[i];

        if (Current == 0x01)
        {
            FlushPartial();
            gStampDigits = 8;
            gStampMs = 0;
            continue;
        }

        if (gStampDigits > 0)
        {
            gStampMs = (gStampMs << 4) |
                       (DWORD)(Current >= 'A' ? Current - 'A' + 10 : Current - '0');
            gHaveStamp = (--gStampDigits == 0);
            continue;
        }

        if (Current == '\n')
            FlushPartial();
        else if (gHaveStamp && gPartialLength < LINE_CHARS - 1)
            gPartial[gPartialLength++] = Current;
    }
}

static BOOL ReadRing(void)
{
    PSYSDBG_LOG_RING Ring = (PSYSDBG_LOG_RING)gReadBuffer;
    BOOL Changed = FALSE;
    ULONG Returned;
    NTSTATUS Status;

    do
    {
        Status = NtSystemDebugControl(SysDbgReadLogRing,
                                      &gCursor, sizeof(gCursor),
                                      Ring, sizeof(gReadBuffer), &Returned);
        if (Status < 0)
        {
            if (!gAccessDenied)
            {
                gAccessDenied = TRUE;
                AddLine(GetTickCount(), "error: kernel log unavailable (SeDebugPrivilege required)");
                Changed = TRUE;
            }
            return Changed;
        }

        gCursor = Ring->NextCursor;
        if (Ring->Length)
        {
            int Before = gLineCount;
            FeedBytes(Ring->Data, Ring->Length);
            Changed = Changed || gLineCount != Before || gLineCount == MAX_LINES;
        }
    } while (Ring->Length == sizeof(gReadBuffer) - FIELD_OFFSET(SYSDBG_LOG_RING, Data));

    return Changed;
}

static void Poll(void)
{
    if (ReadRing())
    {
        UpdateTargets();
        ClampScroll();
        if (!gHidden)
            InvalidateRect(gWindow, NULL, FALSE);
    }
}

static void FillRound(HDC Dc, const RECT *Rect, int Radius, COLORREF Color)
{
    HBRUSH Brush = CreateSolidBrush(Color);
    HGDIOBJ OldBrush = SelectObject(Dc, Brush);
    HGDIOBJ OldPen = SelectObject(Dc, GetStockObject(NULL_PEN));

    RoundRect(Dc, Rect->left, Rect->top, Rect->right + 1, Rect->bottom + 1, Radius, Radius);
    SelectObject(Dc, OldPen);
    SelectObject(Dc, OldBrush);
    DeleteObject(Brush);
}

static void DrawBackdrop(HDC Dc)
{
    BLENDFUNCTION Blend = { AC_SRC_OVER, 0, TINT_ALPHA, 0 };
    RECT Window;
    HDC TintDc = CreateCompatibleDC(Dc);
    HBITMAP Tint = CreateCompatibleBitmap(Dc, 1, 1);
    HGDIOBJ OldTint = SelectObject(TintDc, Tint);

    /* Layered windows are not composited here, so draw the wallpaper ourselves */
    GetWindowRect(gWindow, &Window);
    SetViewportOrgEx(Dc, -Window.left, -Window.top, NULL);
    PaintDesktop(Dc);
    SetViewportOrgEx(Dc, 0, 0, NULL);

    SetPixelV(TintDc, 0, 0, COLOR_TINT);
    GdiAlphaBlend(Dc, 0, 0, gWidth, gHeight, TintDc, 0, 0, 1, 1, Blend);

    SelectObject(TintDc, OldTint);
    DeleteObject(Tint);
    DeleteDC(TintDc);
}

static void DrawHeader(HDC Dc)
{
    static const RECT Pill = { PILL_LEFT, PILL_TOP, PILL_LEFT + PILL_W, PILL_TOP + PILL_H };
    RECT Rect;
    const WCHAR *Label = gHidden ? L"+ SHOW" : L"\x2013 HIDE";

    SetTextColor(Dc, RGB(255, 255, 255));

    SelectObject(Dc, gBoldFont);
    FillRound(Dc, &Pill, PILL_RADIUS, COLOR_PILL);
    Rect = Pill;
    DrawTextA(Dc, "LOG:ALL", -1, &Rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(Dc, gButtonFont);
    ButtonRect(&Rect);
    FillRound(Dc, &Rect, BUTTON_RADIUS, gButtonHot ? RGB(32, 56, 80) : COLOR_PILL);
    DrawTextW(Dc, Label, -1, &Rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

static void DrawLines(HDC Dc)
{
    static const COLORREF Colors[] = { COLOR_TEXT, COLOR_WARN, COLOR_ERROR };
    int View = ViewHeight();
    int Row, Y;
    HRGN Clip;
    RECT Thumb, Track;

    if (View <= 0)
        return;

    Clip = CreateRectRgn(0, HEADER_H, gWidth, HEADER_H + View);
    SelectClipRgn(Dc, Clip);
    SelectObject(Dc, gFont);

    if (gLineCount == 0)
    {
        RECT Text = { TEXT_X, HEADER_H, gWidth - GUTTER, HEADER_H + ROW_H };
        SetTextColor(Dc, COLOR_TEXT);
        DrawTextA(Dc, "Waiting for logs...", -1, &Text, DT_SINGLELINE | DT_VCENTER);
    }

    Row = gScroll / ROW_H;
    Y = HEADER_H - gScroll % ROW_H;
    for (; Row < gLineCount && Y < HEADER_H + View; Row++, Y += ROW_H)
    {
        const LOG_LINE *Line = LineAt(Row);
        RECT Text = { TEXT_X, Y, gWidth - GUTTER, Y + ROW_H };

        SetTextColor(Dc, Colors[Line->Kind]);
        DrawTextA(Dc, Line->Text, Line->Length, &Text,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    SelectClipRgn(Dc, NULL);
    DeleteObject(Clip);

    if (ThumbRect(&Thumb))
    {
        Track.left = Thumb.left;
        Track.right = Thumb.right;
        Track.top = HEADER_H;
        Track.bottom = HEADER_H + View;
        FillRound(Dc, &Track, 7, COLOR_TRACK);
        FillRound(Dc, &Thumb, 7, (gThumbHot || gDragging) ? COLOR_THUMB_HOT : COLOR_THUMB);
    }
}

static void Paint(void)
{
    PAINTSTRUCT Ps;
    HDC WindowDc = BeginPaint(gWindow, &Ps);
    HDC Dc = CreateCompatibleDC(WindowDc);
    HBITMAP Bitmap = CreateCompatibleBitmap(WindowDc, gWidth, gHeight);
    HGDIOBJ OldBitmap = SelectObject(Dc, Bitmap);
    HGDIOBJ OldFont = SelectObject(Dc, gFont);
    HGDIOBJ OldBrush, OldPen;
    HPEN Border = CreatePen(PS_SOLID, 2, RGB(0, 0, 0));

    if (PillsOnly())
        PatBlt(Dc, 0, 0, gWidth, gHeight, BLACKNESS);
    else
        DrawBackdrop(Dc);

    SetBkMode(Dc, TRANSPARENT);
    DrawHeader(Dc);
    if (!gHidden)
        DrawLines(Dc);

    if (!PillsOnly())
    {
        OldBrush = SelectObject(Dc, GetStockObject(NULL_BRUSH));
        OldPen = SelectObject(Dc, Border);
        RoundRect(Dc, 1, 1, gWidth, gHeight, CORNER, CORNER);
        SelectObject(Dc, OldPen);
        SelectObject(Dc, OldBrush);
    }

    BitBlt(WindowDc, 0, 0, gWidth, gHeight, Dc, 0, 0, SRCCOPY);

    DeleteObject(Border);
    SelectObject(Dc, OldFont);
    SelectObject(Dc, OldBitmap);
    DeleteObject(Bitmap);
    DeleteDC(Dc);
    EndPaint(gWindow, &Ps);
}

static void ScrollTo(int Value)
{
    int Max = MaxScroll();

    if (Value < 0)
        Value = 0;
    if (Value > Max)
        Value = Max;

    gScroll = Value;
    gFollow = (Value == Max);
    InvalidateRect(gWindow, NULL, FALSE);
}

static void DragThumb(int MouseY)
{
    RECT Thumb;
    int Span;

    if (!ThumbRect(&Thumb))
        return;

    Span = ViewHeight() - (Thumb.bottom - Thumb.top);
    if (Span > 0)
        ScrollTo((MouseY - HEADER_H - gDragOffset) * MaxScroll() / Span);
}

static void ResizeZone(POINT Point, BOOL *X, BOOL *Y)
{
    *X = *Y = FALSE;
    if (gHidden)
        return;

    if (Point.x >= gWidth - CORNER_GRIP && Point.y >= gHeight - CORNER_GRIP)
    {
        *X = *Y = TRUE;
        return;
    }
    *X = Point.x >= gWidth - EDGE_GRIP;
    *Y = Point.y >= gHeight - EDGE_GRIP;
}

static void SetResizeCursor(BOOL X, BOOL Y)
{
    SetCursor(LoadCursorW(NULL, (LPCWSTR)((X && Y) ? IDC_SIZENWSE : (X ? IDC_SIZEWE : IDC_SIZENS))));
}

static int ClampSize(int Value, int Min, int Max)
{
    if (Value > Max)
        Value = Max;
    return Value < Min ? Min : Value;
}

static void StopAnimation(void)
{
    if (gAnimating)
    {
        KillTimer(gWindow, TIMER_ANIM);
        gAnimating = FALSE;
    }
}

static void ResizeTo(POINT Point)
{
    if (gResizeX)
        gUserWidth = ClampSize(Point.x + gResizeOffsetX, USER_MIN_W,
                               GetSystemMetrics(SM_CXSCREEN) - PANEL_X - SCREEN_MARGIN);
    if (gResizeY)
        gUserHeight = ClampSize(Point.y + gResizeOffsetY, USER_MIN_H,
                                GetSystemMetrics(SM_CYSCREEN) - PANEL_Y - SCREEN_MARGIN);

    gWidth = gTargetWidth = gUserWidth;
    gHeight = gTargetHeight = gUserHeight;
    ApplyGeometry();
}

static void OnMouseMove(POINT Point)
{
    RECT Rect;
    BOOL ButtonHot, ThumbHot = FALSE;

    if (gResizeX || gResizeY)
    {
        ResizeTo(Point);
        return;
    }

    if (!gTracking)
    {
        TRACKMOUSEEVENT Track = { sizeof(Track), TME_LEAVE, gWindow, 0 };
        gTracking = TrackMouseEvent(&Track);
    }

    if (gDragging)
    {
        DragThumb(Point.y);
        return;
    }

    ButtonRect(&Rect);
    ButtonHot = PtInRect(&Rect, Point);
    if (ThumbRect(&Rect))
    {
        InflateRect(&Rect, 4, 0);
        ThumbHot = PtInRect(&Rect, Point);
    }

    if (ButtonHot != gButtonHot || ThumbHot != gThumbHot)
    {
        gButtonHot = ButtonHot;
        gThumbHot = ThumbHot;
        InvalidateRect(gWindow, NULL, FALSE);
    }
}

static void OnMouseDown(POINT Point)
{
    RECT Rect;

    ButtonRect(&Rect);
    if (PtInRect(&Rect, Point))
    {
        gHidden = !gHidden;
        UpdateTargets();
        InvalidateRect(gWindow, NULL, FALSE);
        return;
    }

    ResizeZone(Point, &gResizeX, &gResizeY);
    if (gResizeX || gResizeY)
    {
        StopAnimation();
        gUserSized = TRUE;
        gUserWidth = gWidth;
        gUserHeight = gHeight;
        gResizeOffsetX = gWidth - Point.x;
        gResizeOffsetY = gHeight - Point.y;
        SetCapture(gWindow);
        SetResizeCursor(gResizeX, gResizeY);
        return;
    }

    if (ThumbRect(&Rect) && Point.x >= Rect.left - 4)
    {
        if (Point.y >= Rect.top && Point.y < Rect.bottom)
            gDragOffset = Point.y - Rect.top;
        else
            gDragOffset = (Rect.bottom - Rect.top) / 2;

        gDragging = TRUE;
        SetCapture(gWindow);
        DragThumb(Point.y);
    }
}

static LRESULT CALLBACK WindowProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
{
    POINT Point;

    Point.x = (short)LOWORD(LParam);
    Point.y = (short)HIWORD(LParam);

    switch (Message)
    {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            Paint();
            return 0;

        case WM_TIMER:
            if (WParam == TIMER_POLL)
                Poll();
            else if (WParam == TIMER_ANIM)
                AnimateFrame();
            return 0;

        case WM_MOUSEMOVE:
            OnMouseMove(Point);
            return 0;

        case WM_MOUSELEAVE:
            gTracking = FALSE;
            gButtonHot = gThumbHot = FALSE;
            InvalidateRect(Window, NULL, FALSE);
            return 0;

        case WM_LBUTTONDOWN:
            OnMouseDown(Point);
            return 0;

        case WM_LBUTTONUP:
            if (gDragging || gResizeX || gResizeY)
            {
                gDragging = gResizeX = gResizeY = FALSE;
                ReleaseCapture();
                InvalidateRect(Window, NULL, FALSE);
            }
            return 0;

        case WM_CAPTURECHANGED:
            gDragging = gResizeX = gResizeY = FALSE;
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(LParam) == HTCLIENT)
            {
                BOOL X, Y;

                GetCursorPos(&Point);
                ScreenToClient(Window, &Point);
                ResizeZone(Point, &X, &Y);
                if (X || Y)
                {
                    SetResizeCursor(X, Y);
                    return TRUE;
                }
            }
            break;

        case WM_MOUSEWHEEL:
            if (!gHidden)
                ScrollTo(gScroll - (short)HIWORD(WParam) * WHEEL_ROWS * ROW_H / WHEEL_DELTA);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(Window, Message, WParam, LParam);
}

static void EnableDebugPrivilege(void)
{
    HANDLE Token;
    TOKEN_PRIVILEGES Privileges;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &Token))
        return;

    Privileges.PrivilegeCount = 1;
    Privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(NULL, L"SeDebugPrivilege", &Privileges.Privileges[0].Luid))
        AdjustTokenPrivileges(Token, FALSE, &Privileges, 0, NULL, NULL);
    CloseHandle(Token);
}

static HFONT MakeFont(int Height, int Weight)
{
    return CreateFontW(-Height, 0, 0, 0, Weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Tahoma");
}

int WINAPI wWinMain(HINSTANCE Instance, HINSTANCE Previous, PWSTR CommandLine, int ShowCommand)
{
    WNDCLASSW Class = { 0 };
    MSG Message;
    int ScreenWidth = GetSystemMetrics(SM_CXSCREEN);
    int ScreenHeight = GetSystemMetrics(SM_CYSCREEN);

    UNREFERENCED_PARAMETER(Previous);
    UNREFERENCED_PARAMETER(CommandLine);
    UNREFERENCED_PARAMETER(ShowCommand);

    EnableDebugPrivilege();

    gMaxWidth = ScreenWidth * 40 / 100;
    gMaxHeight = ScreenHeight * 30 / 100;
    if (gMaxWidth < PANEL_MIN_W)
        gMaxWidth = PANEL_MIN_W;

    gFont = MakeFont(13, FW_NORMAL);
    gBoldFont = MakeFont(14, FW_BOLD);
    gButtonFont = MakeFont(12, FW_BOLD);
    gMeasureDc = CreateCompatibleDC(NULL);
    SelectObject(gMeasureDc, gFont);

    Class.lpfnWndProc = WindowProc;
    Class.hInstance = Instance;
    Class.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    Class.lpszClassName = L"NocturnalLogPanel";
    if (!RegisterClassW(&Class))
        return 1;

    gWindow = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                              Class.lpszClassName, L"NocturnalOS log panel", WS_POPUP,
                              PANEL_X, PANEL_Y, gWidth, gHeight,
                              NULL, NULL, Instance, NULL);
    if (!gWindow)
        return 2;

    ApplyGeometry();
    ShowWindow(gWindow, SW_SHOWNOACTIVATE);
    SetTimer(gWindow, TIMER_POLL, POLL_MS, NULL);
    Poll();

    while (GetMessageW(&Message, NULL, 0, 0) > 0)
    {
        TranslateMessage(&Message);
        DispatchMessageW(&Message);
    }
    return (int)Message.wParam;
}
