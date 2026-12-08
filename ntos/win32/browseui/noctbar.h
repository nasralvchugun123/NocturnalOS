/*
 * PROJECT:     NocturnalOS browseui
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Nocturnal Explorer chrome navigation on glass and a command bar
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#define NOCTBAR_NAV_HEIGHT  44
#define NOCTBAR_CMD_HEIGHT  40
#define NOCTBAR_HEIGHT      (NOCTBAR_NAV_HEIGHT + NOCTBAR_CMD_HEIGHT)

HWND NoctBar_Create(HWND hwndParent, IUnknown *pSite);
VOID NoctBar_Navigated(HWND hwnd);
VOID NoctBar_SetNavState(HWND hwnd, BOOL bForwardButton, BOOL bEnabled);
