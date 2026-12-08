/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel debugger memory access
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * The debugger runs with interrupts off and must never fault. Every access
 * goes through one private PTE mapped writable on the target frame, which
 * also lets it plant breakpoints in write protected code.
 */

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeDebuggerMapping(VOID)
{
    MiDebugPte = MiReserveSystemPtes(1, SystemPteSpace);
    if (!MiDebugPte) return;

    MI_ERASE_PTE(MiDebugPte);
    MiDebugMapping = MiGetVirtualAddressMappedByPte(MiDebugPte);
}

/* ACCESS ********************************************************************/

static
PVOID
MiDbgMapPhysical(
    _In_ ULONG64 PhysicalAddress,
    _In_ ULONG Flags)
{
    MMPTE TempPte;
    ULONG Protection = MM_READWRITE;

    if (Flags & MMDBG_COPY_UNCACHED) Protection |= MM_NOCACHE;
    else if (Flags & MMDBG_COPY_WRITE_COMBINED) Protection |= MM_WRITECOMBINE;

    MI_MAKE_VALID_KERNEL_PTE(&TempPte, (PFN_NUMBER)(PhysicalAddress >> PAGE_SHIFT), Protection);
    *MiDebugPte = TempPte;
    MiFlushTbEntryLocal(MiDebugMapping);

    return (PVOID)((ULONG_PTR)MiDebugMapping + (PhysicalAddress & (PAGE_SIZE - 1)));
}

static
VOID
MiDbgUnmapPhysical(VOID)
{
    MI_ERASE_PTE(MiDebugPte);
    MiFlushTbEntryLocal(MiDebugMapping);
}

NTSTATUS
NTAPI
MmDbgCopyMemory(
    _In_ ULONG64 Address,
    _In_ PVOID Buffer,
    _In_ ULONG Size,
    _In_ ULONG Flags)
{
    PHYSICAL_ADDRESS PhysicalAddress;
    PVOID Target;

    if (!MiDebugPte) return STATUS_UNSUCCESSFUL;
    if ((Size > MMDBG_COPY_MAX_SIZE) || (Size & (Size - 1))) return STATUS_INVALID_PARAMETER_3;
    if (((Address & (PAGE_SIZE - 1)) + Size) > PAGE_SIZE) return STATUS_INVALID_PARAMETER_1;

    if (Flags & MMDBG_COPY_PHYSICAL)
    {
        PhysicalAddress.QuadPart = (LONGLONG)Address;
    }
    else
    {
        if (!MmIsAddressValid((PVOID)(ULONG_PTR)Address)) return STATUS_UNSUCCESSFUL;
        PhysicalAddress = MmGetPhysicalAddress((PVOID)(ULONG_PTR)Address);
        Flags &= ~(MMDBG_COPY_UNCACHED | MMDBG_COPY_WRITE_COMBINED);
    }

    Target = MiDbgMapPhysical((ULONG64)PhysicalAddress.QuadPart, Flags);

    if (Flags & MMDBG_COPY_WRITE)
    {
        RtlCopyMemory(Target, Buffer, Size);
    }
    else
    {
        RtlCopyMemory(Buffer, Target, Size);
    }

    MiDbgUnmapPhysical();
    return STATUS_SUCCESS;
}

/* DIAGNOSTICS ***************************************************************/

VOID
NTAPI
MmDumpPfnDatabase(
    _In_ BOOLEAN StatusOnly)
{
    UNREFERENCED_PARAMETER(StatusOnly);

    DbgPrint("Mm: %Iu pages, %Iu available (zeroed %Iu, free %Iu, standby %Iu), modified %Iu, bad %Iu\n",
             MmNumberOfPhysicalPages,
             MmAvailablePages,
             MmZeroedPageListHead.Total,
             MmFreePageListHead.Total,
             MmStandbyPageListHead.Total,
             MmModifiedPageListHead.Total,
             MmBadPageListHead.Total);
    DbgPrint("Mm: commit %Iu / %Iu pages, resident available %Iu\n",
             MmTotalCommittedPages,
             MmTotalCommitLimit,
             MmResidentAvailablePages);
}

/* EOF */
