/*
 * PROJECT:     NocturnalOS uxtheme.dll
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Common header of the uxtheme stub
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* The public headers are left out on purpose: the exports keep their binary
 * shape (see the .spec files), and the handles are opaque to the stub */
typedef HANDLE HTHEME;
typedef HANDLE HPAINTBUFFER;
typedef HANDLE HANIMATIONBUFFER;

#ifndef E_PROP_ID_UNSUPPORTED
#define E_PROP_ID_UNSUPPORTED   ((HRESULT)0x80070490L)
#endif
