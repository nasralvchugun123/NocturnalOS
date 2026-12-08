/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What the engine remembers for the user: HKCU\Software\NocturnalOS\UXEngine
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "uxehost.h"

BOOL
UxeRegReadString(
    _In_ PCWSTR pszValue,
    _Out_writes_(cch) PWSTR psz,
    _In_ ULONG cch)
{
    DWORD cb = (cch - 1) * sizeof(WCHAR), dwType;
    HKEY hKey;
    LONG lResult;

    psz[0] = UNICODE_NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, UXEP_REG_KEY, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return FALSE;

    lResult = RegQueryValueExW(hKey, pszValue, NULL, &dwType, (LPBYTE)psz, &cb);
    RegCloseKey(hKey);

    if (lResult != ERROR_SUCCESS || dwType != REG_SZ)
    {
        psz[0] = UNICODE_NULL;
        return FALSE;
    }
    psz[min(cb / sizeof(WCHAR), cch - 1)] = UNICODE_NULL;
    return TRUE;
}

/* HKLM\Software\NocturnalOS\UXEngine\DefaultTheme: the theme a user gets
 * before choosing one */
BOOL
UxeRegReadDefaultTheme(
    _Out_writes_(cch) PWSTR psz,
    _In_ ULONG cch)
{
    DWORD cb = (cch - 1) * sizeof(WCHAR), dwType;
    HKEY hKey;
    LONG lResult;

    psz[0] = UNICODE_NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, UXEP_REG_KEY, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return FALSE;

    lResult = RegQueryValueExW(hKey, L"DefaultTheme", NULL, &dwType, (LPBYTE)psz, &cb);
    RegCloseKey(hKey);

    if (lResult != ERROR_SUCCESS || dwType != REG_SZ)
    {
        psz[0] = UNICODE_NULL;
        return FALSE;
    }
    psz[min(cb / sizeof(WCHAR), cch - 1)] = UNICODE_NULL;
    return TRUE;
}

VOID
UxeRegWriteString(
    _In_ PCWSTR pszValue,
    _In_opt_ PCWSTR psz)
{
    HKEY hKey;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, UXEP_REG_KEY, 0, NULL, 0, KEY_SET_VALUE,
                        NULL, &hKey, NULL) != ERROR_SUCCESS)
    {
        return;
    }

    if (psz)
        RegSetValueExW(hKey, pszValue, 0, REG_SZ, (const BYTE *)psz, (lstrlenW(psz) + 1) * sizeof(WCHAR));
    else
        RegDeleteValueW(hKey, pszValue);
    RegCloseKey(hKey);
}
