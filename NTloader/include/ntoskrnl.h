/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel header shim for kernel sources built into the loader
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include <ntdef.h>
#undef _NTHAL_
#undef NTSYSAPI
#define NTSYSAPI

#include <ntddk.h>
#include <ndk/haltypes.h>
#include <arc/arc.h>
#include <ntdddisk.h>
#include <internal/hal.h>

/* EOF */
