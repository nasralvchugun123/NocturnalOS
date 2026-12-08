/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     System shutdown
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* SHUTDOWN ******************************************************************/

VOID
NTAPI
MmShutdownSystem(
    _In_ ULONG Phase)
{
    if (Phase == 0)
    {
        //
        // Mapped files must reach the disk before the file systems go away;
        // paging file contents die with the system
        //
        (VOID)MiWriteModifiedPagesNow(TRUE);
    }
}

/* EOF */
