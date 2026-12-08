/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     uxeapi.dll: clients of the engine, never touches rendering
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <strsafe.h>

#include "../include/uxeproto.h"

#define CONNECT_TIMEOUT_MS  5000
#define READ_RETRIES        64

static struct
{
    CRITICAL_SECTION Lock;
    HANDLE hSection;
    const UXEP_CATALOG *pCatalog;
    UINT uChangeMsg;
} gApi;

static
VOID
ApiDisconnectLocked(VOID)
{
    if (gApi.pCatalog)
        UnmapViewOfFile((PVOID)gApi.pCatalog);
    if (gApi.hSection)
        CloseHandle(gApi.hSection);
    gApi.pCatalog = NULL;
    gApi.hSection = NULL;
}

static
BOOL
ApiMapCatalogLocked(VOID)
{
    gApi.hSection = OpenFileMappingW(FILE_MAP_READ, FALSE, UXEP_CATALOG_SECTION);
    if (!gApi.hSection)
        return FALSE;

    gApi.pCatalog = MapViewOfFile(gApi.hSection, FILE_MAP_READ, 0, 0, sizeof(UXEP_CATALOG));
    if (!gApi.pCatalog)
    {
        CloseHandle(gApi.hSection);
        gApi.hSection = NULL;
        return FALSE;
    }
    return TRUE;
}

static
HRESULT
ApiStartHost(
    _In_ DWORD dwTimeoutMs)
{
    WCHAR szPath[MAX_PATH];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE hReady;
    DWORD dwWait;
    UINT cch;

    /* Opens the event if the host made it already, or makes it for the host */
    hReady = CreateEventW(NULL, TRUE, FALSE, UXEP_READY_EVENT);
    if (!hReady)
        return HRESULT_FROM_WIN32(GetLastError());

    if (WaitForSingleObject(hReady, 0) != WAIT_OBJECT_0 && !FindWindowW(UXEP_HOST_CLASS, NULL))
    {
        cch = GetSystemDirectoryW(szPath, ARRAYSIZE(szPath));
        if (!cch || cch >= ARRAYSIZE(szPath) ||
            FAILED(StringCchCatW(szPath, ARRAYSIZE(szPath), L"\\" UXEP_HOST_EXE)))
        {
            CloseHandle(hReady);
            return HRESULT_FROM_WIN32(ERROR_BUFFER_OVERFLOW);
        }

        ZeroMemory(&si, sizeof(si));
        si.cb = sizeof(si);
        if (!CreateProcessW(szPath, NULL, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi))
        {
            HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
            CloseHandle(hReady);
            return hr;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    dwWait = WaitForSingleObject(hReady, dwTimeoutMs);
    CloseHandle(hReady);
    return (dwWait == WAIT_OBJECT_0) ? S_OK : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}

/* The engine window, started and mapped when needed */
static
HRESULT
ApiConnect(
    _In_ DWORD dwTimeoutMs,
    _Out_opt_ HWND *phWnd)
{
    HWND hWnd;
    HRESULT hr = S_OK;

    EnterCriticalSection(&gApi.Lock);

    hWnd = FindWindowW(UXEP_HOST_CLASS, NULL);
    if (!hWnd)
    {
        /* A host that went away leaves a stale catalog behind */
        ApiDisconnectLocked();
        hr = ApiStartHost(dwTimeoutMs);
        if (SUCCEEDED(hr))
        {
            hWnd = FindWindowW(UXEP_HOST_CLASS, NULL);
            if (!hWnd)
                hr = HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);
        }
    }

    if (SUCCEEDED(hr) && !gApi.pCatalog && !ApiMapCatalogLocked())
        hr = HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE);

    LeaveCriticalSection(&gApi.Lock);

    if (phWnd)
        *phWnd = SUCCEEDED(hr) ? hWnd : NULL;
    return hr;
}

/* A consistent copy of the catalog; free with HeapFree */
static
HRESULT
ApiReadCatalog(
    _Out_ PUXEP_CATALOG *ppCopy)
{
    PUXEP_CATALOG pCopy;
    HRESULT hr;
    ULONG i;

    *ppCopy = NULL;
    hr = ApiConnect(CONNECT_TIMEOUT_MS, NULL);
    if (FAILED(hr))
        return hr;

    pCopy = HeapAlloc(GetProcessHeap(), 0, sizeof(UXEP_CATALOG));
    if (!pCopy)
        return E_OUTOFMEMORY;

    EnterCriticalSection(&gApi.Lock);
    hr = HRESULT_FROM_WIN32(ERROR_BUSY);
    for (i = 0; gApi.pCatalog && i < READ_RETRIES; i++)
    {
        LONG ulBefore = gApi.pCatalog->ulSeq;

        if (ulBefore & 1)
        {
            Sleep(1);
            continue;
        }
        MemoryBarrier();
        CopyMemory(pCopy, (const VOID *)gApi.pCatalog, sizeof(UXEP_CATALOG));
        MemoryBarrier();
        if (gApi.pCatalog->ulSeq == ulBefore)
        {
            hr = S_OK;
            break;
        }
    }
    LeaveCriticalSection(&gApi.Lock);

    if (SUCCEEDED(hr) && (pCopy->Magic != UXEP_MAGIC || pCopy->Version != UXEP_VERSION))
        hr = HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);

    if (FAILED(hr))
    {
        HeapFree(GetProcessHeap(), 0, pCopy);
        return hr;
    }

    pCopy->cThemes = min(pCopy->cThemes, UXEP_MAX_THEMES);
    pCopy->szActiveId[ARRAYSIZE(pCopy->szActiveId) - 1] = UNICODE_NULL;
    *ppCopy = pCopy;
    return S_OK;
}

