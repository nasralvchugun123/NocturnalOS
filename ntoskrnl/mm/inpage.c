/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     In-page I/O support blocks and collided fault waits
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A page being read is in transition with ReadInProgress set and its PFN
 * points at the support block. Threads that fault on it while the read is
 * running take a wait count on the block and sleep on its event, which the
 * issuer sets once the page and its PTE are final.
 */

/* GLOBALS *******************************************************************/

#define MI_INPAGE_CACHE_DEPTH               64

static SLIST_HEADER MiInPageSupportSListHead;

/* SUPPORT BLOCKS ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeInPageSupport(VOID)
{
    InitializeSListHead(&MiInPageSupportSListHead);
}

PMMINPAGE_SUPPORT
NTAPI
MiGetInPageSupportBlock(
    _In_ BOOLEAN PfnLockHeld)
{
    PMMINPAGE_SUPPORT Support;
    PSLIST_ENTRY Entry;

    UNREFERENCED_PARAMETER(PfnLockHeld);

    Entry = InterlockedPopEntrySList(&MiInPageSupportSListHead);
    if (Entry)
    {
        Support = CONTAINING_RECORD(Entry, MMINPAGE_SUPPORT, ListEntry);
    }
    else
    {
        Support = ExAllocatePoolWithTag(NonPagedPool, sizeof(MMINPAGE_SUPPORT), TAG_MM_INPAGE);
        if (!Support) return NULL;
    }

    RtlZeroMemory(Support, sizeof(MMINPAGE_SUPPORT));
    KeInitializeEvent(&Support->Event, NotificationEvent, FALSE);
    Support->WaitCount = 1;
    Support->Thread = PsGetCurrentThread();
    return Support;
}

VOID
NTAPI
MiFreeInPageSupportBlock(
    _In_ PMMINPAGE_SUPPORT Support)
{
    if (InterlockedDecrement(&Support->WaitCount) != 0) return;

    if (ExQueryDepthSList(&MiInPageSupportSListHead) < MI_INPAGE_CACHE_DEPTH)
    {
        InterlockedPushEntrySList(&MiInPageSupportSListHead, (PSLIST_ENTRY)&Support->ListEntry);
        return;
    }

    ExFreePoolWithTag(Support, TAG_MM_INPAGE);
}

/* COMPLETION AND WAITS ******************************************************/

VOID
NTAPI
MiCompleteInPage(
    _In_ PMMINPAGE_SUPPORT Support,
    _In_ NTSTATUS Status)
{
    Support->IoStatus.Status = Status;
    Support->Completed = TRUE;
    KeSetEvent(&Support->Event, IO_NO_INCREMENT, FALSE);
}

NTSTATUS
NTAPI
MiWaitForInPageComplete(
    _In_ PMMPFN Pfn1,
    _In_ PMMINPAGE_SUPPORT Support)
{
    UNREFERENCED_PARAMETER(Pfn1);

    KeWaitForSingleObject(&Support->Event, WrPageIn, KernelMode, FALSE, NULL);
    return Support->IoStatus.Status;
}

/* EOF */
