/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Virtual memory reservation and commitment
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A reservation with MEM_COMMIT creates a VAD with MemCommit set: its PTEs
 * stay empty and every page resolves as demand zero with the VAD protection.
 * Committing inside a plain reservation writes demand zero PTEs. Pages
 * decommitted out of a MemCommit VAD carry the decommitted PTE.
 */

/* GLOBALS *******************************************************************/

#define MI_ALLOCATION_GRANULARITY           _64K

/* HELPERS *******************************************************************/

static
BOOLEAN
MiIsCopyOnWriteProtection(
    _In_ ULONG ProtectionMask)
{
    return ((ProtectionMask & MM_PROTECT_ACCESS) == MM_WRITECOPY) ||
           ((ProtectionMask & MM_PROTECT_ACCESS) == MM_EXECUTE_WRITECOPY);
}

//
// Commit the prototype PTEs behind a view of a paging file backed section
//
static
NTSTATUS
MiCommitViewPages(
    _In_ PMMVAD Vad,
    _In_ ULONG_PTR StartVpn,
    _In_ ULONG_PTR EndVpn)
{
    PCONTROL_AREA ControlArea = Vad->ControlArea;
    PSEGMENT Segment;
    PMMPTE ProtoPte;
    ULONG_PTR Vpn;
    SIZE_T Needed = 0;
    KIRQL OldIrql;

    if (!ControlArea || ControlArea->u.Flags.Image || ControlArea->FilePointer)
    {
        //
        // Image and file views are committed by their files
        //
        return STATUS_SUCCESS;
    }

    Segment = ControlArea->Segment;

    KeAcquireGuardedMutex(&MmSectionCommitMutex);

    for (Vpn = StartVpn; Vpn <= EndVpn; Vpn++)
    {
        ProtoPte = MiGetProtoPteAddress(Vad, Vpn);
        if (ProtoPte && (ProtoPte->u.Long == 0)) Needed++;
    }

    if (Needed)
    {
        if (!MiChargeCommitment(Needed, NULL))
        {
            KeReleaseGuardedMutex(&MmSectionCommitMutex);
            return STATUS_COMMITMENT_LIMIT;
        }

        OldIrql = MiAcquirePfnLock();
        for (Vpn = StartVpn; Vpn <= EndVpn; Vpn++)
        {
            ProtoPte = MiGetProtoPteAddress(Vad, Vpn);
            if (ProtoPte && (ProtoPte->u.Long == 0))
            {
                MI_WRITE_INVALID_PTE(ProtoPte, Segment->SegmentPteTemplate);
            }
        }
        MiReleasePfnLock(OldIrql);

        Segment->NumberOfCommittedPages += (ULONG)Needed;
        InterlockedExchangeAddSizeT(&MmSharedCommit, Needed);
        MiTrackCommit(MmCommitPageFileBacked, (SSIZE_T)Needed);
    }

    KeReleaseGuardedMutex(&MmSectionCommitMutex);
    return STATUS_SUCCESS;
}

//
// Commit inside a private reservation; called with the address space locked.
// Pages that were committed already keep their PTEs: ChangeProtection tells
// the caller that some of them have a different protection to apply.
//
static
NTSTATUS
MiCommitPrivatePages(
    _In_ PEPROCESS Process,
    _In_ PMMVAD Vad,
    _In_ ULONG_PTR StartingAddress,
    _In_ ULONG_PTR EndingAddress,
    _In_ ULONG ProtectionMask,
    _Out_ PBOOLEAN ChangeProtection)
{
    PETHREAD Thread = PsGetCurrentThread();
    ULONG_PTR Va;
    PMMPTE PointerPte;
    MMPTE TempPte, NewPte;
    SIZE_T Needed = 0;
    NTSTATUS Status;
    BOOLEAN MemCommit = (BOOLEAN)Vad->u.VadFlags.MemCommit;

    *ChangeProtection = FALSE;
    MI_MAKE_DEMAND_ZERO_PTE(&NewPte, ProtectionMask);

    MiLockProcessWorkingSet(Process, Thread);

    //
    // Count what is not committed yet
    //
    for (Va = StartingAddress; Va <= EndingAddress; Va += PAGE_SIZE)
    {
        if (!MiIsPdeForAddressValid((PVOID)Va))
        {
            if (!MemCommit) Needed++;
            continue;
        }

        PointerPte = MiGetPteAddress((PVOID)Va);
        TempPte = *PointerPte;
        if (TempPte.u.Long == MmDecommittedPte.u.Long) Needed++;
        else if (TempPte.u.Long == 0)
        {
            if (!MemCommit) Needed++;
        }
        else if (!*ChangeProtection && (MiGetPageProtection(PointerPte) != ProtectionMask))
        {
            *ChangeProtection = TRUE;
        }
    }

    if (Needed)
    {
        Status = MiChargeProcessCommitment(Process, Needed, MmCommitPrivate);
        if (!NT_SUCCESS(Status))
        {
            MiUnlockProcessWorkingSet(Process, Thread);
            return Status;
        }
        Vad->u.VadFlags.CommitCharge += Needed;
    }

    for (Va = StartingAddress; Va <= EndingAddress; Va += PAGE_SIZE)
    {
        PointerPte = MiGetPteAddress((PVOID)Va);

        if (!MiIsPdeForAddressValid((PVOID)Va))
        {
            //
            // A MemCommit VAD needs no PTE unless the protection differs
            //
            if (MemCommit && (ProtectionMask == MI_GET_VAD_PROTECTION(Vad)))
            {
                Va = ALIGN_DOWN_BY(Va, PDE_MAPPED_VA) + PDE_MAPPED_VA - PAGE_SIZE;
                continue;
            }

            Status = MiMakePageTablesExist((PVOID)Va, Process);
            if (!NT_SUCCESS(Status))
            {
                MiUnlockProcessWorkingSet(Process, Thread);
                return Status;
            }
        }

        TempPte = *PointerPte;
        if (TempPte.u.Long == 0)
        {
            if (MemCommit && (ProtectionMask == MI_GET_VAD_PROTECTION(Vad))) continue;
            MiIncrementPageTableReferences((PVOID)Va);
            MI_WRITE_INVALID_PTE(PointerPte, NewPte);
        }
        else if (TempPte.u.Long == MmDecommittedPte.u.Long)
        {
            MI_WRITE_INVALID_PTE(PointerPte, NewPte);
        }
    }

    MiUnlockProcessWorkingSet(Process, Thread);
    return STATUS_SUCCESS;
}

