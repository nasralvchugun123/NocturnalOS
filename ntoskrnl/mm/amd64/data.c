/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 protection translation tables
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "../mi.h"

/* GLOBALS *******************************************************************/

//
// No-execute and PAT are architectural requirements of this kernel (checked
// in KiInitializeCpu), so the tables can be constant. PAT is programmed as
// WB, WC, UC-, UC so PWT selects write-combining and PWT|PCD strong UC.
//
#define NX                                  MM_PTE_NO_EXECUTE_MASK
#define RW                                  MM_PTE_WRITE_MASK
#define CW                                  MM_PTE_COPY_ON_WRITE_MASK
#define UC                                  (MM_PTE_CACHE_DISABLE_MASK | MM_PTE_WRITE_THROUGH_MASK)
#define WC                                  MM_PTE_WRITE_THROUGH_MASK

const ULONG64 MmProtectToPteMask[32] =
{
    /* Cached */
    0,                  // MM_ZERO_ACCESS
    NX,                 // MM_READONLY
    0,                  // MM_EXECUTE
    0,                  // MM_EXECUTE_READ
    NX | RW,            // MM_READWRITE
    NX | CW,            // MM_WRITECOPY
    RW,                 // MM_EXECUTE_READWRITE
    CW,                 // MM_EXECUTE_WRITECOPY

    /* Non-cached */
    UC,
    UC | NX,
    UC,
    UC,
    UC | NX | RW,
    UC | NX | CW,
    UC | RW,
    UC | CW,

    /* Guard page (only valid once the guard has been removed) */
    0,
    NX,
    0,
    0,
    NX | RW,
    NX | CW,
    RW,
    CW,

    /* Write-combined */
    WC,
    WC | NX,
    WC,
    WC,
    WC | NX | RW,
    WC | NX | CW,
    WC | RW,
    WC | CW,
};

const ULONG MmProtectToValue[32] =
{
    PAGE_NOACCESS,
    PAGE_READONLY,
    PAGE_EXECUTE,
    PAGE_EXECUTE_READ,
    PAGE_READWRITE,
    PAGE_WRITECOPY,
    PAGE_EXECUTE_READWRITE,
    PAGE_EXECUTE_WRITECOPY,

    PAGE_NOACCESS,
    PAGE_NOCACHE | PAGE_READONLY,
    PAGE_NOCACHE | PAGE_EXECUTE,
    PAGE_NOCACHE | PAGE_EXECUTE_READ,
    PAGE_NOCACHE | PAGE_READWRITE,
    PAGE_NOCACHE | PAGE_WRITECOPY,
    PAGE_NOCACHE | PAGE_EXECUTE_READWRITE,
    PAGE_NOCACHE | PAGE_EXECUTE_WRITECOPY,

    PAGE_NOACCESS,
    PAGE_GUARD | PAGE_READONLY,
    PAGE_GUARD | PAGE_EXECUTE,
    PAGE_GUARD | PAGE_EXECUTE_READ,
    PAGE_GUARD | PAGE_READWRITE,
    PAGE_GUARD | PAGE_WRITECOPY,
    PAGE_GUARD | PAGE_EXECUTE_READWRITE,
    PAGE_GUARD | PAGE_EXECUTE_WRITECOPY,

    PAGE_NOACCESS,
    PAGE_WRITECOMBINE | PAGE_READONLY,
    PAGE_WRITECOMBINE | PAGE_EXECUTE,
    PAGE_WRITECOMBINE | PAGE_EXECUTE_READ,
    PAGE_WRITECOMBINE | PAGE_READWRITE,
    PAGE_WRITECOMBINE | PAGE_WRITECOPY,
    PAGE_WRITECOMBINE | PAGE_EXECUTE_READWRITE,
    PAGE_WRITECOMBINE | PAGE_EXECUTE_WRITECOPY,
};

ULONG64 MiPteNoExecuteMask = MM_PTE_NO_EXECUTE_MASK;
BOOLEAN MiPatSupported = TRUE;

/* EOF */
