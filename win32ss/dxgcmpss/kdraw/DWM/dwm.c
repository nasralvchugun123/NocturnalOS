/*
 * PROJECT:     NocturnalOS Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     dwm.exe: the host of dwmcore, started by winlogon
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "core/dwmcore.h"
#include <winreg.h>

/* Waits on the wake event this long, then looks whether win32k still lets it compose */
#define DWM_WAIT_MS         250

/* After win32k took the screen back: wait before asking for it again */
#define DWM_RETRY_MS        2000

/* What it is doing, for reg query: HKLM\Software\NocturnalOS\DWM */
static
VOID
DwmLog(
    _In_ PCWSTR pszName,
    _In_ const ULONG *aul,
    _In_ ULONG c)
{
    HKEY hKey;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"Software\\NocturnalOS\\DWM", 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &hKey, NULL) != ERROR_SUCCESS)
    {
        return;
    }
    RegSetValueExW(hKey, pszName, 0, REG_BINARY, (const BYTE *)aul, c * sizeof(ULONG));
    RegCloseKey(hKey);
}

static
VOID
DwmLogState(
    _In_ PCWSTR pszName)
{
    ULONG aul[3];

    DwmCoreQuery(aul);
    DwmLog(pszName, aul, 3);
}

static
LONG
WINAPI
DwmFaultFilter(
    _In_ PEXCEPTION_POINTERS pep)
{
    ULONG_PTR ulAddr = (ULONG_PTR)pep->ExceptionRecord->ExceptionAddress;
    HMODULE hMod = NULL;
    ULONG aul[6];

    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)ulAddr, &hMod);

    aul[0] = 0xDEADDEAD;
    aul[1] = pep->ExceptionRecord->ExceptionCode;
    aul[2] = (ULONG)(ulAddr >> 32);
    aul[3] = (ULONG)ulAddr;
    aul[4] = (ULONG)((ULONG_PTR)hMod >> 32);
    aul[5] = (ULONG)(ulAddr - (ULONG_PTR)hMod);
    DwmLog(L"Fault", aul, 6);
    DwmLogState(L"FaultState");
    DwmCoreShowFault(aul, 6);
    Sleep(INFINITE);
    return EXCEPTION_EXECUTE_HANDLER;
}

int
WINAPI
wWinMain(
    _In_ HINSTANCE hInstance,
    _In_opt_ HINSTANCE hPrevInstance,
    _In_ LPWSTR lpCmdLine,
    _In_ int nShowCmd)
{
    UNREFERENCED_PARAMETER(hInstance);
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    UNREFERENCED_PARAMETER(nShowCmd);

    /* A frame is due at every vertical blank: it must not wait behind apps */
    SetUnhandledExceptionFilter(DwmFaultFilter);

    /* Overlay (DWORD, 0 by default): frames, commit, sprites, damage in the corner */
    {
        DWORD dwOverlay = 0, cb = sizeof(dwOverlay), dwType;
        HKEY hKey;

        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\NocturnalOS\\DWM", 0, KEY_QUERY_VALUE,
                          &hKey) == ERROR_SUCCESS)
        {
            if (RegQueryValueExW(hKey, L"Overlay", NULL, &dwType, (LPBYTE)&dwOverlay, &cb) == ERROR_SUCCESS &&
                dwType == REG_DWORD)
            {
                DwmCoreSetOverlay(dwOverlay != 0);
            }
            RegCloseKey(hKey);
        }
    }
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    for (;;)
    {
        if (!DwmCoreStartup())
        {
            DwmLogState(L"Startup");
            Sleep(DWM_RETRY_MS);
            continue;
        }
        DwmLogState(L"Startup");

        while (DwmCoreRunFrame(DWM_WAIT_MS))
        {
            ULONG aul[3];

            DwmCoreQuery(aul);
            if ((aul[2] & 63) == 1)
                DwmLogState(L"Running");
        }
        DwmLogState(L"Stopped");

        DbgPrint("dwm: win32k composes again, starting over\n");
        DwmCoreShutdown();
        Sleep(DWM_RETRY_MS);
    }
}