/* ALLOCATION ****************************************************************/

NTSTATUS
NTAPI
MiAllocateVirtualMemory(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _Inout_ PSIZE_T RegionSize,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect)
{
    ULONG ProtectionMask, OldProtect;
    ULONG_PTR StartingAddress, EndingAddress;
    SIZE_T Size, Pages;
    PMMVAD Vad;
    PVOID Base;
    NTSTATUS Status;
    BOOLEAN ChangeProtection = FALSE;

    ProtectionMask = MiMakeProtectionMask(Protect);
    if (ProtectionMask == MM_INVALID_PROTECTION) return STATUS_INVALID_PAGE_PROTECTION;

    Size = *RegionSize;

    if ((AllocationType & MEM_RESERVE) || ((AllocationType & MEM_COMMIT) && !*BaseAddress))
    {
        //
        // New reservation
        //
        if (MiIsCopyOnWriteProtection(ProtectionMask)) return STATUS_INVALID_PAGE_PROTECTION;
        if (AllocationType & (MEM_PHYSICAL | MEM_LARGE_PAGES)) return STATUS_NOT_SUPPORTED;

        if (*BaseAddress)
        {
            StartingAddress = ALIGN_DOWN_BY((ULONG_PTR)*BaseAddress, MI_ALLOCATION_GRANULARITY);
            EndingAddress = (((ULONG_PTR)*BaseAddress + Size - 1) | (PAGE_SIZE - 1));
            if (EndingAddress < StartingAddress) return STATUS_INVALID_PARAMETER;
            Size = EndingAddress - StartingAddress + 1;

            //
            // Keep the caller's (non-null) address: a request at 4 means the
            // range starting at 0, not "anywhere"
            //
            Base = *BaseAddress;
        }
        else
        {
            Size = ROUND_TO_PAGES(Size);
            Base = NULL;
        }

        Pages = Size >> PAGE_SHIFT;

        Vad = MiAllocateVad(FALSE);
        if (!Vad) return STATUS_INSUFFICIENT_RESOURCES;

        Vad->u.VadFlags.PrivateMemory = 1;
        Vad->u.VadFlags.Protection = ProtectionMask;
        if (AllocationType & MEM_WRITE_WATCH) Vad->u.VadFlags.VadType = VadWriteWatch;

        if (AllocationType & MEM_COMMIT)
        {
            Status = MiChargeProcessCommitment(Process, Pages, MmCommitPrivate);
            if (!NT_SUCCESS(Status))
            {
                MiFreeVad(Vad);
                return Status;
            }

            Vad->u.VadFlags.MemCommit = 1;
            Vad->u.VadFlags.CommitCharge = Pages;
        }

        MiLockProcessAddressSpace(Process);

        if (Process->VmDeleted)
        {
            Status = STATUS_PROCESS_IS_TERMINATING;
        }
        else
        {
            Status = MiInsertVadAtAddress(Process,
                                          Vad,
                                          &Base,
                                          Size,
                                          ZeroBits,
                                          MI_ALLOCATION_GRANULARITY,
                                          AllocationType);
        }

        MiUnlockProcessAddressSpace(Process);

        if (!NT_SUCCESS(Status))
        {
            if (AllocationType & MEM_COMMIT) MiReturnProcessCommitment(Process, Pages, MmCommitPrivate);
            MiFreeVad(Vad);
            return Status;
        }

        *BaseAddress = Base;
        *RegionSize = Size;
        return STATUS_SUCCESS;
    }

    //
    // Commit or reset inside an existing reservation
    //
    StartingAddress = (ULONG_PTR)PAGE_ALIGN(*BaseAddress);
    EndingAddress = (((ULONG_PTR)*BaseAddress + Size - 1) | (PAGE_SIZE - 1));
    if (!Size || (EndingAddress < StartingAddress)) return STATUS_INVALID_PARAMETER;

    MiLockProcessAddressSpace(Process);

    Vad = MiLocateVad(Process, (PVOID)StartingAddress);
    if (!Vad || (EndingAddress > (ULONG_PTR)MI_VAD_END_VA(Vad)))
    {
        MiUnlockProcessAddressSpace(Process);
        return STATUS_CONFLICTING_ADDRESSES;
    }

    if (AllocationType & MEM_RESET)
    {
        //
        // Advisory: the pages keep their contents until trimmed
        //
        Status = STATUS_SUCCESS;
    }
    else if (!Vad->u.VadFlags.PrivateMemory)
    {
        Status = MiCommitViewPages(Vad,
                                   StartingAddress >> PAGE_SHIFT,
                                   EndingAddress >> PAGE_SHIFT);
    }
    else if ((Vad->u.VadFlags.VadType == VadDevicePhysicalMemory) ||
             (Vad->u.VadFlags.VadType == VadAwe) ||
             MiIsCopyOnWriteProtection(ProtectionMask))
    {
        Status = STATUS_CONFLICTING_ADDRESSES;
    }
    else
    {
        Status = MiCommitPrivatePages(Process, Vad, StartingAddress, EndingAddress,
                                      ProtectionMask, &ChangeProtection);
    }

    MiUnlockProcessAddressSpace(Process);

    if (NT_SUCCESS(Status))
    {
        *BaseAddress = (PVOID)StartingAddress;
        *RegionSize = EndingAddress - StartingAddress + 1;

        //
        // Committing over committed pages gives them the new protection
        // (JIT code made executable this way, a stack guard re-armed). The
        // commit itself stands even if this fails.
        //
        if (ChangeProtection)
        {
            Base = (PVOID)StartingAddress;
            Size = EndingAddress - StartingAddress + 1;
            (VOID)MiProtectVirtualMemory(Process, &Base, &Size, Protect, &OldProtect);
        }
    }

    return Status;
}

