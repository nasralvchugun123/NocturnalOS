/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Virtual address descriptor management
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * The VAD tree changes only with both the address creation lock and the
 * working set lock held. The fault path reads it with just the working set
 * lock, the allocation paths with just the address creation lock.
 */

/* ALLOCATION ****************************************************************/

PMMVAD
NTAPI
MiAllocateVad(
    _In_ BOOLEAN LongVad)
{
    PMMVAD Vad;
    SIZE_T Size;

    Size = LongVad ? sizeof(MMVAD_LONG) : sizeof(MMVAD);
    Vad = ExAllocatePoolWithTag(NonPagedPool, Size, LongVad ? TAG_MM_VADL : TAG_MM_VAD);
    if (!Vad) return NULL;

    RtlZeroMemory(Vad, Size);
    if (LongVad) Vad->u2.VadFlags2.LongVad = 1;
    return Vad;
}

VOID
NTAPI
MiFreeVad(
    _In_ PMMVAD Vad)
{
    ExFreePool(Vad);
}

/* LOOKUP ********************************************************************/

PMMVAD
NTAPI
MiLocateVad(
    _In_ PEPROCESS Process,
    _In_ PVOID VirtualAddress)
{
    return (PMMVAD)MiLocateAddressInTree((ULONG_PTR)VirtualAddress >> PAGE_SHIFT,
                                         &Process->VadRoot);
}

PMMVAD
NTAPI
MiLocateAddress(
    _In_ PVOID VirtualAddress)
{
    return MiLocateVad(PsGetCurrentProcess(), VirtualAddress);
}

PMMVAD
NTAPI
MiCheckForConflictingVad(
    _In_ PEPROCESS Process,
    _In_ PVOID StartingAddress,
    _In_ PVOID EndingAddress)
{
    return (PMMVAD)MiCheckForConflictingNode((ULONG_PTR)StartingAddress >> PAGE_SHIFT,
                                             (ULONG_PTR)EndingAddress >> PAGE_SHIFT,
                                             &Process->VadRoot);
}

/* INSERT / REMOVE ***********************************************************/

NTSTATUS
NTAPI
MiInsertVad(
    _In_ PMMVAD Vad,
    _In_ PEPROCESS Process)
{
    PMMADDRESS_NODE Parent = NULL;
    MI_TABLE_SEARCH_RESULT Result;
    PETHREAD Thread = PsGetCurrentThread();
    SIZE_T Size;

    ASSERT(Vad->EndingVpn >= Vad->StartingVpn);

    if (Process->VmDeleted) return STATUS_PROCESS_IS_TERMINATING;

    MiLockProcessWorkingSet(Process, Thread);

    if (MiCheckForConflictingNode(Vad->StartingVpn, Vad->EndingVpn, &Process->VadRoot))
    {
        MiUnlockProcessWorkingSet(Process, Thread);
        return STATUS_CONFLICTING_ADDRESSES;
    }

    Result = MiFindNodeOrParent(&Process->VadRoot, Vad->StartingVpn, &Parent);
    ASSERT(Result != MiTableFoundNode);
    MiInsertNode(&Process->VadRoot, (PMMADDRESS_NODE)Vad, Parent, Result);

    MiUnlockProcessWorkingSet(Process, Thread);

    Size = MI_VAD_SIZE_IN_PAGES(Vad) << PAGE_SHIFT;
    Process->VirtualSize += Size;
    if (Process->VirtualSize > Process->PeakVirtualSize)
    {
        Process->PeakVirtualSize = Process->VirtualSize;
    }

    return STATUS_SUCCESS;
}

VOID
NTAPI
MiRemoveVad(
    _In_ PMMVAD Vad,
    _In_ PEPROCESS Process)
{
    PETHREAD Thread = PsGetCurrentThread();

    MiLockProcessWorkingSet(Process, Thread);
    MiRemoveNode(&Process->VadRoot, (PMMADDRESS_NODE)Vad);
    MiUnlockProcessWorkingSet(Process, Thread);

    if (Process->VadFreeHint == Vad) Process->VadFreeHint = NULL;

    Process->VirtualSize -= MI_VAD_SIZE_IN_PAGES(Vad) << PAGE_SHIFT;
}

/* FREE RANGE SEARCH *********************************************************/

