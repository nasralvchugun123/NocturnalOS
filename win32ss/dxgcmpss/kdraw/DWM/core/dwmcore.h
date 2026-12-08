/*
 * PROJECT:     NocturnalOS Desktop Window Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     dwmcore.dll: the composition engine of dwm.exe
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include <stdlib.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#define NTOS_MODE_USER
#include <ndk/rtlfuncs.h>
#include <ntstatus.h>

#ifndef ALIGN_UP_BY
#define ALIGN_UP_BY(len, align) (((ULONG_PTR)(len) + (align) - 1) & ~((ULONG_PTR)(align) - 1))
#endif

/* The tiers of the pixel loops, as win32k numbers them (gdi/eng/simd.h) */
#ifndef GRE_TIER_C
#define GRE_TIER_C      0
#define GRE_TIER_SSE2   1
#define GRE_TIER_SSE41  2
#define GRE_TIER_AVX2   3
#endif

#include "dwmcomp.h"
#include <ntdwm.h>

/* dwm.exe: once, then frames until it returns FALSE (win32k took the screen) */
BOOL WINAPI DwmCoreStartup(VOID);
BOOL WINAPI DwmCoreRunFrame(_In_ DWORD dwTimeoutMs);
VOID WINAPI DwmCoreShutdown(VOID);
VOID WINAPI DwmCoreSetOverlay(_In_ BOOL bOn);
VOID WINAPI DwmCoreQuery(_Out_writes_(3) PULONG aul);
VOID WINAPI DwmCoreShowFault(_In_ const ULONG *aul, _In_ ULONG c);
