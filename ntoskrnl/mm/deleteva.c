/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Deletion and decommitment of virtual address ranges
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * PTEs are rewritten first, the TB is flushed once per batch, and only then
 * are the frames released: no processor can reach a frame that is already on
 * a free list. Callers hold the working set lock of the address space.
 */

/* GLOBALS *******************************************************************/

#define MI_DELETE_BATCH                     64

typedef struct _MI_DELETE_ENTRY
{
    PVOID VirtualAddress;
    PMMPFN Pfn;
    PFN_NUMBER PageFrameIndex;
    PFN_NUMBER PageTableFrame;              // shared mappings: hardware page table
} MI_DELETE_ENTRY, *PMI_DELETE_ENTRY;

typedef struct _MI_DELETE_BATCH_STATE
{
    ULONG Count;
    BOOLEAN UserRange;
    MI_DELETE_ENTRY Entries[MI_DELETE_BATCH];
} MI_DELETE_BATCH_STATE, *PMI_DELETE_BATCH_STATE;

/* BATCH COMPLETION **********************************************************/

static
VOID
MiFlushDeleteBatch(
    _Inout_ PMI_DELETE_BATCH_STATE Batch)
{
    PMI_DELETE_ENTRY Entry;
    PMMPFN PtePfn;
    KIRQL OldIrql;
    ULONG i;

    if (!Batch->Count) return;

    if (Batch->Count == 1)
    {
        MiFlushTbEntry(Batch->Entries[0].VirtualAddress);
    }
    else if (Batch->UserRange)
    {
        MiFlushProcessTb();
    }
    else if (Batch->Count > MI_FLUSH_RANGE_THRESHOLD)
    {
        MiFlushEntireTb();
    }
    else
    {
        for (i = 0; i < Batch->Count; i++) MiFlushTbEntry(Batch->Entries[i].VirtualAddress);
    }

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Batch->Count; i++)
    {
        Entry = &Batch->Entries[i];

        if (Entry->PageTableFrame)
        {
            //
            // Shared page: one mapping fewer
            //
            PtePfn = MiGetPfnEntry(Entry->PageTableFrame);
            if (PtePfn) MiDecrementShareCount(PtePfn, Entry->PageTableFrame);
            MiDecrementShareCount(Entry->Pfn, Entry->PageFrameIndex);
        }
        else
        {
            //
            // Private page: gone for good
            //
            MiReleaseFrame(Entry->Pfn, Entry->PageFrameIndex);
        }
    }
    MiReleasePfnLock(OldIrql);

    Batch->Count = 0;
}

/* SINGLE PTE ****************************************************************/

