/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     uxehost.exe: the hidden engine process, one per session
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "uxehost.h"

/* Theme and setting changes come in bursts: look once they settle */
#define TIMER_RESCAN        1
#define RESCAN_DELAY_MS     300

static
LRESULT
HostCommand(
    _In_ const COPYDATASTRUCT *pcds)
{
    UXEP_REQUEST Request;

    if (!pcds || pcds->cbData != sizeof(UXEP_REQUEST) || !pcds->lpData)
        return E_INVALIDARG;

    CopyMemory(&Request, pcds->lpData, sizeof(Request));
    if (Request.Version != UXEP_VERSION)
        return HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
    Request.szId[ARRAYSIZE(Request.szId) - 1] = UNICODE_NULL;

    switch (pcds->dwData)
    {
        case UXEP_CMD_APPLY:
            if (!Request.szId[0])
                return E_INVALIDARG;
            return CatalogApply(Request.szId);

        case UXEP_CMD_RESTORE:
            return CatalogRestoreStock();

        case UXEP_CMD_REFRESH:
            CatalogRebuild(TRUE);
            return S_OK;
    }

    return E_NOTIMPL;
}

static
LRESULT
CALLBACK
HostWndProc(
    _In_ HWND hWnd,
    _In_ UINT uMsg,
    _In_ WPARAM wParam,
    _In_ LPARAM lParam)
{
    switch (uMsg)
    {
        case WM_COPYDATA:
            return HostCommand((const COPYDATASTRUCT *)lParam);

        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
            /* Someone else changed the look: the catalog says who is active */
            SetTimer(hWnd, TIMER_RESCAN, RESCAN_DELAY_MS, NULL);
            break;

        case WM_TIMER:
            if (wParam == TIMER_RESCAN)
            {
                KillTimer(hWnd, TIMER_RESCAN);
                CatalogRebuild(TRUE);
                return 0;
            }
            break;

        case WM_ENDSESSION:
            if (wParam)
                PostQuitMessage(0);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
}

int
WINAPI
wWinMain(
    _In_ HINSTANCE hInstance,
    _In_opt_ HINSTANCE hPrevInstance,
    _In_ LPWSTR lpCmdLine,
    _In_ int nShowCmd)
{
    WNDCLASSW wc;
    HANDLE hMutex, hReady;
    HWND hWnd;
    MSG msg;

    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    UNREFERENCED_PARAMETER(nShowCmd);

    hMutex = CreateMutexW(NULL, TRUE, UXEP_HOST_MUTEX);
    if (!hMutex)
        return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(hMutex);
        return 0;
    }

    /* Manual reset: clients that start the host wait on it */
    hReady = CreateEventW(NULL, TRUE, FALSE, UXEP_READY_EVENT);

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = HostWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = UXEP_HOST_CLASS;
    if (!RegisterClassW(&wc))
        return 1;

    /* A top level window that is never shown: it gets the broadcasts of
     * theme and setting changes, which a message only window does not */
    hWnd = CreateWindowExW(WS_EX_TOOLWINDOW, UXEP_HOST_CLASS, L"UXEngine Host", WS_POPUP,
                           0, 0, 0, 0, NULL, NULL, hInstance, NULL);
    if (!hWnd)
        return 1;

    if (!CatalogInitialize())
    {
        DestroyWindow(hWnd);
        return 1;
    }

    if (hReady)
        SetEvent(hReady);

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hReady)
    {
        ResetEvent(hReady);
        CloseHandle(hReady);
    }
    CatalogShutdown();
    ReleaseMutex(hMutex);
    CloseHandle(hMutex);
    return 0;
}
