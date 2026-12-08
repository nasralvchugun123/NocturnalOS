/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Page protection changes and queries
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* PROTECTION OF A PTE *******************************************************/

//
// Current protection of a non-empty user PTE; working set lock held
//
ULONG
NTAPI
MiGetPageProtection(
    _In_ PMMPTE PointerPte)
{
    MMPTE TempPte = *PointerPte;
    PMMPFN Pfn1;
    PMMWSL Wsl;
    WSLE_NUMBER Index;
    PVOID Va;

    if (MI_IS_PTE_VALID(TempPte))
    {
        Pfn1 = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(&TempPte));
        if (!Pfn1)
        {
            return (TempPte.u.Long & MM_PTE_WRITE_MASK) ? MM_READWRITE : MM_READONLY;
        }

        if (!Pfn1->u3.e1.PrototypePte)
        {
            return MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte);
        }

        Va = MiGetVirtualAddressMappedByPte(PointerPte);
        Wsl = MI_IS_USER_ADDRESS(Va) ? PsGetCurrentProcess()->Vm.VmWorkingSetList : MmSystemCacheWorkingSetList;
        Index = MiLocateWsle(Va, Wsl, MI_WSLE_LIST_END);
        if (Index != MI_WSLE_LIST_END)
        {
            return (ULONG)((Wsl->Wsle[Index].u1.Long & MI_WSLE_PROTECTION_MASK) >> MI_WSLE_PROTECTION_SHIFT);
        }

        return MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte);
    }

    if (MI_IS_PTE_PROTOTYPE(TempPte)) return MI_GET_PROTECTION_FROM_PROTO_PTE(PointerPte);
    return MI_GET_PROTECTION_FROM_SOFT_PTE(PointerPte);
}

