/*
 * PROJECT:     NocturnalOS UXEngine
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What uxeapi.dll and uxehost.exe trade; private to the two
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include "uxengine.h"

/*
 * Reads go through a shared section the host publishes and clients map read
 * only: no round trip to list themes. Writes are WM_COPYDATA to the hidden
 * window of the host, answered with an HRESULT, so the host stays the only
 * process that changes anything.
 */

#define UXEP_VERSION            1

#define UXEP_HOST_EXE           L"uxehost.exe"
#define UXEP_HOST_CLASS         L"NocturnalOS.UXEngine.Host"
#define UXEP_HOST_MUTEX         L"Local\\NocturnalOS.UXEngine.Host"
#define UXEP_READY_EVENT        L"Local\\NocturnalOS.UXEngine.Ready"
#define UXEP_CATALOG_SECTION    L"Local\\NocturnalOS.UXEngine.Catalog"
#define UXEP_CHANGE_MESSAGE     L"NocturnalOS.UXEngine.Changed"

#define UXEP_REG_KEY            L"Software\\NocturnalOS\\UXEngine"

#define UXEP_MAX_THEMES         128
#define UXEP_MAGIC              0x31455855  /* 'UXE1' */

/* WM_COPYDATA dwData */
#define UXEP_CMD_APPLY          1
#define UXEP_CMD_RESTORE        2
#define UXEP_CMD_REFRESH        3

#define UXEP_CALL_TIMEOUT_MS    15000

typedef struct _UXEP_REQUEST
{
    ULONG Version;
    WCHAR szId[UXE_MAX_ID];
} UXEP_REQUEST, *PUXEP_REQUEST;

/* ulSeq is odd while the host writes: a reader that sees it odd, or changed
 * after the copy, reads again */
typedef struct _UXEP_CATALOG
{
    ULONG Magic;
    ULONG Version;
    volatile LONG ulSeq;
    ULONG ulChange;
    ULONG Backends;
    ULONG cThemes;
    WCHAR szActiveId[UXE_MAX_ID];
    UXE_THEME_INFO aThemes[UXEP_MAX_THEMES];
} UXEP_CATALOG, *PUXEP_CATALOG;
