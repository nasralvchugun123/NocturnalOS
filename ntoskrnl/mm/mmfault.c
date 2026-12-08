/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Page fault entry point and page table creation
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* PAGE TABLE CREATION *******************************************************/

//
// Make one paging structure entry valid with a zeroed table page. Called with
// the working set lock of the address space held.
//
static
NTSTATUS
MiMakeTableEntryValid(
    _In_ PMMPTE PointerEntry,
    _In_opt_ PEPROCESS Process,
    _In_ BOOLEAN UserMapping,
    _In_ BOOLEAN LeafTable)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1, ParentPfn;
    MMPTE TempPte;
    KIRQL OldIrql;

    if (MI_IS_PTE_VALID(*PointerEntry)) return STATUS_SUCCESS;

    OldIrql = MiAcquirePfnLock();
    while (MiEnsureAvailablePageOrWait(Process, OldIrql))
    {
        NOTHING;
    }

    if (MI_IS_PTE_VALID(*PointerEntry))
    {
        MiReleasePfnLock(OldIrql);
        return STATUS_SUCCESS;
    }

    MI_WRITE_INVALID_PTE(PointerEntry, DemandZeroPde);

    PageFrameIndex = MiRemoveZeroPage(Process ? MI_GET_NEXT_PROCESS_COLOR(Process) : MI_GET_NEXT_COLOR());
    MiInitializePfn(PageFrameIndex, PointerEntry, TRUE);

    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    Pfn1->u4.Usage = MiPfnUsagePageTable;
    Pfn1->UsedPageTableEntries = 0;

    //
    // One more non-empty entry in the parent table
    //
    ParentPfn = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerEntry)));
    if (ParentPfn) ParentPfn->UsedPageTableEntries++;

    MI_MAKE_VALID_PDE(&TempPte, PageFrameIndex, UserMapping);
    MI_WRITE_VALID_PTE(PointerEntry, TempPte);

    MiReleasePfnLock(OldIrql);

    //
    // Leaf page tables of user space are charged to the process
    //
    if (LeafTable && UserMapping && Process)
    {
        (VOID)MiChargeProcessCommitment(Process, 1, MmCommitPageTables);
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MiMakePdeExistAndMakeValid(
    _In_ PMMPTE PointerPde,
    _In_ PEPROCESS TargetProcess,
    _In_ BOOLEAN UserMapping)
{
    PMMPTE PointerPpe, PointerPxe;
    NTSTATUS Status;

    PointerPpe = MiGetPteAddress(PointerPde);
    PointerPxe = MiGetPteAddress(PointerPpe);

    Status = MiMakeTableEntryValid(PointerPxe, TargetProcess, UserMapping, FALSE);
    if (!NT_SUCCESS(Status)) return Status;

    Status = MiMakeTableEntryValid(PointerPpe, TargetProcess, UserMapping, FALSE);
    if (!NT_SUCCESS(Status)) return Status;

    return MiMakeTableEntryValid(PointerPde, TargetProcess, UserMapping, TRUE);
}

NTSTATUS
NTAPI
MiMakePageTablesExist(
    _In_ PVOID VirtualAddress,
    _In_opt_ PEPROCESS Process)
{
    //
    // Shared system space has its own page directory filler; user space and
    // hyperspace belong to the address space
    //
    if (!MI_IS_USER_ADDRESS(VirtualAddress) && !MI_IS_HYPERSPACE_ADDRESS(VirtualAddress))
    {
        return MiFillSystemPageDirectory(VirtualAddress, PAGE_SIZE);
    }

    if (MiIsPdeForAddressValid(VirtualAddress)) return STATUS_SUCCESS;

    return MiMakePdeExistAndMakeValid(MiGetPdeAddress(VirtualAddress),
                                      Process,
                                      MI_IS_USER_ADDRESS(VirtualAddress));
}

/* FAULT HELPERS *************************************************************/

static
BOOLEAN
MiIsAddressMapped(
    _In_ PVOID VirtualAddress)
{
    if (!MI_IS_PTE_VALID(*MiGetPxeAddress(VirtualAddress))) return FALSE;
    if (!MI_IS_PTE_VALID(*MiGetPpeAddress(VirtualAddress))) return FALSE;
    if (!MI_IS_PTE_VALID(*MiGetPdeAddress(VirtualAddress))) return FALSE;
    if (MiGetPdeAddress(VirtualAddress)->u.Long & MM_PTE_LARGE_PAGE_MASK) return TRUE;
    return MI_IS_PTE_VALID(*MiGetPteAddress(VirtualAddress));
}

//
// The PTE is valid: decide whether the access is allowed (stale TB entry on
// this processor) or a protection violation
//
static
NTSTATUS
MiCheckValidPteAccess(
    _In_ ULONG FaultCode,
    _In_ PVOID Address,
    _In_ MMPTE TempPte,
    _In_ KPROCESSOR_MODE Mode)
{
    if (MI_IS_WRITE_ACCESS(FaultCode) && !(TempPte.u.Long & MM_PTE_WRITE_MASK))
    {
        if (TempPte.u.Long & MM_PTE_COPY_ON_WRITE_MASK) return STATUS_PENDING;
        return STATUS_ACCESS_VIOLATION;
    }

    if (MI_IS_INSTRUCTION_FETCH(FaultCode) && (TempPte.u.Long & MM_PTE_NO_EXECUTE_MASK))
    {
        return STATUS_ACCESS_VIOLATION;
    }

    if ((Mode == UserMode) && !(TempPte.u.Long & MM_PTE_OWNER_MASK))
    {
        return STATUS_ACCESS_VIOLATION;
    }

    //
    // Another processor changed the PTE after this one cached it
    //
    MiFlushTbEntryLocal(Address);
    return STATUS_SUCCESS;
}

DECLSPEC_NORETURN
static
VOID
MiBugCheckHighIrqlFault(
    _In_ ULONG FaultCode,
    _In_ PVOID Address,
    _In_opt_ PVOID TrapInformation)
{
    PKTRAP_FRAME TrapFrame = (PKTRAP_FRAME)TrapInformation;

    KeBugCheckEx(IRQL_NOT_LESS_OR_EQUAL,
                 (ULONG_PTR)Address,
                 KeGetCurrentIrql(),
                 (FaultCode & (MI_FAULT_WRITE | MI_FAULT_INSTRUCTION)) >> 1,
                 TrapFrame ? TrapFrame->Rip : 0);
}

/* SYSTEM SPACE FAULTS *******************************************************/

static
NTSTATUS
MiSystemFault(
    _In_ ULONG FaultCode,
    _In_ PVOID Address,
    _In_opt_ PVOID TrapInformation)
{
    PETHREAD Thread = PsGetCurrentThread();
    PMMSUPPORT WsInfo = &MmSystemCacheWs;
    PMMPTE PointerPte;
    MMPTE TempPte;
    NTSTATUS Status;
    ULONG Protection;

    if (!MI_IS_PTE_VALID(*MiGetPxeAddress(Address)) ||
        !MI_IS_PTE_VALID(*MiGetPpeAddress(Address)) ||
        !MI_IS_PTE_VALID(*MiGetPdeAddress(Address)))
    {
        if (KeGetCurrentIrql() > APC_LEVEL) MiBugCheckHighIrqlFault(FaultCode, Address, TrapInformation);
        return STATUS_ACCESS_VIOLATION;
    }

    if (MiGetPdeAddress(Address)->u.Long & MM_PTE_LARGE_PAGE_MASK)
    {
        TempPte = *MiGetPdeAddress(Address);
        Status = MiCheckValidPteAccess(FaultCode, Address, TempPte, KernelMode);
        return (Status == STATUS_PENDING) ? STATUS_ACCESS_VIOLATION : Status;
    }

    PointerPte = MiGetPteAddress(Address);
    TempPte = *PointerPte;

    if (MI_IS_PTE_VALID(TempPte))
    {
        Status = MiCheckValidPteAccess(FaultCode, Address, TempPte, KernelMode);
        if (Status != STATUS_PENDING) return Status;
    }
    else if ((TempPte.u.Long == 0) && !MiCheckSystemViewPte(Address, PointerPte))
    {
        if (KeGetCurrentIrql() > APC_LEVEL) MiBugCheckHighIrqlFault(FaultCode, Address, TrapInformation);
        return STATUS_ACCESS_VIOLATION;
    }

    //
    // Pageable system memory. Nothing pageable may be touched above APC level.
    //
    if (KeGetCurrentIrql() > APC_LEVEL) MiBugCheckHighIrqlFault(FaultCode, Address, TrapInformation);

    if (MiIsWorkingSetOwner(Thread, WsInfo))
    {
        KeBugCheckEx(MEMORY_MANAGEMENT, 0x7, (ULONG_PTR)Address, FaultCode, (ULONG_PTR)WsInfo);
    }

    MiLockWorkingSet(Thread, WsInfo);
    WsInfo->PageFaultCount++;

    TempPte = *PointerPte;
    if (MI_IS_PTE_VALID(TempPte))
    {
        Status = MiCheckValidPteAccess(FaultCode, Address, TempPte, KernelMode);
        if (Status == STATUS_PENDING)
        {
            Status = MiEnsureFreeWsle(WsInfo) ? MiCopyOnWrite(Address, PointerPte, WsInfo) : STATUS_NO_MEMORY;
        }
    }
    else if (TempPte.u.Long == 0)
    {
        Status = STATUS_ACCESS_VIOLATION;
    }
    else
    {
        if (MI_IS_PTE_PROTOTYPE(TempPte)) Protection = MI_GET_PROTECTION_FROM_PROTO_PTE(PointerPte);
        else Protection = MI_GET_PROTECTION_FROM_SOFT_PTE(PointerPte);

        Status = MiAccessCheck(PointerPte,
                               MI_IS_WRITE_ACCESS(FaultCode),
                               KernelMode,
                               Protection,
                               MI_IS_INSTRUCTION_FETCH(FaultCode));
        if (NT_SUCCESS(Status))
        {
            Status = MiDispatchFault(FaultCode, Address, PointerPte, NULL, FALSE, NULL, WsInfo, NULL);
        }
    }

    MiUnlockWorkingSet(Thread, WsInfo);
    return Status;
}

/* USER SPACE FAULTS *********************************************************/

static
NTSTATUS
MiUserFault(
    _In_ ULONG FaultCode,
    _In_ PVOID Address,
    _In_ KPROCESSOR_MODE Mode,
    _In_opt_ PVOID TrapInformation)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PETHREAD Thread = PsGetCurrentThread();
    PMMSUPPORT WsInfo = &Process->Vm;
    PMMPTE PointerPte, ProtoPte;
    PMMVAD Vad;
    MMPTE TempPte;
    ULONG ProtectCode;
    NTSTATUS Status;
    BOOLEAN WriteFault, ExecuteFault;

    UNREFERENCED_PARAMETER(TrapInformation);

    WriteFault = MI_IS_WRITE_ACCESS(FaultCode);
    ExecuteFault = MI_IS_INSTRUCTION_FETCH(FaultCode);

    if (KeGetCurrentIrql() > APC_LEVEL)
    {
        if (MiIsAddressMapped(Address))
        {
            TempPte = *MiGetPteAddress(Address);
            Status = MiCheckValidPteAccess(FaultCode, Address, TempPte, Mode);
            if (Status == STATUS_SUCCESS) return Status;
        }
        MiBugCheckHighIrqlFault(FaultCode, Address, TrapInformation);
    }

    if (Process->VmDeleted || !WsInfo->VmWorkingSetList) return STATUS_ACCESS_VIOLATION;

    if (MiIsWorkingSetOwner(Thread, WsInfo))
    {
        //
        // The fault path itself touched user memory: recursion would deadlock
        //
        KeBugCheckEx(MEMORY_MANAGEMENT, 0x8, (ULONG_PTR)Address, FaultCode, (ULONG_PTR)Process);
    }

    MiLockProcessWorkingSet(Process, Thread);
    WsInfo->PageFaultCount++;

    //
    // Page tables first: they only exist where a VAD needed them
    //
    if (!MiIsPdeForAddressValid(Address))
    {
        ProtoPte = MiCheckVirtualAddress(Address, &ProtectCode, &Vad);
        if (!Vad || (!ProtoPte && MI_IS_PROTECTION_NOACCESS(ProtectCode)))
        {
            Status = STATUS_ACCESS_VIOLATION;
            goto Exit;
        }

        Status = MiMakePageTablesExist(Address, Process);
        if (!NT_SUCCESS(Status)) goto Exit;
    }

    PointerPte = MiGetPteAddress(Address);
    TempPte = *PointerPte;

    if (MI_IS_PTE_VALID(TempPte))
    {
        Status = MiCheckValidPteAccess(FaultCode, Address, TempPte, Mode);
        if (Status == STATUS_PENDING)
        {
            Status = MiEnsureFreeWsle(WsInfo) ? MiCopyOnWrite(Address, PointerPte, WsInfo) : STATUS_NO_MEMORY;
        }
        goto Exit;
    }

    if (TempPte.u.Long == 0)
    {
        //
        // Never touched: the VAD describes the page
        //
        ProtoPte = MiCheckVirtualAddress(Address, &ProtectCode, &Vad);
        if (!Vad || MI_IS_PROTECTION_NOACCESS(ProtectCode) || MI_IS_PROTECTION_DECOMMIT(ProtectCode))
        {
            Status = STATUS_ACCESS_VIOLATION;
            goto Exit;
        }

        if (ProtoPte)
        {
            MI_MAKE_PROTOTYPE_PTE(&TempPte, ProtoPte, ProtectCode);
        }
        else
        {
            MI_MAKE_DEMAND_ZERO_PTE(&TempPte, ProtectCode);
        }

        MiIncrementPageTableReferences(Address);
        MI_WRITE_INVALID_PTE(PointerPte, TempPte);
    }
    else if (MI_IS_PTE_LOOKUP_NEEDED(TempPte))
    {
        ProtoPte = MiCheckVirtualAddress(Address, &ProtectCode, &Vad);
        if (!ProtoPte)
        {
            Status = STATUS_ACCESS_VIOLATION;
            goto Exit;
        }

        MI_MAKE_PROTOTYPE_PTE(&TempPte, ProtoPte, MI_GET_PROTECTION_FROM_PROTO_PTE(PointerPte));
        MI_WRITE_INVALID_PTE(PointerPte, TempPte);
    }

    //
    // Check the access against the protection the PTE carries
    //
    if (MI_IS_PTE_PROTOTYPE(TempPte))
    {
        ProtectCode = MI_GET_PROTECTION_FROM_PROTO_PTE(PointerPte);
    }
    else
    {
        ProtectCode = MI_GET_PROTECTION_FROM_SOFT_PTE(PointerPte);
    }

    Status = MiAccessCheck(PointerPte, WriteFault, Mode, ProtectCode, ExecuteFault);
    if (!NT_SUCCESS(Status)) goto Exit;

    Status = MiDispatchFault(FaultCode, Address, PointerPte, NULL, FALSE, Process, WsInfo, NULL);

Exit:
    MiUnlockProcessWorkingSet(Process, Thread);

    if (Status == STATUS_GUARD_PAGE_VIOLATION)
    {
        //
        // The guard is gone; for a thread stack move it down a page
        //
        Status = MiCheckForUserStackOverflow(Address);
    }

    return Status;
}