//
// Apply ProtectionMask to one user PTE that holds a committed page. Returns
// TRUE if a valid translation changed and the TB needs a flush.
//
static
BOOLEAN
MiSetPteProtection(
    _In_ PEPROCESS Process,
    _In_ PMMPTE PointerPte,
    _In_ PVOID Va,
    _In_ ULONG ProtectionMask)
{
    PMMWSL Wsl = Process->Vm.VmWorkingSetList;
    MMPTE TempPte, NewPte;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    WSLE_NUMBER Index;
    KIRQL OldIrql;

    TempPte = *PointerPte;

    if (MI_IS_PTE_VALID(TempPte))
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
        Pfn1 = MiGetPfnEntry(PageFrameIndex);
        if (!Pfn1) return FALSE;

        Index = MiLocateWsle(Va, Wsl, Pfn1->u3.e1.PrototypePte ? MI_WSLE_LIST_END : Pfn1->u1.WsIndex);

        OldIrql = MiAcquirePfnLock();

        if (!Pfn1->u3.e1.PrototypePte)
        {
            //
            // Private copies are never copy-on-write
            //
            ProtectionMask = MI_MAKE_PROTECTION_NOT_COPY(ProtectionMask);
            Pfn1->OriginalPte.u.Long = (Pfn1->OriginalPte.u.Long & ~MM_PTE_PROTECTION_MASK) |
                                       ((ULONG64)ProtectionMask << MM_PTE_PROTECTION_SHIFT);
        }

        if (Index != MI_WSLE_LIST_END)
        {
            Wsl->Wsle[Index].u1.Long = (Wsl->Wsle[Index].u1.Long & ~MI_WSLE_PROTECTION_MASK) |
                                       MI_WSLE_PROTECTION(ProtectionMask);
        }

        MiReleasePfnLock(OldIrql);

        //
        // No access and guard pages cannot stay valid
        //
        if (MI_IS_PROTECTION_NOACCESS(ProtectionMask) || MI_IS_PROTECTION_GUARD(ProtectionMask))
        {
            if ((Index != MI_WSLE_LIST_END) && MiFreeWsle(Index, &Process->Vm, PointerPte)) return FALSE;
        }

        MI_MAKE_VALID_PTE(&NewPte, PageFrameIndex, ProtectionMask & ~MM_GUARD_PAGE, TRUE);
        NewPte.u.Long |= TempPte.u.Long & (MM_PTE_ACCESS_MASK | MM_PTE_DIRTY_MASK);
        if (!(NewPte.u.Long & MM_PTE_WRITE_MASK)) NewPte.u.Long &= ~MM_PTE_DIRTY_MASK;

        //
        // Keep the dirty state the old translation may have produced
        //
        TempPte = MI_CAPTURE_AND_CLEAR_PTE(PointerPte, NewPte);
        if (TempPte.u.Long & MM_PTE_DIRTY_MASK) Pfn1->u3.e1.Modified = 1;
        return TRUE;
    }

    if (MI_IS_PTE_TRANSITION(TempPte))
    {
        ProtectionMask = MI_MAKE_PROTECTION_NOT_COPY(ProtectionMask);

        OldIrql = MiAcquirePfnLock();

        //
        // The frame may have left standby for another use since the PTE was
        // read; the PTE then holds the backing store and is handled below
        //
        TempPte = *PointerPte;
        if (MI_IS_PTE_TRANSITION(TempPte))
        {
            PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
            Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

            MI_MAKE_TRANSITION_PTE(&NewPte, PageFrameIndex, ProtectionMask);
            MI_WRITE_INVALID_PTE(PointerPte, NewPte);
            Pfn1->OriginalPte.u.Long = (Pfn1->OriginalPte.u.Long & ~MM_PTE_PROTECTION_MASK) |
                                       ((ULONG64)ProtectionMask << MM_PTE_PROTECTION_SHIFT);
            MiReleasePfnLock(OldIrql);
            return FALSE;
        }

        MiReleasePfnLock(OldIrql);
        if (TempPte.u.Long == 0) return FALSE;
    }

    if (MI_IS_PTE_PROTOTYPE(TempPte))
    {
        MI_MAKE_PROTOTYPE_PTE(&NewPte, MI_GET_PROTO_ADDRESS(&TempPte), ProtectionMask);
        MI_WRITE_INVALID_PTE(PointerPte, NewPte);
        return FALSE;
    }

    //
    // Demand zero or paging file: the software protection field
    //
    NewPte.u.Long = (TempPte.u.Long & ~MM_PTE_PROTECTION_MASK) |
                    ((ULONG64)MI_MAKE_PROTECTION_NOT_COPY(ProtectionMask) << MM_PTE_PROTECTION_SHIFT);
    MI_WRITE_INVALID_PTE(PointerPte, NewPte);
    return FALSE;
}

/* PROTECTION CHANGE *********************************************************/

