/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Release and decommitment of private virtual memory
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* HELPERS *******************************************************************/

//
// Committed pages of a private VAD inside [Start, End]. Called with the
// working set lock held.
//
static
SIZE_T
MiCalculatePageCommitment(
    _In_ ULONG_PTR StartingAddress,
    _In_ ULONG_PTR EndingAddress,
    _In_ PMMVAD Vad)
{
    ULONG_PTR Va;
    MMPTE TempPte;
    SIZE_T Committed = 0;
    BOOLEAN MemCommit = (BOOLEAN)Vad->u.VadFlags.MemCommit;

    for (Va = StartingAddress; Va <= EndingAddress; Va += PAGE_SIZE)
    {
        if (!MiIsPdeForAddressValid((PVOID)Va))
        {
            if (MemCommit)
            {
                Committed += (min(ALIGN_DOWN_BY(Va, PDE_MAPPED_VA) + PDE_MAPPED_VA - 1, EndingAddress) - Va) / PAGE_SIZE + 1;
            }
            Va = ALIGN_DOWN_BY(Va, PDE_MAPPED_VA) + PDE_MAPPED_VA - PAGE_SIZE;
            if (Va + PAGE_SIZE < Va) break;
            continue;
        }

        TempPte = *MiGetPteAddress((PVOID)Va);
        if (TempPte.u.Long == MmDecommittedPte.u.Long) continue;
        if (MemCommit || TempPte.u.Long) Committed++;
    }

    return min(Committed, (SIZE_T)Vad->u.VadFlags.CommitCharge);
}

/* RELEASE AND DECOMMIT ******************************************************/

