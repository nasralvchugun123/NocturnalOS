/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Locking pages in the working set (VirtualLock)
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* HELPERS *******************************************************************/

//
// Find the working set entry of a resident page, faulting it in if needed.
// Returns with the working set lock held on success.
//
static
WSLE_NUMBER
MiLockResidentPage(
    _In_ PEPROCESS Process,
    _In_ PVOID Va)
{
    PETHREAD Thread = PsGetCurrentThread();
    PMMWSL Wsl = Process->Vm.VmWorkingSetList;
    PMMPTE PointerPte;
    PMMPFN Pfn1;
    WSLE_NUMBER Index;
    NTSTATUS Status;
    ULONG Attempt;

    for (Attempt = 0; Attempt < 16; Attempt++)
    {
        MiLockProcessWorkingSet(Process, Thread);

        if (MiIsPdeForAddressValid(Va))
        {
            PointerPte = MiGetPteAddress(Va);
            if (MI_IS_PTE_VALID(*PointerPte))
            {
                Pfn1 = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(PointerPte));
                if (!Pfn1)
                {
                    MiUnlockProcessWorkingSet(Process, Thread);
                    return MI_WSLE_LIST_END;
                }

                Index = MiLocateWsle(Va, Wsl, Pfn1->u3.e1.PrototypePte ? MI_WSLE_LIST_END : Pfn1->u1.WsIndex);
                if (Index != MI_WSLE_LIST_END) return Index;
            }
        }

        MiUnlockProcessWorkingSet(Process, Thread);

        Status = MmAccessFault(0, Va, KernelMode, NULL);
        if (!NT_SUCCESS(Status)) return MI_WSLE_LIST_END;
    }

    return MI_WSLE_LIST_END;
}

static
NTSTATUS
MiLockUnlockRange(
    _In_ PEPROCESS Process,
    _In_ ULONG_PTR StartingAddress,
    _In_ ULONG_PTR EndingAddress,
    _In_ BOOLEAN Lock)
{
    PETHREAD Thread = PsGetCurrentThread();
    PMMWSL Wsl = Process->Vm.VmWorkingSetList;
    WSLE_NUMBER Index;
    ULONG_PTR Va;
    NTSTATUS Status = STATUS_SUCCESS;

    for (Va = StartingAddress; Va <= EndingAddress; Va += PAGE_SIZE)
    {
        if (Lock)
        {
            Index = MiLockResidentPage(Process, (PVOID)Va);
            if (Index == MI_WSLE_LIST_END) return STATUS_ACCESS_VIOLATION;

            Wsl->Wsle[Index].u1.Long |= MI_WSLE_LOCKED_IN_WS;
            MiUnlockProcessWorkingSet(Process, Thread);
        }
        else
        {
            MiLockProcessWorkingSet(Process, Thread);

            Index = MI_WSLE_LIST_END;
            if (MiIsPdeForAddressValid((PVOID)Va) && MI_IS_PTE_VALID(*MiGetPteAddress((PVOID)Va)))
            {
                Index = MiLocateWsle((PVOID)Va, Wsl, MI_WSLE_LIST_END);
                if (Index == MI_WSLE_LIST_END)
                {
                    PMMPFN Pfn1 = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress((PVOID)Va)));
                    if (Pfn1 && !Pfn1->u3.e1.PrototypePte)
                    {
                        Index = MiLocateWsle((PVOID)Va, Wsl, Pfn1->u1.WsIndex);
                    }
                }
            }

            if ((Index != MI_WSLE_LIST_END) && (Wsl->Wsle[Index].u1.Long & MI_WSLE_LOCKED_IN_WS))
            {
                Wsl->Wsle[Index].u1.Long &= ~(ULONG_PTR)MI_WSLE_LOCKED_IN_WS;
            }
            else
            {
                Status = STATUS_NOT_LOCKED;
            }

            MiUnlockProcessWorkingSet(Process, Thread);
        }
    }

    return Status;
}

/* SYSTEM SERVICES ***********************************************************/

static
NTSTATUS
MiLockUnlockService(
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T NumberOfBytes,
    _In_ ULONG MapType,
    _In_ BOOLEAN Lock)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    ULONG_PTR StartingAddress, EndingAddress;
    PEPROCESS Process;
    PVOID Base;
    SIZE_T Size;
    KAPC_STATE ApcState;
    PMMVAD Vad;
    NTSTATUS Status;

    if (!(MapType & (MAP_PROCESS | MAP_SYSTEM)) || (MapType & ~(MAP_PROCESS | MAP_SYSTEM)))
    {
        return STATUS_INVALID_PARAMETER;
    }

    if ((MapType & MAP_SYSTEM) && (PreviousMode != KernelMode) &&
        !SeSinglePrivilegeCheck(SeLockMemoryPrivilege, PreviousMode))
    {
        return STATUS_PRIVILEGE_NOT_HELD;
    }

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode)
        {
            ProbeForWritePointer(BaseAddress);
            ProbeForWriteSize_t(NumberOfBytes);
        }
        Base = *BaseAddress;
        Size = *NumberOfBytes;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if (!Size || ((ULONG_PTR)Base > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS)) return STATUS_INVALID_PARAMETER;
    if (Size > ((ULONG_PTR)MI_HIGHEST_VAD_ADDRESS - (ULONG_PTR)Base)) return STATUS_INVALID_PARAMETER;

    StartingAddress = (ULONG_PTR)PAGE_ALIGN(Base);
    EndingAddress = ((ULONG_PTR)Base + Size - 1) | (PAGE_SIZE - 1);

    Status = ObReferenceObjectByHandle(ProcessHandle,
                                       PROCESS_VM_OPERATION,
                                       PsProcessType,
                                       PreviousMode,
                                       (PVOID *)&Process,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    KeStackAttachProcess(&Process->Pcb, &ApcState);

    MiLockProcessAddressSpace(Process);
    Vad = MiLocateVad(Process, (PVOID)StartingAddress);
    if (!Vad || (EndingAddress > (ULONG_PTR)MI_VAD_END_VA(Vad)) || Process->VmDeleted)
    {
        Status = Lock ? STATUS_INVALID_PARAMETER : STATUS_NOT_LOCKED;
    }
    else
    {
        Status = MiLockUnlockRange(Process, StartingAddress, EndingAddress, Lock);
    }
    MiUnlockProcessAddressSpace(Process);

    KeUnstackDetachProcess(&ApcState);
    ObDereferenceObject(Process);

    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            *BaseAddress = (PVOID)StartingAddress;
            *NumberOfBytes = EndingAddress - StartingAddress + 1;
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
NtLockVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T NumberOfBytesToLock,
    _In_ ULONG MapType)
{
    return MiLockUnlockService(ProcessHandle, BaseAddress, NumberOfBytesToLock, MapType, TRUE);
}

NTSTATUS
NTAPI
NtUnlockVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T NumberOfBytesToUnlock,
    _In_ ULONG MapType)
{
    return MiLockUnlockService(ProcessHandle, BaseAddress, NumberOfBytesToUnlock, MapType, FALSE);
}

/* EOF */