NTSTATUS
NTAPI
MiProtectVirtualMemory(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T NumberOfBytesToProtect,
    _In_ ULONG NewAccessProtection,
    _Out_ PULONG OldAccessProtection)
{
    PETHREAD Thread = PsGetCurrentThread();
    ULONG_PTR StartingAddress, EndingAddress, Va;
    ULONG ProtectionMask, OldProtect = MM_NOACCESS;
    PMMVAD Vad;
    PMMPTE PointerPte, ProtoPte;
    MMPTE TempPte;
    ULONG FlushCount = 0;
    BOOLEAN First = TRUE;
    NTSTATUS Status = STATUS_SUCCESS;

    ProtectionMask = MiMakeProtectionMask(NewAccessProtection);
    if (ProtectionMask == MM_INVALID_PROTECTION) return STATUS_INVALID_PAGE_PROTECTION;

    StartingAddress = (ULONG_PTR)PAGE_ALIGN(*BaseAddress);
    EndingAddress = ((ULONG_PTR)*BaseAddress + *NumberOfBytesToProtect - 1) | (PAGE_SIZE - 1);
    if (EndingAddress < StartingAddress) return STATUS_INVALID_PARAMETER;

    MiLockProcessAddressSpace(Process);

    if (Process->VmDeleted)
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
        goto Exit;
    }

    Vad = MiLocateVad(Process, (PVOID)StartingAddress);
    if (!Vad || (EndingAddress > (ULONG_PTR)MI_VAD_END_VA(Vad)))
    {
        Status = STATUS_CONFLICTING_ADDRESSES;
        goto Exit;
    }

    if (Vad->u.VadFlags.NoChange ||
        (Vad->u.VadFlags.VadType == VadDevicePhysicalMemory) ||
        (Vad->u.VadFlags.VadType == VadAwe))
    {
        Status = STATUS_INVALID_PAGE_PROTECTION;
        goto Exit;
    }

    if (Vad->u.VadFlags.PrivateMemory)
    {
        if ((ProtectionMask & MM_PROTECT_ACCESS) == MM_WRITECOPY ||
            (ProtectionMask & MM_PROTECT_ACCESS) == MM_EXECUTE_WRITECOPY)
        {
            Status = STATUS_INVALID_PAGE_PROTECTION;
            goto Exit;
        }
    }
    else
    {
        //
        // Image views and write-copy views never get the shared page
        // writable. The loader asks for PAGE_READWRITE to apply relocations
        // and to fill the IAT; that has to land in private copies, or every
        // process mapping the image (and the next one to load it) would run
        // the patched page.
        //
        if (Vad->u2.VadFlags2.CopyOnWrite) ProtectionMask = MI_MAKE_PROTECTION_COPY(ProtectionMask);

        //
        // Data views may not exceed what the section allows
        //
        if (Vad->ControlArea && !Vad->ControlArea->u.Flags.Image &&
            !MiIsProtectionCompatible(MiProtectionToWin32(MI_GET_VAD_PROTECTION(Vad)) |
                                      (MI_IS_PROTECTION_WRITABLE(MI_GET_VAD_PROTECTION(Vad)) ? PAGE_WRITECOPY : 0),
                                      MiProtectionToWin32(ProtectionMask)))
        {
            Status = STATUS_SECTION_PROTECTION;
            goto Exit;
        }
    }

    MiLockProcessWorkingSet(Process, Thread);

    //
    // Every page must be committed
    //
    for (Va = StartingAddress; Va <= EndingAddress; Va += PAGE_SIZE)
    {
        TempPte.u.Long = MiIsPdeForAddressValid((PVOID)Va) ? MiGetPteAddress((PVOID)Va)->u.Long : 0;

        if (TempPte.u.Long == MmDecommittedPte.u.Long) Status = STATUS_NOT_COMMITTED;
        else if (TempPte.u.Long == 0)
        {
            if (Vad->u.VadFlags.PrivateMemory)
            {
                if (!Vad->u.VadFlags.MemCommit) Status = STATUS_NOT_COMMITTED;
            }
            else
            {
                ProtoPte = MiGetProtoPteAddress(Vad, Va >> PAGE_SHIFT);
                if (!ProtoPte || (ProtoPte->u.Long == 0)) Status = STATUS_NOT_COMMITTED;
            }
        }

        if (!NT_SUCCESS(Status))
        {
            MiUnlockProcessWorkingSet(Process, Thread);
            goto Exit;
        }

        if (First)
        {
            OldProtect = TempPte.u.Long ? MiGetPageProtection(MiGetPteAddress((PVOID)Va))
                                        : MI_GET_VAD_PROTECTION(Vad);
            if (!TempPte.u.Long && !Vad->u.VadFlags.PrivateMemory &&
                Vad->ControlArea && Vad->ControlArea->u.Flags.Image)
            {
                ProtoPte = MiGetProtoPteAddress(Vad, Va >> PAGE_SHIFT);
                OldProtect = ProtoPte ? MI_GET_PROTECTION_FROM_SOFT_PTE(ProtoPte) : OldProtect;
            }
            First = FALSE;
        }
    }

    //
    // Rewrite the PTEs, creating explicit ones where the VAD spoke for them
    //
    for (Va = StartingAddress; Va <= EndingAddress; Va += PAGE_SIZE)
    {
        Status = MiMakePageTablesExist((PVOID)Va, Process);
        if (!NT_SUCCESS(Status)) break;

        PointerPte = MiGetPteAddress((PVOID)Va);
        if (PointerPte->u.Long == 0)
        {
            if (Vad->u.VadFlags.PrivateMemory)
            {
                MI_MAKE_DEMAND_ZERO_PTE(&TempPte, ProtectionMask);
            }
            else
            {
                ProtoPte = MiGetProtoPteAddress(Vad, Va >> PAGE_SHIFT);
                MI_MAKE_PROTOTYPE_PTE(&TempPte, ProtoPte, ProtectionMask);
            }

            MiIncrementPageTableReferences((PVOID)Va);
            MI_WRITE_INVALID_PTE(PointerPte, TempPte);
            continue;
        }

        if (MiSetPteProtection(Process, PointerPte, (PVOID)Va, ProtectionMask))
        {
            if (++FlushCount <= MI_FLUSH_RANGE_THRESHOLD) MiFlushTbEntry((PVOID)Va);
        }
    }

    if (FlushCount > MI_FLUSH_RANGE_THRESHOLD) MiFlushProcessTb();

    MiUnlockProcessWorkingSet(Process, Thread);

    if (NT_SUCCESS(Status))
    {
        *OldAccessProtection = MiProtectionToWin32(OldProtect);
        *BaseAddress = (PVOID)StartingAddress;
        *NumberOfBytesToProtect = EndingAddress - StartingAddress + 1;
    }

