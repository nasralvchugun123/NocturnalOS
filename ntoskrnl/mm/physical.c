/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Physical memory ranges and the AWE system services
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* GLOBALS *******************************************************************/

BOOLEAN Mm64BitPhysicalAddress = TRUE;

/* PHYSICAL MEMORY RANGES ****************************************************/

PPHYSICAL_MEMORY_RANGE
NTAPI
MmGetPhysicalMemoryRanges(VOID)
{
    PPHYSICAL_MEMORY_RANGE Ranges;
    ULONG i, Count;

    if (!MmPhysicalMemoryBlock) return NULL;

    Count = MmPhysicalMemoryBlock->NumberOfRuns;
    Ranges = ExAllocatePoolWithTag(NonPagedPool, (Count + 1) * sizeof(PHYSICAL_MEMORY_RANGE), 'hPmM');
    if (!Ranges) return NULL;

    for (i = 0; i < Count; i++)
    {
        Ranges[i].BaseAddress.QuadPart = (LONGLONG)MmPhysicalMemoryBlock->Run[i].BasePage << PAGE_SHIFT;
        Ranges[i].NumberOfBytes.QuadPart = (LONGLONG)MmPhysicalMemoryBlock->Run[i].PageCount << PAGE_SHIFT;
    }

    Ranges[Count].BaseAddress.QuadPart = 0;
    Ranges[Count].NumberOfBytes.QuadPart = 0;
    return Ranges;
}

NTSTATUS
NTAPI
MmAddPhysicalMemory(
    _In_ PPHYSICAL_ADDRESS StartAddress,
    _Inout_ PLARGE_INTEGER NumberOfBytes)
{
    UNREFERENCED_PARAMETER(StartAddress);
    UNREFERENCED_PARAMETER(NumberOfBytes);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
MmRemovePhysicalMemory(
    _In_ PPHYSICAL_ADDRESS StartAddress,
    _Inout_ PLARGE_INTEGER NumberOfBytes)
{
    UNREFERENCED_PARAMETER(StartAddress);
    UNREFERENCED_PARAMETER(NumberOfBytes);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
MmMarkPhysicalMemoryAsBad(
    _In_ PPHYSICAL_ADDRESS StartAddress,
    _Inout_ PLARGE_INTEGER NumberOfBytes)
{
    PFN_NUMBER Page, End;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    Page = (PFN_NUMBER)(StartAddress->QuadPart >> PAGE_SHIFT);
    End = Page + (PFN_NUMBER)(NumberOfBytes->QuadPart >> PAGE_SHIFT);

    //
    // Free pages go straight to the bad list; others when they are freed
    //
    OldIrql = MiAcquirePfnLock();
    for (; Page < End; Page++)
    {
        Pfn1 = MiGetPfnEntry(Page);
        if (!Pfn1) continue;

        if (!Pfn1->u3.e2.ReferenceCount &&
            ((Pfn1->u3.e1.PageLocation == FreePageList) || (Pfn1->u3.e1.PageLocation == ZeroedPageList)))
        {
            MiUnlinkFreeOrZeroedPage(Pfn1);
            MiInsertPageInList(&MmBadPageListHead, Page);
        }
        else
        {
            Pfn1->u3.e1.RemovalRequested = 1;
        }
    }
    MiReleasePfnLock(OldIrql);

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmMarkPhysicalMemoryAsGood(
    _In_ PPHYSICAL_ADDRESS StartAddress,
    _Inout_ PLARGE_INTEGER NumberOfBytes)
{
    PFN_NUMBER Page, End;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    Page = (PFN_NUMBER)(StartAddress->QuadPart >> PAGE_SHIFT);
    End = Page + (PFN_NUMBER)(NumberOfBytes->QuadPart >> PAGE_SHIFT);

    OldIrql = MiAcquirePfnLock();
    for (; Page < End; Page++)
    {
        Pfn1 = MiGetPfnEntry(Page);
        if (!Pfn1) continue;

        Pfn1->u3.e1.RemovalRequested = 0;
        if (!Pfn1->u3.e2.ReferenceCount && (Pfn1->u3.e1.PageLocation == BadPageList))
        {
            MiUnlinkPageFromList(Pfn1);
            MiInsertPageInFreeList(Page);
        }
    }
    MiReleasePfnLock(OldIrql);

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmCreateMirror(VOID)
{
    return STATUS_NOT_SUPPORTED;
}

/* AWE SYSTEM SERVICES *******************************************************/

NTSTATUS
NTAPI
NtAllocateUserPhysicalPages(
    _In_ HANDLE ProcessHandle,
    _Inout_ PULONG_PTR NumberOfPages,
    _Inout_ PULONG_PTR UserPfnArray)
{
    UNREFERENCED_PARAMETER(ProcessHandle);
    UNREFERENCED_PARAMETER(NumberOfPages);
    UNREFERENCED_PARAMETER(UserPfnArray);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
NtFreeUserPhysicalPages(
    _In_ HANDLE ProcessHandle,
    _Inout_ PULONG_PTR NumberOfPages,
    _Inout_ PULONG_PTR UserPfnArray)
{
    UNREFERENCED_PARAMETER(ProcessHandle);
    UNREFERENCED_PARAMETER(NumberOfPages);
    UNREFERENCED_PARAMETER(UserPfnArray);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
NtMapUserPhysicalPages(
    _In_ PVOID VirtualAddresses,
    _In_ ULONG_PTR NumberOfPages,
    _In_ PULONG_PTR UserPfnArray)
{
    UNREFERENCED_PARAMETER(VirtualAddresses);
    UNREFERENCED_PARAMETER(NumberOfPages);
    UNREFERENCED_PARAMETER(UserPfnArray);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
NtMapUserPhysicalPagesScatter(
    _In_ PVOID *VirtualAddresses,
    _In_ ULONG_PTR NumberOfPages,
    _In_ PULONG_PTR UserPfnArray)
{
    UNREFERENCED_PARAMETER(VirtualAddresses);
    UNREFERENCED_PARAMETER(NumberOfPages);
    UNREFERENCED_PARAMETER(UserPfnArray);
    return STATUS_NOT_SUPPORTED;
}

/* EOF */
