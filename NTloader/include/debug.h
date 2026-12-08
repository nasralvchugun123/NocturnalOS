/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Debug output channels and macros
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/*
 * Shared kernel sources compiled into the loader (cmboot.c) use the same
 * DBG_DEFAULT_CHANNEL / TRACE / WARN / ERR spelling, so keep it.
 */
#define DPRINT_FIRMWARE     0
#define DPRINT_MEMORY       1
#define DPRINT_DISK         2
#define DPRINT_FILESYSTEM   3
#define DPRINT_DISPLAY      4
#define DPRINT_INPUT        5
#define DPRINT_BOOTMGR      6
#define DPRINT_WINDOWS      7
#define DPRINT_PELOADER     8
#define DPRINT_REGISTRY     9
#define DPRINT_HWDETECT     10
#define DPRINT_HEAP         11
#define BL_DBG_CHANNELS     12

#define BL_DBG_ERROR        0x1
#define BL_DBG_FIXME        0x2
#define BL_DBG_WARNING      0x4
#define BL_DBG_TRACE        0x8

VOID
BlDbgInitialize(VOID);

VOID
BlDbgPrintEx(
    _In_ ULONG Channel,
    _In_ ULONG Level,
    _In_opt_ PCSTR File,
    _In_ ULONG Line,
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...);

VOID
BlDbgWriteString(
    _In_z_ PCSTR String);

#if DBG

#define DBG_DEFAULT_CHANNEL(ch) enum { BlpDbgDefaultChannel = DPRINT_##ch }

#define ERR(fmt, ...)   BlDbgPrintEx(BlpDbgDefaultChannel, BL_DBG_ERROR,   __FILE__, __LINE__, fmt, ##__VA_ARGS__)
#define FIXME(fmt, ...) BlDbgPrintEx(BlpDbgDefaultChannel, BL_DBG_FIXME,   __FILE__, __LINE__, fmt, ##__VA_ARGS__)
#define WARN(fmt, ...)  BlDbgPrintEx(BlpDbgDefaultChannel, BL_DBG_WARNING, __FILE__, __LINE__, fmt, ##__VA_ARGS__)
#define TRACE(fmt, ...) BlDbgPrintEx(BlpDbgDefaultChannel, BL_DBG_TRACE,   __FILE__, __LINE__, fmt, ##__VA_ARGS__)

#define UNIMPLEMENTED   WARN("%s is unimplemented\n", __FUNCTION__)

#else

#define DBG_DEFAULT_CHANNEL(ch) enum { BlpDbgDefaultChannel = DPRINT_##ch }
#define ERR(fmt, ...)   BlDbgPrintEx(BlpDbgDefaultChannel, BL_DBG_ERROR, NULL, 0, fmt, ##__VA_ARGS__)
#define FIXME(fmt, ...)  do { } while (0)
#define WARN(fmt, ...)   do { } while (0)
#define TRACE(fmt, ...)  do { } while (0)
#define UNIMPLEMENTED

#endif

/* Kernel style aliases, for shared sources */
#ifndef DPRINT
#define DPRINT(fmt, ...)    do { } while (0)
#endif
#ifndef DPRINT1
#define DPRINT1(fmt, ...)   BlDbgPrintEx(0, BL_DBG_ERROR, NULL, 0, fmt, ##__VA_ARGS__)
#endif

/* EOF */