//
// Retire the contents of one PTE and replace it with NewPte. Returns FALSE if
// the PTE was empty.
//
static
BOOLEAN
MiDeletePteContents(
    _In_ PMMPTE PointerPte,
    _In_ PVOID VirtualAddress,
    _In_ PMMSUPPORT WsInfo,
    _In_ MMPTE NewPte,
    _In_ BOOLEAN PhysicalView,
    _In_opt_ PEPROCESS Process,
    _Inout_ PMI_DELETE_BATCH_STATE Batch)
{
    MMPTE TempPte, OldPte;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1, PtePfn;
    PMI_DELETE_ENTRY Entry;
    WSLE_NUMBER Index;
    PMMWSL Wsl;
    KIRQL OldIrql;

    TempPte = *PointerPte;
    if (TempPte.u.Long == 0) return FALSE;

    if (MI_IS_PTE_VALID(TempPte))
    {
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
        Pfn1 = MiGetPfnEntry(PageFrameIndex);

        //
        // Device memory and the shared user data page are not tracked
        //
        if (PhysicalView || !Pfn1)
        {
            MI_WRITE_INVALID_PTE(PointerPte, NewPte);
            MiFlushTbEntry(VirtualAddress);
            return TRUE;
        }

        Wsl = MiGetWorkingSetList(WsInfo);
        Index = MiLocateWsle(VirtualAddress,
                             Wsl,
                             Pfn1->u3.e1.PrototypePte ? MI_WSLE_LIST_END : Pfn1->u1.WsIndex);
        if (Index != MI_WSLE_LIST_END)
        {
            MiRemoveWsle(Index, Wsl);
            MiReleaseWsle(Index, WsInfo);
        }
        else if (!Pfn1->u3.e1.PrototypePte)
        {
            KeBugCheckEx(MEMORY_MANAGEMENT, MI_BUGCHECK_WSLE_CORRUPT,
                         (ULONG_PTR)Wsl, (ULONG_PTR)VirtualAddress, 5);
        }

        if (Batch->Count == MI_DELETE_BATCH) MiFlushDeleteBatch(Batch);

        OldIrql = MiAcquirePfnLock();

        OldPte = MI_CAPTURE_AND_CLEAR_PTE(PointerPte, NewPte);
        if (OldPte.u.Long & MM_PTE_DIRTY_MASK) Pfn1->u3.e1.Modified = 1;

        Entry = &Batch->Entries[Batch->Count++];
        Entry->VirtualAddress = VirtualAddress;
        Entry->Pfn = Pfn1;
        Entry->PageFrameIndex = PageFrameIndex;
        Entry->PageTableFrame = Pfn1->u3.e1.PrototypePte ?
                                MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte)) : 0;

        MiReleasePfnLock(OldIrql);

        if (!Pfn1->u3.e1.PrototypePte && Process)
        {
            InterlockedDecrementSizeT(&Process->NumberOfPrivatePages);
        }
        return TRUE;
    }

    if (MI_IS_PTE_TRANSITION(TempPte))
    {
        OldIrql = MiAcquirePfnLock();

        //
        // A standby frame can be reused without our working set lock: the
        // PTE then already holds its backing store again
        //
        TempPte = *PointerPte;
        if (!MI_IS_PTE_TRANSITION(TempPte))
        {
            MiReleasePfnLock(OldIrql);
            goto NotResident;
        }

        //
        // A private page parked on a list, or with I/O in flight
        //
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

        MI_WRITE_INVALID_PTE(PointerPte, NewPte);
        MI_SET_PFN_DELETED(Pfn1);

        PtePfn = MiGetPfnEntry(Pfn1->u4.PteFrame);
        if (PtePfn) MiDecrementShareCount(PtePfn, Pfn1->u4.PteFrame);

        if (Pfn1->u3.e2.ReferenceCount == 0)
        {
            MiUnlinkPageFromList(Pfn1);
            MiReleasePageFileSpace(Pfn1->OriginalPte);
            MiInsertPageInFreeList(PageFrameIndex);
        }

        MiReleasePfnLock(OldIrql);

        if (Process) InterlockedDecrementSizeT(&Process->NumberOfPrivatePages);
        return TRUE;
    }

NotResident:
    //
    // A restored PTE can be empty; the restore already let go of its slot
    // in the page table
    //
    if (TempPte.u.Long == 0) return FALSE;

    if (MI_IS_PTE_IN_PAGEFILE(TempPte))
    {
        OldIrql = MiAcquirePfnLock();
        MiReleasePageFileSpace(TempPte);
        MiReleasePfnLock(OldIrql);
    }

    //
    // Demand zero, decommitted, or a pointer to a prototype PTE
    //
    MI_WRITE_INVALID_PTE(PointerPte, NewPte);
    return TRUE;
}

VOID
NTAPI
MiDeletePte(
    _In_ PMMPTE PointerPte,
    _In_ PVOID VirtualAddress,
    _In_ PEPROCESS CurrentProcess,
    _In_opt_ PMMPTE PrototypePte)
{
    MI_DELETE_BATCH_STATE Batch;
    MMPTE ZeroPte;
    PMMSUPPORT WsInfo;
    BOOLEAN UserRange;

    UNREFERENCED_PARAMETER(PrototypePte);

    UserRange = MI_IS_USER_ADDRESS(VirtualAddress);
    WsInfo = UserRange ? &CurrentProcess->Vm : &MmSystemCacheWs;

    Batch.Count = 0;
    Batch.UserRange = UserRange;
    ZeroPte.u.Long = 0;

    if (MiDeletePteContents(PointerPte, VirtualAddress, WsInfo, ZeroPte, FALSE,
                            UserRange ? CurrentProcess : NULL, &Batch))
    {
        MiFlushDeleteBatch(&Batch);
        if (UserRange) MiDecrementPageTableReferences(VirtualAddress, CurrentProcess);
    }
}