//
// ZeroBits is either a count of high address bits that must be clear, or on
// 64-bit, a mask whose highest set bit gives the limit
//
static
ULONG_PTR
MiGetHighestAddressForZeroBits(
    _In_ ULONG_PTR ZeroBits)
{
    ULONG_PTR Highest = (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS;
    ULONG_PTR Limit;
    ULONG Bit;

    if (!ZeroBits) return Highest;

    if (ZeroBits < 32)
    {
        Limit = MAXULONG_PTR >> ZeroBits;
    }
    else
    {
        Bit = 63;
        while (!(ZeroBits & ((ULONG_PTR)1 << Bit))) Bit--;
        Limit = (Bit == 63) ? MAXULONG_PTR : (((ULONG_PTR)1 << (Bit + 1)) - 1);
    }

    return min(Highest, Limit);
}

NTSTATUS
NTAPI
MiFindEmptyAddressRange(
    _In_ PEPROCESS Process,
    _In_ SIZE_T SizeOfRange,
    _In_ ULONG_PTR Alignment,
    _In_ ULONG_PTR ZeroBits,
    _In_ BOOLEAN TopDown,
    _Out_ PVOID *Base)
{
    ULONG_PTR Highest, Result;
    NTSTATUS Status;

    Highest = MiGetHighestAddressForZeroBits(ZeroBits);
    if (Alignment < PAGE_SIZE) Alignment = PAGE_SIZE;

    if (TopDown)
    {
        Status = MiFindEmptyAddressRangeDownTree(SizeOfRange,
                                                 Highest,
                                                 Alignment,
                                                 &Process->VadRoot,
                                                 (ULONG_PTR)MI_LOWEST_USER_ADDRESS,
                                                 &Result);
    }
    else
    {
        Status = MiFindEmptyAddressRangeInTree(SizeOfRange,
                                               Alignment,
                                               &Process->VadRoot,
                                               (ULONG_PTR)MI_LOWEST_USER_ADDRESS,
                                               Highest,
                                               &Result);
    }

    if (NT_SUCCESS(Status)) *Base = (PVOID)Result;
    return Status;
}

NTSTATUS
NTAPI
MiInsertVadAtAddress(
    _In_ PEPROCESS Process,
    _In_ PMMVAD Vad,
    _Inout_ PVOID *BaseAddress,
    _In_ SIZE_T ViewSize,
    _In_ ULONG_PTR ZeroBits,
    _In_ ULONG_PTR Alignment,
    _In_ ULONG AllocationType)
{
    ULONG_PTR StartingAddress, EndingAddress;
    PVOID Base;
    BOOLEAN TopDown;
    NTSTATUS Status;

    if (Alignment < PAGE_SIZE) Alignment = PAGE_SIZE;
    ViewSize = ROUND_TO_PAGES(ViewSize);
    if (!ViewSize) return STATUS_INVALID_PARAMETER;

    if (*BaseAddress)
    {
        StartingAddress = ALIGN_DOWN_BY((ULONG_PTR)*BaseAddress, Alignment);
        EndingAddress = StartingAddress + ViewSize - 1;

        //
        // An explicit request may reserve the low 64 KB (the null page stays
        // uncommitted and still faults)
        //
        if ((EndingAddress < StartingAddress) ||
            (EndingAddress > (ULONG_PTR)MI_HIGHEST_VAD_ADDRESS) ||
            (EndingAddress > MiGetHighestAddressForZeroBits(ZeroBits)))
        {
            return STATUS_INVALID_PARAMETER;
        }

        if (MiCheckForConflictingVad(Process, (PVOID)StartingAddress, (PVOID)EndingAddress))
        {
            return STATUS_CONFLICTING_ADDRESSES;
        }
    }
    else
    {
        TopDown = ((AllocationType & MEM_TOP_DOWN) != 0) || Process->VmTopDown;
        Status = MiFindEmptyAddressRange(Process, ViewSize, Alignment, ZeroBits, TopDown, &Base);
        if (!NT_SUCCESS(Status)) return STATUS_NO_MEMORY;

        StartingAddress = (ULONG_PTR)Base;
        EndingAddress = StartingAddress + ViewSize - 1;
    }

    Vad->StartingVpn = StartingAddress >> PAGE_SHIFT;
    Vad->EndingVpn = EndingAddress >> PAGE_SHIFT;

    Status = MiInsertVad(Vad, Process);
    if (!NT_SUCCESS(Status)) return Status;

    *BaseAddress = (PVOID)StartingAddress;
    return STATUS_SUCCESS;
}

/* EOF */
