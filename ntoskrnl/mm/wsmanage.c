/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Working set manager: aging and trimming under memory pressure
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Every working set that can be trimmed is on the expansion list. The
 * balance set manager calls MmWorkingSetManager once a second and whenever
 * the available page count falls; each pass walks the list once, ages the
 * working sets and takes pages from them according to the pressure.
 */

/* GLOBALS *******************************************************************/

#define MI_AGING_INTERVAL                   4       // passes between agings

static ULONG MiWorkingSetManagerPass;

typedef enum _MI_TRIM_PRESSURE
{
    MiTrimNone,
    MiTrimOverMaximum,
    MiTrimModerate,
    MiTrimHard
} MI_TRIM_PRESSURE;

/* EXPANSION LIST ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeWorkingSetManager(VOID)
{
    MiWorkingSetManagerPass = 0;
}

VOID
NTAPI
MiInsertWorkingSetIntoExpansionList(
    _In_ PMMSUPPORT WsInfo)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&MmExpansionLock, &OldIrql);
    if (!WsInfo->WorkingSetExpansionLinks.Flink)
    {
        InsertTailList(&MmWorkingSetExpansionHead, &WsInfo->WorkingSetExpansionLinks);
    }
    KeReleaseSpinLock(&MmExpansionLock, OldIrql);
}

VOID
NTAPI
MiRemoveWorkingSetFromExpansionList(
    _In_ PMMSUPPORT WsInfo)
{
    LARGE_INTEGER Delay;
    KIRQL OldIrql;

    for (;;)
    {
        KeAcquireSpinLock(&MmExpansionLock, &OldIrql);

        if (!WsInfo->WorkingSetExpansionLinks.Flink)
        {
            KeReleaseSpinLock(&MmExpansionLock, OldIrql);
            return;
        }

        //
        // The manager is working on it: wait until it lets go
        //
        if (!WsInfo->Flags.BeingTrimmed)
        {
            RemoveEntryList(&WsInfo->WorkingSetExpansionLinks);
            WsInfo->WorkingSetExpansionLinks.Flink = NULL;
            WsInfo->WorkingSetExpansionLinks.Blink = NULL;
            KeReleaseSpinLock(&MmExpansionLock, OldIrql);
            return;
        }

        KeReleaseSpinLock(&MmExpansionLock, OldIrql);

        Delay.QuadPart = -10 * 1000;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
}

/* TRIMMING ******************************************************************/

static
MI_TRIM_PRESSURE
MiGetTrimPressure(VOID)
{
    if (MmAvailablePages < MmMinimumFreePages * 2) return MiTrimHard;
    if (MmAvailablePages < MmPlentyFreePages) return MiTrimModerate;
    return MiTrimOverMaximum;
}

static
VOID
MiProcessWorkingSet(
    _In_ PMMSUPPORT WsInfo,
    _In_ MI_TRIM_PRESSURE Pressure,
    _In_ BOOLEAN Age)
{
    ULONG Size, Minimum, Maximum, Reduction = 0, Trimmed;
    ULONG TrimAge = MI_WSLE_MAXIMUM_AGE;

    Size = WsInfo->WorkingSetSize;
    Minimum = WsInfo->MinimumWorkingSetSize;
    Maximum = WsInfo->MaximumWorkingSetSize;

    if (Age) MiAgeWorkingSet(WsInfo);

    switch (Pressure)
    {
        case MiTrimHard:
            //
            // Down to the minimum, recently used pages included if needed
            //
            if (Size > Minimum) Reduction = Size - Minimum;
            TrimAge = 1;
            break;

        case MiTrimModerate:
            if (Size > Maximum)
            {
                Reduction = Size - Maximum;
                TrimAge = 2;
            }
            else if (Size > Minimum)
            {
                Reduction = (Size - Minimum) / 4;
                TrimAge = MI_WSLE_MAXIMUM_AGE;
            }
            break;

        case MiTrimOverMaximum:
            if (Size > Maximum && WsInfo->Flags.MaximumWorkingSetHard)
            {
                Reduction = Size - Maximum;
                TrimAge = 1;
            }
            else if (Size > Maximum * 2)
            {
                Reduction = (Size - Maximum) / 2;
                TrimAge = MI_WSLE_MAXIMUM_AGE;
            }
            break;

        default:
            break;
    }

    if (!Reduction) return;

    Trimmed = MiTrimWorkingSet(Reduction, WsInfo, TrimAge);
    if ((Pressure == MiTrimHard) && (Trimmed < Reduction))
    {
        (VOID)MiTrimWorkingSet(Reduction - Trimmed, WsInfo, 0);
    }

    KeQuerySystemTime(&WsInfo->LastTrimTime);
}