/* RANGES ********************************************************************/

//
// Advance Va to the next table boundary if a paging structure above the PTE
// does not exist. Returns TRUE when the PTE level is reachable.
//
static
BOOLEAN
MiSkipMissingTables(
    _Inout_ PULONG_PTR Va)
{
    if (!MI_IS_PTE_VALID(*MiGetPxeAddress((PVOID)*Va)))
    {
        *Va = ALIGN_DOWN_BY(*Va, PXE_MAPPED_VA) + PXE_MAPPED_VA;
        return FALSE;
    }

    if (!MI_IS_PTE_VALID(*MiGetPpeAddress((PVOID)*Va)))
    {
        *Va = ALIGN_DOWN_BY(*Va, PPE_MAPPED_VA) + PPE_MAPPED_VA;
        return FALSE;
    }

    if (!MI_IS_PTE_VALID(*MiGetPdeAddress((PVOID)*Va)) ||
        (MiGetPdeAddress((PVOID)*Va)->u.Long & MM_PTE_LARGE_PAGE_MASK))
    {
        *Va = ALIGN_DOWN_BY(*Va, PDE_MAPPED_VA) + PDE_MAPPED_VA;
        return FALSE;
    }

    return TRUE;
}

VOID
NTAPI
MiDeleteVirtualAddresses(
    _In_ ULONG_PTR StartingAddress,
    _In_ ULONG_PTR EndingAddress,
    _In_opt_ PMMVAD Vad)
{
    PEPROCESS Process = PsGetCurrentProcess();
    MI_DELETE_BATCH_STATE Batch;
    ULONG_PTR Va, TableEnd, TableVa;
    PMMPTE PointerPte;
    MMPTE ZeroPte;
    ULONG Deleted, i;
    BOOLEAN PhysicalView;

    ASSERT(MI_IS_USER_ADDRESS((PVOID)StartingAddress));

    PhysicalView = Vad && ((Vad->u.VadFlags.VadType == VadDevicePhysicalMemory) ||
                           (Vad->u.VadFlags.VadType == VadAwe));

    Batch.Count = 0;
    Batch.UserRange = TRUE;
    ZeroPte.u.Long = 0;

    Va = (ULONG_PTR)PAGE_ALIGN(StartingAddress);
    while ((Va <= EndingAddress) && (Va >= (ULONG_PTR)PAGE_ALIGN(StartingAddress)))
    {
        if (!MiSkipMissingTables(&Va)) continue;

        TableVa = Va;
        TableEnd = min(ALIGN_DOWN_BY(Va, PDE_MAPPED_VA) + PDE_MAPPED_VA - 1, EndingAddress);
        Deleted = 0;

        for (; Va <= TableEnd; Va += PAGE_SIZE)
        {
            PointerPte = MiGetPteAddress((PVOID)Va);
            if (MiDeletePteContents(PointerPte, (PVOID)Va, &Process->Vm, ZeroPte,
                                    PhysicalView, Process, &Batch))
            {
                Deleted++;
            }
        }

        //
        // Frames go before their page table can
        //
        MiFlushDeleteBatch(&Batch);

        for (i = 0; i < Deleted; i++)
        {
            MiDecrementPageTableReferences((PVOID)TableVa, Process);
        }

        if (TableEnd == MAXULONG_PTR) break;
        Va = TableEnd + 1;
    }
}

VOID
NTAPI
MiDeletePageTablesForRange(
    _In_ ULONG_PTR StartingAddress,
    _In_ ULONG_PTR EndingAddress,
    _In_ PEPROCESS Process)
{
    //
    // Page tables go away with their last entry
    //
    UNREFERENCED_PARAMETER(StartingAddress);
    UNREFERENCED_PARAMETER(EndingAddress);
    UNREFERENCED_PARAMETER(Process);
}