NTSTATUS
NTAPI
MiFreeVirtualMemory(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T RegionSize,
    _In_ ULONG FreeType)
{
    PETHREAD Thread = PsGetCurrentThread();
    ULONG_PTR StartingAddress, EndingAddress;
    PMMVAD Vad, NewVad;
    SIZE_T Released, Size = *RegionSize;
    NTSTATUS Status = STATUS_SUCCESS;

    StartingAddress = (ULONG_PTR)PAGE_ALIGN(*BaseAddress);
    EndingAddress = Size ? (((ULONG_PTR)*BaseAddress + Size - 1) | (PAGE_SIZE - 1)) : 0;

    MiLockProcessAddressSpace(Process);

    if (Process->VmDeleted)
    {
        Status = STATUS_PROCESS_IS_TERMINATING;
        goto Exit;
    }

    Vad = MiLocateVad(Process, (PVOID)StartingAddress);
    if (!Vad)
    {
        Status = STATUS_MEMORY_NOT_ALLOCATED;
        goto Exit;
    }

    if (!Size)
    {
        //
        // Size zero means the whole allocation
        //
        if (StartingAddress != (ULONG_PTR)MI_VAD_START_VA(Vad))
        {
            Status = STATUS_FREE_VM_NOT_AT_BASE;
            goto Exit;
        }
        EndingAddress = (ULONG_PTR)MI_VAD_END_VA(Vad);
    }

    if (EndingAddress > (ULONG_PTR)MI_VAD_END_VA(Vad))
    {
        Status = STATUS_UNABLE_TO_FREE_VM;
        goto Exit;
    }

    if (!Vad->u.VadFlags.PrivateMemory)
    {
        Status = (FreeType & MEM_RELEASE) ? STATUS_UNABLE_TO_DELETE_SECTION : STATUS_UNABLE_TO_DECOMMIT_VM;
        goto Exit;
    }

    if (Vad->u.VadFlags.NoChange)
    {
        Status = STATUS_INVALID_PAGE_PROTECTION;
        goto Exit;
    }

    if (FreeType & MEM_DECOMMIT)
    {
        MiLockProcessWorkingSet(Process, Thread);
        Released = MiDecommitPages((PVOID)StartingAddress,
                                   MiGetPteAddress((PVOID)EndingAddress),
                                   Process,
                                   Vad);
        MiUnlockProcessWorkingSet(Process, Thread);

        Released = min(Released, (SIZE_T)Vad->u.VadFlags.CommitCharge);
        Vad->u.VadFlags.CommitCharge -= Released;
        MiReturnProcessCommitment(Process, Released, MmCommitPrivate);
        goto Done;
    }

    //
    // MEM_RELEASE: the whole VAD, its head, its tail, or a hole in the middle
    //
    if ((StartingAddress == (ULONG_PTR)MI_VAD_START_VA(Vad)) &&
        (EndingAddress == (ULONG_PTR)MI_VAD_END_VA(Vad)))
    {
        MiRemoveVad(Vad, Process);

        MiLockProcessWorkingSet(Process, Thread);
        MiDeleteVirtualAddresses(StartingAddress, EndingAddress, Vad);
        MiUnlockProcessWorkingSet(Process, Thread);

        if (Vad->u.VadFlags.CommitCharge)
        {
            MiReturnProcessCommitment(Process, Vad->u.VadFlags.CommitCharge, MmCommitPrivate);
        }

        MiFreeVad(Vad);
        goto Done;
    }

    NewVad = NULL;
    if ((StartingAddress != (ULONG_PTR)MI_VAD_START_VA(Vad)) &&
        (EndingAddress != (ULONG_PTR)MI_VAD_END_VA(Vad)))
    {
        NewVad = MiAllocateVad(FALSE);
        if (!NewVad)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Exit;
        }
    }

    MiLockProcessWorkingSet(Process, Thread);

    Released = MiCalculatePageCommitment(StartingAddress, EndingAddress, Vad);
    MiDeleteVirtualAddresses(StartingAddress, EndingAddress, Vad);

    if (StartingAddress == (ULONG_PTR)MI_VAD_START_VA(Vad))
    {
        Vad->StartingVpn = (EndingAddress + 1) >> PAGE_SHIFT;
    }
    else if (EndingAddress == (ULONG_PTR)MI_VAD_END_VA(Vad))
    {
        Vad->EndingVpn = (StartingAddress >> PAGE_SHIFT) - 1;
    }
    else
    {
        //
        // Split: the part above the hole becomes its own VAD
        //
        NewVad->u = Vad->u;
        NewVad->StartingVpn = (EndingAddress + 1) >> PAGE_SHIFT;
        NewVad->EndingVpn = Vad->EndingVpn;
        Vad->EndingVpn = (StartingAddress >> PAGE_SHIFT) - 1;

        NewVad->u.VadFlags.CommitCharge =
            MiCalculatePageCommitment((ULONG_PTR)MI_VAD_START_VA(NewVad),
                                      (ULONG_PTR)MI_VAD_END_VA(NewVad),
                                      NewVad);
    }

    Released = min(Released, (SIZE_T)Vad->u.VadFlags.CommitCharge);
    Vad->u.VadFlags.CommitCharge -= Released;
    if (NewVad)
    {
        NewVad->u.VadFlags.CommitCharge = min(NewVad->u.VadFlags.CommitCharge,
                                              Vad->u.VadFlags.CommitCharge);
        Vad->u.VadFlags.CommitCharge -= NewVad->u.VadFlags.CommitCharge;
    }

    Process->VirtualSize -= EndingAddress - StartingAddress + 1;

    MiUnlockProcessWorkingSet(Process, Thread);

    if (NewVad)
    {
        //
        // Insertion adds the size back; it was never removed for this part
        //
        Process->VirtualSize -= MI_VAD_SIZE_IN_PAGES(NewVad) << PAGE_SHIFT;
        Status = MiInsertVad(NewVad, Process);
        ASSERT(NT_SUCCESS(Status));
    }

    MiReturnProcessCommitment(Process, Released, MmCommitPrivate);

Done:
    *BaseAddress = (PVOID)StartingAddress;
    *RegionSize = EndingAddress - StartingAddress + 1;
    Status = STATUS_SUCCESS;

Exit:
    MiUnlockProcessAddressSpace(Process);
    return Status;
}

/* SYSTEM SERVICE ************************************************************/

NTSTATUS
NTAPI
NtFreeVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *UBaseAddress,
    _Inout_ PSIZE_T URegionSize,
    _In_ ULONG FreeType)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PEPROCESS Process;
    PVOID BaseAddress;
    SIZE_T RegionSize;
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;
    NTSTATUS Status;

    if (!FreeType || (FreeType & ~(MEM_DECOMMIT | MEM_RELEASE)) ||
        ((FreeType & MEM_DECOMMIT) && (FreeType & MEM_RELEASE)))
    {
        return STATUS_INVALID_PARAMETER_4;
    }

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

    if ((ULONG_PTR)BaseAddress > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS) return STATUS_INVALID_PARAMETER_2;
    if (RegionSize > ((ULONG_PTR)MI_HIGHEST_VAD_ADDRESS - (ULONG_PTR)BaseAddress)) return STATUS_INVALID_PARAMETER_3;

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

    Status = MiFreeVirtualMemory(Process, &BaseAddress, &RegionSize, FreeType);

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