/* SYSTEM SERVICE ************************************************************/

NTSTATUS
NTAPI
NtAllocateVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *UBaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _Inout_ PSIZE_T URegionSize,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PEPROCESS Process;
    PVOID BaseAddress;
    SIZE_T RegionSize;
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;
    NTSTATUS Status;

    if (!(AllocationType & (MEM_COMMIT | MEM_RESERVE | MEM_RESET))) return STATUS_INVALID_PARAMETER_5;
    if (AllocationType & ~(MEM_COMMIT | MEM_RESERVE | MEM_RESET | MEM_TOP_DOWN |
                           MEM_WRITE_WATCH | MEM_PHYSICAL | MEM_LARGE_PAGES))
    {
        return STATUS_INVALID_PARAMETER_5;
    }
    if ((AllocationType & MEM_RESET) && (AllocationType != MEM_RESET)) return STATUS_INVALID_PARAMETER_5;
    if ((AllocationType & MEM_WRITE_WATCH) && !(AllocationType & MEM_RESERVE)) return STATUS_INVALID_PARAMETER_5;
    if ((ZeroBits > 21) && (ZeroBits < 32)) return STATUS_INVALID_PARAMETER_3;

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode)
        {
            ProbeForWritePointer(UBaseAddress);
            ProbeForWriteSize_t(URegionSize);
        }
        BaseAddress = *UBaseAddress;
        RegionSize = *URegionSize;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if (BaseAddress && ((ULONG_PTR)BaseAddress > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS)) return STATUS_INVALID_PARAMETER_2;
    if (!RegionSize) return STATUS_INVALID_PARAMETER_4;
    if (RegionSize > ((ULONG_PTR)MI_HIGHEST_VAD_ADDRESS - (ULONG_PTR)BaseAddress)) return STATUS_INVALID_PARAMETER_4;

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

    Status = MiAllocateVirtualMemory(Process, &BaseAddress, ZeroBits, &RegionSize, AllocationType, Protect);

    if (Attached) KeUnstackDetachProcess(&ApcState);
    ObDereferenceObject(Process);

    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            *UBaseAddress = BaseAddress;
            *URegionSize = RegionSize;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    return Status;
}

/* EOF */