ULONG
NTAPI
MiDecommitPages(
    _In_ PVOID StartingAddress,
    _In_ PMMPTE EndingPte,
    _In_ PEPROCESS Process,
    _In_ PMMVAD Vad)
{
    MI_DELETE_BATCH_STATE Batch;
    ULONG_PTR Va, EndVa, TableEnd, TableVa;
    PMMPTE PointerPte;
    MMPTE TempPte, NewPte;
    ULONG Decommitted = 0, Released, i;
    BOOLEAN MemCommit;

    MemCommit = (BOOLEAN)Vad->u.VadFlags.MemCommit;
    NewPte = MemCommit ? MmDecommittedPte : (MMPTE){{0}};

    Batch.Count = 0;
    Batch.UserRange = TRUE;

    Va = (ULONG_PTR)PAGE_ALIGN(StartingAddress);
    EndVa = (ULONG_PTR)MiGetVirtualAddressMappedByPte(EndingPte);

    while (Va <= EndVa)
    {
        if (!MiIsPdeForAddressValid((PVOID)Va))
        {
            if (!MemCommit)
            {
                //
                // Nothing was committed under a missing table
                //
                (VOID)MiSkipMissingTables(&Va);
                continue;
            }

            if (!NT_SUCCESS(MiMakePageTablesExist((PVOID)Va, Process))) break;
        }

        TableVa = Va;
        TableEnd = min(ALIGN_DOWN_BY(Va, PDE_MAPPED_VA) + PDE_MAPPED_VA - 1, EndVa);
        Released = 0;

        for (; Va <= TableEnd; Va += PAGE_SIZE)
        {
            PointerPte = MiGetPteAddress((PVOID)Va);
            TempPte = *PointerPte;

            if (TempPte.u.Long == MmDecommittedPte.u.Long) continue;

            if (TempPte.u.Long == 0)
            {
                if (!MemCommit) continue;

                //
                // Committed by the VAD itself: record the decommit
                //
                MiIncrementPageTableReferences((PVOID)Va);
                MI_WRITE_INVALID_PTE(PointerPte, MmDecommittedPte);
                Decommitted++;
                continue;
            }

            (VOID)MiDeletePteContents(PointerPte, (PVOID)Va, &Process->Vm, NewPte,
                                      FALSE, Process, &Batch);
            Decommitted++;
            if (!MemCommit) Released++;
        }

        MiFlushDeleteBatch(&Batch);

        for (i = 0; i < Released; i++)
        {
            MiDecrementPageTableReferences((PVOID)TableVa, Process);
        }

        if (TableEnd == MAXULONG_PTR) break;
        Va = TableEnd + 1;
    }

    return Decommitted;
}

/* SYSTEM VIEWS **************************************************************/

VOID
NTAPI
MiRemoveMappedPtes(
    _In_ PVOID BaseAddress,
    _In_ PFN_NUMBER NumberOfPtes,
    _In_ PCONTROL_AREA ControlArea,
    _In_ PMMSUPPORT WsInfo)
{
    MI_DELETE_BATCH_STATE Batch;
    PMMPTE PointerPte;
    MMPTE ZeroPte;
    PFN_NUMBER i;
    PVOID Va;

    UNREFERENCED_PARAMETER(ControlArea);

    Batch.Count = 0;
    Batch.UserRange = FALSE;
    ZeroPte.u.Long = 0;

    PointerPte = MiGetPteAddress(BaseAddress);
    for (i = 0; i < NumberOfPtes; i++)
    {
        Va = (PVOID)((ULONG_PTR)BaseAddress + (i << PAGE_SHIFT));
        (VOID)MiDeletePteContents(&PointerPte[i], Va, WsInfo, ZeroPte, FALSE, NULL, &Batch);
    }

    MiFlushDeleteBatch(&Batch);
}

/* EOF */
