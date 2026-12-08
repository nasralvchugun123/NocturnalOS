/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Write watch services
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Write watch regions report every committed page as written. That is the
 * conservative answer: a garbage collector scans a little more, but never
 * misses a store.
 */

#ifndef WRITE_WATCH_FLAG_RESET
#define WRITE_WATCH_FLAG_RESET              0x01
#endif

/* SYSTEM SERVICES ***********************************************************/

static
NTSTATUS
MiReferenceWriteWatchRegion(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID BaseAddress,
    _In_ SIZE_T RegionSize,
    _Out_ PEPROCESS *ProcessOut)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PEPROCESS Process;
    NTSTATUS Status;

    if (!RegionSize || ((ULONG_PTR)BaseAddress > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS) ||
        (RegionSize > ((ULONG_PTR)MI_HIGHEST_VAD_ADDRESS - (ULONG_PTR)BaseAddress)))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = ObReferenceObjectByHandle(ProcessHandle,
                                       PROCESS_VM_OPERATION,
                                       PsProcessType,
                                       PreviousMode,
                                       (PVOID *)&Process,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    *ProcessOut = Process;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NtGetWriteWatch(
    _In_ HANDLE ProcessHandle,
    _In_ ULONG Flags,
    _In_ PVOID BaseAddress,
    _In_ SIZE_T RegionSize,
    _In_ PVOID *UserAddressArray,
    _Out_ PULONG_PTR EntriesInUserAddressArray,
    _Out_ PULONG Granularity)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    ULONG_PTR Va, End, Capacity, Count = 0;
    PEPROCESS Process;
    PMMVAD Vad;
    KAPC_STATE ApcState;
    NTSTATUS Status;

    if (Flags & ~WRITE_WATCH_FLAG_RESET) return STATUS_INVALID_PARAMETER_2;

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode)
        {
            ProbeForWrite(EntriesInUserAddressArray, sizeof(ULONG_PTR), sizeof(ULONG_PTR));
            ProbeForWriteUlong(Granularity);
        }
        Capacity = *EntriesInUserAddressArray;
        if (PreviousMode != KernelMode)
        {
            ProbeForWrite(UserAddressArray, Capacity * sizeof(PVOID), sizeof(PVOID));
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    Status = MiReferenceWriteWatchRegion(ProcessHandle, BaseAddress, RegionSize, &Process);
    if (!NT_SUCCESS(Status)) return Status;

    KeStackAttachProcess(&Process->Pcb, &ApcState);
    MiLockProcessAddressSpace(Process);

    Va = (ULONG_PTR)PAGE_ALIGN(BaseAddress);
    End = ((ULONG_PTR)BaseAddress + RegionSize - 1) | (PAGE_SIZE - 1);

    Vad = MiLocateVad(Process, (PVOID)Va);
    if (!Vad || (Vad->u.VadFlags.VadType != VadWriteWatch) || (End > (ULONG_PTR)MI_VAD_END_VA(Vad)))
    {
        Status = STATUS_INVALID_PARAMETER_1;
    }
    else
    {
        _SEH2_TRY
        {
            for (; (Va <= End) && (Count < Capacity); Va += PAGE_SIZE)
            {
                UserAddressArray[Count++] = (PVOID)Va;
            }
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    MiUnlockProcessAddressSpace(Process);
    KeUnstackDetachProcess(&ApcState);
    ObDereferenceObject(Process);

    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            *EntriesInUserAddressArray = Count;
            *Granularity = PAGE_SIZE;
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
NtResetWriteWatch(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID BaseAddress,
    _In_ SIZE_T RegionSize)
{
    PEPROCESS Process;
    PMMVAD Vad;
    KAPC_STATE ApcState;
    NTSTATUS Status;

    Status = MiReferenceWriteWatchRegion(ProcessHandle, BaseAddress, RegionSize, &Process);
    if (!NT_SUCCESS(Status)) return Status;

    KeStackAttachProcess(&Process->Pcb, &ApcState);
    MiLockProcessAddressSpace(Process);

    Vad = MiLocateVad(Process, BaseAddress);
    if (!Vad || (Vad->u.VadFlags.VadType != VadWriteWatch)) Status = STATUS_INVALID_PARAMETER_1;

    MiUnlockProcessAddressSpace(Process);
    KeUnstackDetachProcess(&ApcState);
    ObDereferenceObject(Process);
    return Status;
}

/* EOF */