static
HRESULT
ApiCall(
    _In_ ULONG ulCmd,
    _In_opt_ PCWSTR pszId)
{
    UXEP_REQUEST Request;
    COPYDATASTRUCT cds;
    DWORD_PTR dwResult = 0;
    HWND hWnd;
    HRESULT hr;

    ZeroMemory(&Request, sizeof(Request));
    Request.Version = UXEP_VERSION;
    if (pszId && FAILED(StringCchCopyW(Request.szId, ARRAYSIZE(Request.szId), pszId)))
        return E_INVALIDARG;

    hr = ApiConnect(CONNECT_TIMEOUT_MS, &hWnd);
    if (FAILED(hr))
        return hr;

    cds.dwData = ulCmd;
    cds.cbData = sizeof(Request);
    cds.lpData = &Request;
    if (!SendMessageTimeoutW(hWnd, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG,
                             UXEP_CALL_TIMEOUT_MS, &dwResult))
    {
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    return (HRESULT)dwResult;
}

HRESULT
WINAPI
UxeConnect(
    _In_ DWORD dwTimeoutMs)
{
    return ApiConnect(dwTimeoutMs, NULL);
}

HRESULT
WINAPI
UxeGetStatus(
    _Inout_ PUXE_STATUS pStatus)
{
    PUXEP_CATALOG pCat;
    HRESULT hr;

    if (!pStatus || pStatus->cbSize != sizeof(UXE_STATUS))
        return E_INVALIDARG;

    hr = ApiReadCatalog(&pCat);
    if (FAILED(hr))
        return hr;

    pStatus->Version = pCat->Version;
    pStatus->Backends = pCat->Backends;
    pStatus->cThemes = pCat->cThemes;
    pStatus->ulChange = pCat->ulChange;
    StringCchCopyW(pStatus->szActiveId, ARRAYSIZE(pStatus->szActiveId), pCat->szActiveId);

    HeapFree(GetProcessHeap(), 0, pCat);
    return S_OK;
}

HRESULT
WINAPI
UxeEnumThemes(
    _Out_writes_opt_(cMax) PUXE_THEME_INFO aThemes,
    _In_ ULONG cMax,
    _Out_ PULONG pcThemes)
{
    PUXEP_CATALOG pCat;
    HRESULT hr;
    ULONG i;

    if (!pcThemes || (cMax && !aThemes))
        return E_INVALIDARG;
    *pcThemes = 0;

    hr = ApiReadCatalog(&pCat);
    if (FAILED(hr))
        return hr;

    for (i = 0; i < pCat->cThemes && i < cMax; i++)
    {
        aThemes[i] = pCat->aThemes[i];
        aThemes[i].cbSize = sizeof(UXE_THEME_INFO);
    }
    *pcThemes = pCat->cThemes;

    HeapFree(GetProcessHeap(), 0, pCat);
    return (cMax < *pcThemes) ? S_FALSE : S_OK;
}

HRESULT
WINAPI
UxeGetThemeInfo(
    _In_ PCWSTR pszId,
    _Inout_ PUXE_THEME_INFO pInfo)
{
    PUXEP_CATALOG pCat;
    HRESULT hr;
    ULONG i;

    if (!pszId || !pInfo || pInfo->cbSize != sizeof(UXE_THEME_INFO))
        return E_INVALIDARG;

    hr = ApiReadCatalog(&pCat);
    if (FAILED(hr))
        return hr;

    hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    for (i = 0; i < pCat->cThemes; i++)
    {
        if (lstrcmpiW(pCat->aThemes[i].szId, pszId) == 0)
        {
            *pInfo = pCat->aThemes[i];
            pInfo->cbSize = sizeof(UXE_THEME_INFO);
            hr = S_OK;
            break;
        }
    }

    HeapFree(GetProcessHeap(), 0, pCat);
    return hr;
}

HRESULT
WINAPI
UxeApplyTheme(
    _In_ PCWSTR pszId)
{
    if (!pszId || !*pszId)
        return E_INVALIDARG;
    return ApiCall(UXEP_CMD_APPLY, pszId);
}

HRESULT
WINAPI
UxeRestoreStock(VOID)
{
    return ApiCall(UXEP_CMD_RESTORE, NULL);
}

HRESULT
WINAPI
UxeRefresh(VOID)
{
    return ApiCall(UXEP_CMD_REFRESH, NULL);
}

UINT
WINAPI
UxeGetChangeMessage(VOID)
{
    if (!gApi.uChangeMsg)
        gApi.uChangeMsg = RegisterWindowMessageW(UXEP_CHANGE_MESSAGE);
    return gApi.uChangeMsg;
}

BOOL
WINAPI
DllMain(
    _In_ HINSTANCE hInstance,
    _In_ DWORD dwReason,
    _In_ LPVOID pvReserved)
{
    switch (dwReason)
    {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hInstance);
            InitializeCriticalSection(&gApi.Lock);
            break;

        case DLL_PROCESS_DETACH:
            if (!pvReserved)
            {
                ApiDisconnectLocked();
                DeleteCriticalSection(&gApi.Lock);
            }
            break;
    }
    return TRUE;
}