VOID
NTAPI
MmWorkingSetManager(VOID)
{
    PETHREAD Thread = PsGetCurrentThread();
    PLIST_ENTRY Entry;
    PMMSUPPORT WsInfo;
    PEPROCESS Process;
    KAPC_STATE ApcState;
    MI_TRIM_PRESSURE Pressure;
    ULONG Count, i;
    BOOLEAN Age;
    KIRQL OldIrql;

    if (!MiInitializationComplete) return;

    Pressure = MiGetTrimPressure();
    Age = ((++MiWorkingSetManagerPass % MI_AGING_INTERVAL) == 0);

    //
    // Nothing to age and memory is plentiful: nothing to do
    //
    if (!Age && (Pressure == MiTrimOverMaximum)) return;

    KeAcquireSpinLock(&MmExpansionLock, &OldIrql);
    Count = 0;
    for (Entry = MmWorkingSetExpansionHead.Flink; Entry != &MmWorkingSetExpansionHead; Entry = Entry->Flink)
    {
        Count++;
    }
    KeReleaseSpinLock(&MmExpansionLock, OldIrql);

    for (i = 0; i < Count; i++)
    {
        //
        // Take the head, rotate it to the tail, and mark it busy
        //
        KeAcquireSpinLock(&MmExpansionLock, &OldIrql);
        if (IsListEmpty(&MmWorkingSetExpansionHead))
        {
            KeReleaseSpinLock(&MmExpansionLock, OldIrql);
            break;
        }

        Entry = RemoveHeadList(&MmWorkingSetExpansionHead);
        InsertTailList(&MmWorkingSetExpansionHead, Entry);
        WsInfo = CONTAINING_RECORD(Entry, MMSUPPORT, WorkingSetExpansionLinks);
        if (WsInfo->Flags.BeingTrimmed)
        {
            KeReleaseSpinLock(&MmExpansionLock, OldIrql);
            continue;
        }
        WsInfo->Flags.BeingTrimmed = 1;
        KeReleaseSpinLock(&MmExpansionLock, OldIrql);

        if (MI_IS_SYSTEM_WORKING_SET(WsInfo))
        {
            MiLockWorkingSet(Thread, WsInfo);
            MiProcessWorkingSet(WsInfo, Pressure, Age);
            MiUnlockWorkingSet(Thread, WsInfo);
        }
        else
        {
            Process = CONTAINING_RECORD(WsInfo, EPROCESS, Vm);
            if (!Process->VmDeleted && WsInfo->VmWorkingSetList)
            {
                KeStackAttachProcess(&Process->Pcb, &ApcState);
                MiLockWorkingSet(Thread, WsInfo);
                MiProcessWorkingSet(WsInfo, Pressure, Age);
                MiUnlockWorkingSet(Thread, WsInfo);
                KeUnstackDetachProcess(&ApcState);
            }
        }

        KeAcquireSpinLock(&MmExpansionLock, &OldIrql);
        WsInfo->Flags.BeingTrimmed = 0;
        KeReleaseSpinLock(&MmExpansionLock, OldIrql);

        //
        // Enough memory again: stop taking pages
        //
        if ((Pressure != MiTrimOverMaximum) && (MmAvailablePages > MmPlentyFreePages) && !Age) break;
    }

    //
    // Dirty pages come back through the modified writer
    //
    if ((MmModifiedPageListHead.Total > MmModifiedPageMinimum) &&
        (Pressure != MiTrimOverMaximum) && MiModifiedWriterActive)
    {
        MiSignalModifiedWriter();
    }
}

/* SYSTEM WIDE OPERATIONS ****************************************************/

VOID
NTAPI
MiTrimAllSystemPageableMemory(VOID)
{
    PETHREAD Thread = PsGetCurrentThread();

    if (!MmSystemCacheWs.VmWorkingSetList) return;

    MiLockWorkingSet(Thread, &MmSystemCacheWs);
    MiEmptyWorkingSet(&MmSystemCacheWs);
    MiUnlockWorkingSet(Thread, &MmSystemCacheWs);
}

ULONG
NTAPI
MmTrimAllSystemPageableMemory(
    _In_ ULONG PurgeTransitionList)
{
    UNREFERENCED_PARAMETER(PurgeTransitionList);
    MiTrimAllSystemPageableMemory();
    return 0;
}

NTSTATUS
NTAPI
MmAdjustWorkingSetSize(
    _In_ SIZE_T WorkingSetMinimumInBytes,
    _In_ SIZE_T WorkingSetMaximumInBytes,
    _In_ ULONG SystemCache,
    _In_ BOOLEAN IncreaseOkay)
{
    PETHREAD Thread = PsGetCurrentThread();
    PMMSUPPORT WsInfo;
    ULONG Minimum, Maximum;

    UNREFERENCED_PARAMETER(IncreaseOkay);

    WsInfo = SystemCache ? &MmSystemCacheWs : &PsGetCurrentProcess()->Vm;
    if (!WsInfo->VmWorkingSetList) return STATUS_SUCCESS;

    MiLockWorkingSet(Thread, WsInfo);

    //
    // (-1, -1) empties the working set
    //
    if ((WorkingSetMinimumInBytes == (SIZE_T)-1) && (WorkingSetMaximumInBytes == (SIZE_T)-1))
    {
        MiEmptyWorkingSet(WsInfo);
        MiUnlockWorkingSet(Thread, WsInfo);
        return STATUS_SUCCESS;
    }

    Minimum = WorkingSetMinimumInBytes ? (ULONG)(WorkingSetMinimumInBytes >> PAGE_SHIFT)
                                       : WsInfo->MinimumWorkingSetSize;
    Maximum = WorkingSetMaximumInBytes ? (ULONG)(WorkingSetMaximumInBytes >> PAGE_SHIFT)
                                       : WsInfo->MaximumWorkingSetSize;

    if (Minimum < MI_MINIMUM_WORKING_SET) Minimum = MI_MINIMUM_WORKING_SET;
    if (Maximum < Minimum) Maximum = Minimum;

    if (Minimum > (MmResidentAvailablePages / 2))
    {
        MiUnlockWorkingSet(Thread, WsInfo);
        return STATUS_BAD_WORKING_SET_LIMIT;
    }

    WsInfo->MinimumWorkingSetSize = Minimum;
    WsInfo->MaximumWorkingSetSize = Maximum;

    if (WsInfo->WorkingSetSize > Maximum)
    {
        (VOID)MiTrimWorkingSet(WsInfo->WorkingSetSize - Maximum, WsInfo, 0);
    }

    MiUnlockWorkingSet(Thread, WsInfo);
    return STATUS_SUCCESS;
}

/* EOF */