Exit:
    MiUnlockProcessAddressSpace(Process);
    return Status;
}

/* SYSTEM SERVICES ***********************************************************/

NTSTATUS
NTAPI
NtProtectVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *UnsafeBaseAddress,
    _Inout_ SIZE_T *UnsafeNumberOfBytesToProtect,
    _In_ ULONG NewAccessProtection,
    _Out_ PULONG UnsafeOldAccessProtection)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PEPROCESS Process;
    PVOID BaseAddress;
    SIZE_T NumberOfBytes;
    ULONG OldProtect = 0;
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;
    NTSTATUS Status;

    if (MiMakeProtectionMask(NewAccessProtection) == MM_INVALID_PROTECTION)
    {
        return STATUS_INVALID_PAGE_PROTECTION;
    }

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode)
        {
            ProbeForWritePointer(UnsafeBaseAddress);
            ProbeForWriteSize_t(UnsafeNumberOfBytesToProtect);
            ProbeForWriteUlong(UnsafeOldAccessProtection);
        }
        BaseAddress = *UnsafeBaseAddress;
        NumberOfBytes = *UnsafeNumberOfBytesToProtect;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if ((ULONG_PTR)BaseAddress > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS) return STATUS_INVALID_PARAMETER_2;
    if (!NumberOfBytes || (NumberOfBytes > ((ULONG_PTR)MI_HIGHEST_VAD_ADDRESS - (ULONG_PTR)BaseAddress)))
    {
        return STATUS_INVALID_PARAMETER_3;
    }

    if (ProcessHandle == NtCurrentProcess())
    {
        Process = PsGetCurrentProcess();
        ObReferenceObject(Process);
    }
    else
    {
        Status = ObReferenceObjectByHandle(ProcessHandle,
                                           PROCESS_VM_OPERATION,
                                           PsProcessType,
                                           PreviousMode,
                                           (PVOID *)&Process,
                                           NULL);
        if (!NT_SUCCESS(Status)) return Status;
    }

    if (Process != PsGetCurrentProcess())
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Attached = TRUE;
    }

    Status = MiProtectVirtualMemory(Process, &BaseAddress, &NumberOfBytes, NewAccessProtection, &OldProtect);

    if (Attached) KeUnstackDetachProcess(&ApcState);
    ObDereferenceObject(Process);

    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            *UnsafeOldAccessProtection = OldProtect;
            *UnsafeBaseAddress = BaseAddress;
            *UnsafeNumberOfBytesToProtect = NumberOfBytes;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    return Status;
}

NTSTATUS
NTAPI
NtFlushInstructionCache(
    _In_ HANDLE ProcessHandle,
    _In_opt_ PVOID BaseAddress,
    _In_ SIZE_T FlushSize)
{
    UNREFERENCED_PARAMETER(ProcessHandle);
    UNREFERENCED_PARAMETER(BaseAddress);
    UNREFERENCED_PARAMETER(FlushSize);

    //
    // x86 keeps instruction caches coherent with stores
    //
    return STATUS_SUCCESS;
}

/* EOF */