/* ENTRY POINT ***************************************************************/

NTSTATUS
NTAPI
MmAccessFault(
    _In_ ULONG FaultCode,
    _In_ PVOID Address,
    _In_ KPROCESSOR_MODE Mode,
    _In_ PVOID TrapInformation)
{
    PETHREAD Thread;
    LARGE_INTEGER Delay;
    NTSTATUS Status;

    InterlockedIncrement((PLONG)&MmPageFaultCount);

    if (!MI_IS_USER_ADDRESS(Address))
    {
        if (Mode == UserMode) return STATUS_ACCESS_VIOLATION;
        Status = MiSystemFault(FaultCode, Address, TrapInformation);
    }
    else
    {
        Thread = PsGetCurrentThread();
        Thread->ActiveFaultCount++;
        Status = MiUserFault(FaultCode, Address, Mode, TrapInformation);
        Thread->ActiveFaultCount--;
    }

    //
    // Out of working set entries or pool for an in-page block: give the
    // trimmer and the writers a moment, then let the access fault again
    //
    if ((Status == STATUS_NO_MEMORY) || (Status == STATUS_INSUFFICIENT_RESOURCES))
    {
        if (KeGetCurrentIrql() < DISPATCH_LEVEL)
        {
            KeSetEvent(&MmWorkingSetManagerEvent, IO_NO_INCREMENT, FALSE);
            Delay.QuadPart = -10 * 1000 * 10;
            KeDelayExecutionThread(KernelMode, FALSE, &Delay);
            Status = STATUS_SUCCESS;
        }
    }

    return Status;
}

/* EOF */
