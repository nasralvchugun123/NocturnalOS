/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Copying memory between address spaces
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Data moves through a kernel buffer: attach to the source, copy in, attach
 * to the target, copy out. Faults on either side are handled normally.
 */

/* GLOBALS *******************************************************************/

#define MI_COPY_STACK_BUFFER                512
#define MI_COPY_POOL_BUFFER                 (64 * _1KB)

/* COPY **********************************************************************/

NTSTATUS
NTAPI
MmCopyVirtualMemory(
    _In_ PEPROCESS SourceProcess,
    _In_ PVOID SourceAddress,
    _In_ PEPROCESS TargetProcess,
    _Out_ PVOID TargetAddress,
    _In_ SIZE_T BufferSize,
    _In_ KPROCESSOR_MODE PreviousMode,
    _Out_ PSIZE_T ReturnSize)
{
    UCHAR StackBuffer[MI_COPY_STACK_BUFFER];
    PUCHAR Buffer;
    SIZE_T Remaining, Chunk, Copied = 0;
    KAPC_STATE ApcState;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN FailedInSource = FALSE;

    *ReturnSize = 0;
    if (!BufferSize) return STATUS_SUCCESS;

    if (BufferSize <= MI_COPY_STACK_BUFFER)
    {
        Buffer = StackBuffer;
        Chunk = MI_COPY_STACK_BUFFER;
    }
    else
    {
        Chunk = min(BufferSize, MI_COPY_POOL_BUFFER);
        Buffer = ExAllocatePoolWithTag(NonPagedPool, Chunk, TAG_MM);
        if (!Buffer) return STATUS_INSUFFICIENT_RESOURCES;
    }

    Remaining = BufferSize;
    while (Remaining)
    {
        SIZE_T ThisChunk = min(Remaining, Chunk);

        KeStackAttachProcess(&SourceProcess->Pcb, &ApcState);
        _SEH2_TRY
        {
            if ((Copied == 0) && (PreviousMode != KernelMode))
            {
                ProbeForRead(SourceAddress, BufferSize, sizeof(CHAR));
            }
            RtlCopyMemory(Buffer, (PUCHAR)SourceAddress + Copied, ThisChunk);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
            FailedInSource = TRUE;
        }
        _SEH2_END;
        KeUnstackDetachProcess(&ApcState);

        if (!NT_SUCCESS(Status)) break;

        KeStackAttachProcess(&TargetProcess->Pcb, &ApcState);
        _SEH2_TRY
        {
            if ((Copied == 0) && (PreviousMode != KernelMode))
            {
                ProbeForWrite(TargetAddress, BufferSize, sizeof(CHAR));
            }
            RtlCopyMemory((PUCHAR)TargetAddress + Copied, Buffer, ThisChunk);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        KeUnstackDetachProcess(&ApcState);

        if (!NT_SUCCESS(Status)) break;

        Copied += ThisChunk;
        Remaining -= ThisChunk;
    }

    if (Buffer != StackBuffer) ExFreePoolWithTag(Buffer, TAG_MM);

    *ReturnSize = Copied;
    if (!NT_SUCCESS(Status) && Copied) Status = STATUS_PARTIAL_COPY;
    UNREFERENCED_PARAMETER(FailedInSource);
    return Status;
}

/* SYSTEM SERVICES ***********************************************************/

static
NTSTATUS
MiReadWriteVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID BaseAddress,
    _In_ PVOID Buffer,
    _In_ SIZE_T NumberOfBytes,
    _Out_opt_ PSIZE_T NumberOfBytesCopied,
    _In_ BOOLEAN Write)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    PEPROCESS Process;
    SIZE_T Copied = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    if (PreviousMode != KernelMode)
    {
        if ((((ULONG_PTR)BaseAddress + NumberOfBytes) < (ULONG_PTR)BaseAddress) ||
            (((ULONG_PTR)Buffer + NumberOfBytes) < (ULONG_PTR)Buffer) ||
            (((ULONG_PTR)BaseAddress + NumberOfBytes) > MmUserProbeAddress) ||
            (((ULONG_PTR)Buffer + NumberOfBytes) > MmUserProbeAddress))
        {
            return STATUS_ACCESS_VIOLATION;
        }

        _SEH2_TRY
        {
            if (NumberOfBytesCopied) ProbeForWriteSize_t(NumberOfBytesCopied);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

    if (NumberOfBytes)
    {
        Status = ObReferenceObjectByHandle(ProcessHandle,
                                           Write ? PROCESS_VM_WRITE : PROCESS_VM_READ,
                                           PsProcessType,
                                           PreviousMode,
                                           (PVOID *)&Process,
                                           NULL);
        if (NT_SUCCESS(Status))
        {
            if (Write)
            {
                Status = MmCopyVirtualMemory(PsGetCurrentProcess(), Buffer, Process, BaseAddress,
                                             NumberOfBytes, PreviousMode, &Copied);
            }
            else
            {
                Status = MmCopyVirtualMemory(Process, BaseAddress, PsGetCurrentProcess(), Buffer,
                                             NumberOfBytes, PreviousMode, &Copied);
            }
            ObDereferenceObject(Process);
        }
    }

    if (NumberOfBytesCopied)
    {
        _SEH2_TRY
        {
            *NumberOfBytesCopied = Copied;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
        }
        _SEH2_END;
    }

    return Status;
}

NTSTATUS
NTAPI
NtReadVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID BaseAddress,
    _Out_ PVOID Buffer,
    _In_ SIZE_T NumberOfBytesToRead,
    _Out_opt_ PSIZE_T NumberOfBytesRead)
{
    return MiReadWriteVirtualMemory(ProcessHandle, BaseAddress, Buffer,
                                    NumberOfBytesToRead, NumberOfBytesRead, FALSE);
}

NTSTATUS
NTAPI
NtWriteVirtualMemory(
    _In_ HANDLE ProcessHandle,
    _In_ PVOID BaseAddress,
    _In_ PVOID Buffer,
    _In_ SIZE_T NumberOfBytesToWrite,
    _Out_opt_ PSIZE_T NumberOfBytesWritten)
{
    return MiReadWriteVirtualMemory(ProcessHandle, BaseAddress, Buffer,
                                    NumberOfBytesToWrite, NumberOfBytesWritten, TRUE);
}

/* EOF */
