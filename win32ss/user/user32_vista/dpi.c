/*
 * PROJECT:     ReactOS Kernel - Vista+ APIs
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     DPI functions for user32 and user32_vista.
 * COPYRIGHT:   Copyright 2024 Carl Bialorucki <cbialo2@outlook.com>
 */

#define WIN32_NO_STATUS
#define _INC_WINDOWS
#define COM_NO_WINDOWS_H
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>

HDC APIENTRY
NtUserGetDC(HWND hWnd);

#define NDEBUG
#include <debug.h>

/*
 * @stub
 */
UINT
WINAPI
GetDpiForSystem(VOID)
{
    HDC hDC;
    UINT Dpi;
    hDC = NtUserGetDC(NULL);
    Dpi = GetDeviceCaps(hDC, LOGPIXELSY);
    ReleaseDC(NULL, hDC);
    return Dpi;
}

/*
 * @stub
 */
UINT
WINAPI
GetDpiForWindow(
    _In_ HWND hWnd)
{
    UNIMPLEMENTED_ONCE;
    UNREFERENCED_PARAMETER(hWnd);
    return GetDpiForSystem();
}

/* Per-process awareness, set once. win32k does not scale yet, so this is state only. */
static volatile LONG ProcessDpiAwareness = -1;

static
BOOL
SetAwarenessOnce(DPI_AWARENESS Awareness)
{
    if (InterlockedCompareExchange(&ProcessDpiAwareness, Awareness, -1) != -1)
    {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return TRUE;
}

static
DPI_AWARENESS
GetAwareness(VOID)
{
    LONG Awareness = ProcessDpiAwareness;
    return Awareness < 0 ? DPI_AWARENESS_UNAWARE : (DPI_AWARENESS)Awareness;
}

/*
 * @implemented
 */
BOOL
WINAPI
IsProcessDPIAware(VOID)
{
    return GetAwareness() != DPI_AWARENESS_UNAWARE;
}

/*
 * @implemented
 */
BOOL
WINAPI
SetProcessDPIAware(VOID)
{
    InterlockedCompareExchange(&ProcessDpiAwareness, DPI_AWARENESS_SYSTEM_AWARE, -1);
    return TRUE;
}

/*
 * @implemented
 */
BOOL
WINAPI
SetProcessDpiAwarenessContext(
    _In_ DPI_AWARENESS_CONTEXT context)
{
    DPI_AWARENESS Awareness;

    switch ((LONG_PTR)context)
    {
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_UNAWARE:
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED:
            Awareness = DPI_AWARENESS_UNAWARE;
            break;
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_SYSTEM_AWARE:
            Awareness = DPI_AWARENESS_SYSTEM_AWARE;
            break;
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE:
        case (LONG_PTR)DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2:
            Awareness = DPI_AWARENESS_PER_MONITOR_AWARE;
            break;
        default:
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
    }
    return SetAwarenessOnce(Awareness);
}

/*
 * @implemented
 */
BOOL
WINAPI
GetProcessDpiAwarenessInternal(
    _In_  HANDLE process,
    _Out_ DPI_AWARENESS *awareness)
{
    if (process && process != GetCurrentProcess() &&
        GetProcessId(process) != GetCurrentProcessId())
    {
        /* We cannot see other processes' state */
        *awareness = DPI_AWARENESS_UNAWARE;
        return TRUE;
    }
    *awareness = GetAwareness();
    return TRUE;
}

/*
 * @implemented
 */
BOOL
WINAPI
SetProcessDpiAwarenessInternal(
    _In_ DPI_AWARENESS awareness)
{
    if (awareness < DPI_AWARENESS_UNAWARE || awareness > DPI_AWARENESS_PER_MONITOR_AWARE)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetAwarenessOnce(awareness);
}

/*
 * @implemented
 */
BOOL
WINAPI
GetDpiForMonitorInternal(
    _In_  HMONITOR monitor,
    _In_  UINT type,
    _Out_ UINT *x,
    _Out_ UINT *y)
{
    UNREFERENCED_PARAMETER(monitor);
    UNREFERENCED_PARAMETER(type);

    /* One DPI for every monitor until win32k tracks it per monitor */
    *x = *y = GetDpiForSystem();
    return TRUE;
}

/*
 * @stub
 */
BOOL
WINAPI
LogicalToPhysicalPoint(
    _In_ HWND hwnd, 
    _Inout_ POINT *point )
{
    UNIMPLEMENTED;
    return TRUE;
}

