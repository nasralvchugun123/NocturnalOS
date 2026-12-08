/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     uxehost.exe: the engine and its render backends
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <strsafe.h>

#include "../include/uxeproto.h"
#include <ntshellframe.h>

/* A theme as the host knows it: what clients see, and where it comes from */
typedef struct _UXE_ENTRY
{
    UXE_THEME_INFO Info;
    const struct _UXE_BACKEND *pBackend;
    WCHAR szPath[MAX_PATH];             /* the backend's own: style file, package folder */
} UXE_ENTRY, *PUXE_ENTRY;

/* Adds a theme to the catalog being built; FALSE when it is full */
typedef BOOL (*PFN_UXE_ADD)(_In_ const UXE_ENTRY *pEntry, _In_ PVOID pvContext);

/*
 * The render side. Everything that draws or changes how the system draws
 * sits behind one of these; the rest of the host only keeps the catalog and
 * talks to clients. The stock backend is the plain look of user32 and
 * win32k; the native backend applies theme packages through them.
 */
typedef struct _UXE_BACKEND
{
    PCWSTR pszName;
    ULONG ulBit;                        /* UXE_BACKEND_* */
    BOOL (*Initialize)(VOID);
    VOID (*Shutdown)(VOID);
    VOID (*Enumerate)(_In_ PFN_UXE_ADD pfnAdd, _In_ PVOID pvContext);
    BOOL (*IsActive)(_In_ const UXE_ENTRY *pEntry);
    HRESULT (*Apply)(_In_ const UXE_ENTRY *pEntry);
} UXE_BACKEND, *PUXE_BACKEND;

extern const UXE_BACKEND gStockBackend;
extern const UXE_BACKEND gNativeBackend;

/* render_native.c: puts back what the user had before the first theme.
 * S_FALSE when there was nothing to undo */
HRESULT NativeRestoreStock(VOID);

/* catalog.c */
BOOL CatalogInitialize(VOID);
VOID CatalogShutdown(VOID);
VOID CatalogRebuild(_In_ BOOL bNotify);
HRESULT CatalogApply(_In_ PCWSTR pszId);
HRESULT CatalogRestoreStock(VOID);

/* registry.c: what the engine remembers for the user */
BOOL UxeRegReadString(_In_ PCWSTR pszValue, _Out_writes_(cch) PWSTR psz, _In_ ULONG cch);
VOID UxeRegWriteString(_In_ PCWSTR pszValue, _In_opt_ PCWSTR psz);
BOOL UxeRegReadDefaultTheme(_Out_writes_(cch) PWSTR psz, _In_ ULONG cch);
