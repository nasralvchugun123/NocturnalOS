/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Working set lists: insertion, lookup, aging and trimming
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A working set list is an MMWSL header followed by an array of MMWSLE that
 * grows a page at a time. Process lists live in hyperspace, the system cache
 * list in its own system region. Free entries form a singly linked list.
 *
 * Private pages find their entry through MMPFN.u1.WsIndex ("direct").
 * Shared pages are found through an open addressing hash table placed a
 * fixed distance after the header, also committed on demand.
 *
 * Every routine here runs with the working set lock held. Process lists are
 * only touched in the context of their process.
 */

/* GLOBALS *******************************************************************/

#define MI_WSL_HASH_OFFSET                  0x4000000000ULL     // 256 GB
#define MI_WSL_HASH_MAXIMUM_BYTES           0x1000000000ULL     // 64 GB
#define MI_WSL_HASH_MINIMUM_ENTRIES         (PAGE_SIZE / sizeof(MMWSLE_HASH))
#define MI_WSLE_PER_PAGE                    (PAGE_SIZE / sizeof(MMWSLE))
#define MI_TRIM_BATCH                       32
#define MI_REPLACE_BATCH                    8

typedef struct _MI_TRIM_ENTRY
{
    PVOID VirtualAddress;
    PMMPFN Pfn;
    PFN_NUMBER PageFrameIndex;
    PFN_NUMBER PageTableFrame;              // proto mappings: hardware page table
} MI_TRIM_ENTRY, *PMI_TRIM_ENTRY;

/* WSL PAGE COMMIT ***********************************************************/

//
// Back one page of a working set list region with a zeroed frame. Never
// waits for memory: callers fall back to replacing entries.
//
static
BOOLEAN
MiCommitWslPage(
    _In_ PMMSUPPORT WsInfo,
    _In_ PVOID VirtualAddress)
{
    PMMPTE PointerPte;
    PFN_NUMBER PageFrameIndex;
    MMPTE TempPte;
    KIRQL OldIrql;

    if (MI_IS_SYSTEM_WORKING_SET(WsInfo))
    {
        if (!NT_SUCCESS(MiFillSystemPageDirectory(VirtualAddress, PAGE_SIZE))) return FALSE;
    }
    else
    {
        if (!NT_SUCCESS(MiMakePageTablesExist(VirtualAddress, PsGetCurrentProcess()))) return FALSE;
    }

    PointerPte = MiGetPteAddress(VirtualAddress);
    if (MI_IS_PTE_VALID(*PointerPte)) return TRUE;

    OldIrql = MiAcquirePfnLock();

    if (MmAvailablePages < MmMinimumFreePages)
    {
        MiReleasePfnLock(OldIrql);
        return FALSE;
    }

    PageFrameIndex = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
    MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex, MM_READWRITE);
    MiInitializePfnAndMakePteValid(PageFrameIndex, PointerPte, TempPte);
    MI_PFN_ELEMENT(PageFrameIndex)->u4.Usage = MiPfnUsageWorkingSetList;

    MiReleasePfnLock(OldIrql);
    return TRUE;
}

/* FREE ENTRY LIST ***********************************************************/

FORCEINLINE
WSLE_NUMBER
MiGetNextFreeWsle(_In_ PMMWSLE Wsle)
{
    return (WSLE_NUMBER)(Wsle->u1.Long >> MI_WSLE_FREE_SHIFT);
}

FORCEINLINE
VOID
MiSetFreeWsle(_Out_ PMMWSLE Wsle, _In_ WSLE_NUMBER Next)
{
    Wsle->u1.Long = (ULONG_PTR)Next << MI_WSLE_FREE_SHIFT;
}

static
VOID
MiInitializeFreeWsles(
    _In_ PMMWSL Wsl,
    _In_ WSLE_NUMBER First,
    _In_ WSLE_NUMBER Last)
{
    WSLE_NUMBER i;

    //
    // New entries go at the front of the free list
    //
    for (i = First; i < Last; i++)
    {
        MiSetFreeWsle(&Wsl->Wsle[i], i + 1);
    }
    MiSetFreeWsle(&Wsl->Wsle[Last], Wsl->FirstFree);

    Wsl->FirstFree = First;
    Wsl->LastInitializedWsle = Last;
}

static
BOOLEAN
MiGrowWsleArray(
    _In_ PMMSUPPORT WsInfo)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    WSLE_NUMBER First, Last;
    PVOID PageVa;

    First = Wsl->LastInitializedWsle + 1;
    PageVa = PAGE_ALIGN(&Wsl->Wsle[First]);

    //
    // The array may not reach into the hash table region
    //
    if ((ULONG_PTR)PageVa >= (ULONG_PTR)Wsl->HashTableStart) return FALSE;
    if (!MiCommitWslPage(WsInfo, PageVa)) return FALSE;

    //
    // Entries up to the end of the newly committed page
    //
    Last = (WSLE_NUMBER)(((PMMWSLE)((ULONG_PTR)PageVa + PAGE_SIZE) - Wsl->Wsle) - 1);
    ASSERT(Last >= First);

    MiInitializeFreeWsles(Wsl, First, Last);
    return TRUE;
}

/* HASH TABLE ****************************************************************/

FORCEINLINE
ULONG
MiWsleHashIndex(_In_ PVOID VirtualAddress, _In_ ULONG Size)
{
    ULONG64 Hash = ((ULONG64)VirtualAddress >> PAGE_SHIFT) * MI_WSL_HASH_MULTIPLIER;
    return (ULONG)(Hash >> 32) & (Size - 1);
}

static
VOID
MiInsertWsleHash(
    _In_ PMMWSL Wsl,
    _In_ PVOID VirtualAddress,
    _In_ WSLE_NUMBER Index)
{
    PMMWSLE_HASH Table = Wsl->HashTable;
    ULONG Mask = Wsl->HashTableSize - 1;
    ULONG Slot;

    ASSERT(Wsl->NonDirectCount < Wsl->HashTableSize);

    Slot = MiWsleHashIndex(VirtualAddress, Wsl->HashTableSize);
    while (Table[Slot].Key) Slot = (Slot + 1) & Mask;

    Table[Slot].Key = VirtualAddress;
    Table[Slot].Index = Index;
}

static
WSLE_NUMBER
MiLookupWsleHash(
    _In_ PMMWSL Wsl,
    _In_ PVOID VirtualAddress)
{
    PMMWSLE_HASH Table = Wsl->HashTable;
    ULONG Mask, Slot;

    if (!Table) return MI_WSLE_LIST_END;

    Mask = Wsl->HashTableSize - 1;
    Slot = MiWsleHashIndex(VirtualAddress, Wsl->HashTableSize);
    while (Table[Slot].Key)
    {
        if (Table[Slot].Key == VirtualAddress) return Table[Slot].Index;
        Slot = (Slot + 1) & Mask;
    }

    return MI_WSLE_LIST_END;
}

static
VOID
MiRemoveWsleHash(
    _In_ PMMWSL Wsl,
    _In_ PVOID VirtualAddress)
{
    PMMWSLE_HASH Table = Wsl->HashTable;
    ULONG Mask, Hole, Next, Home;

    Mask = Wsl->HashTableSize - 1;
    Hole = MiWsleHashIndex(VirtualAddress, Wsl->HashTableSize);
    while (Table[Hole].Key != VirtualAddress)
    {
        if (!Table[Hole].Key)
        {
            KeBugCheckEx(MEMORY_MANAGEMENT, MI_BUGCHECK_WSLE_CORRUPT,
                         (ULONG_PTR)Wsl, (ULONG_PTR)VirtualAddress, 1);
        }
        Hole = (Hole + 1) & Mask;
    }

    //
    // Backward shift deletion keeps probe sequences intact without tombstones
    //
    Next = Hole;
    for (;;)
    {
        Next = (Next + 1) & Mask;
        if (!Table[Next].Key) break;

        Home = MiWsleHashIndex(Table[Next].Key, Wsl->HashTableSize);
        if (((Next > Hole) && ((Home <= Hole) || (Home > Next))) ||
            ((Next < Hole) && ((Home <= Hole) && (Home > Next))))
        {
            Table[Hole] = Table[Next];
            Hole = Next;
        }
    }

    Table[Hole].Key = NULL;
    Table[Hole].Index = 0;
}

//
// Keep the hash table at most half full; rebuild it from the entry array
// when it has to grow
//
static
BOOLEAN
MiGrowWsleHash(
    _In_ PMMSUPPORT WsInfo)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    ULONG NewSize;
    SIZE_T Bytes;
    ULONG_PTR Va;
    WSLE_NUMBER i;
    PMMWSLE Wsle;

    NewSize = Wsl->HashTableSize ? (Wsl->HashTableSize * 2) : MI_WSL_HASH_MINIMUM_ENTRIES;
    Bytes = (SIZE_T)NewSize * sizeof(MMWSLE_HASH);
    if (Bytes > MI_WSL_HASH_MAXIMUM_BYTES) return FALSE;

    for (Va = (ULONG_PTR)Wsl->HashTableStart;
         Va < (ULONG_PTR)Wsl->HashTableStart + Bytes;
         Va += PAGE_SIZE)
    {
        if ((ULONG_PTR)Wsl->HashTable && (Va < (ULONG_PTR)Wsl->HashTableStart +
                                          (SIZE_T)Wsl->HashTableSize * sizeof(MMWSLE_HASH)))
        {
            continue;
        }

        if (!MiCommitWslPage(WsInfo, (PVOID)Va)) return FALSE;
    }

    Wsl->HashTable = (PMMWSLE_HASH)Wsl->HashTableStart;
    Wsl->HashTableSize = NewSize;
    RtlZeroMemory(Wsl->HashTable, Bytes);

    for (i = 0; i <= Wsl->LastEntry; i++)
    {
        Wsle = &Wsl->Wsle[i];
        if (MI_WSLE_IS_VALID(Wsle) && (Wsle->u1.Long & MI_WSLE_HASHED))
        {
            MiInsertWsleHash(Wsl, MI_WSLE_VA(Wsle), i);
        }
    }

    return TRUE;
}

/* INITIALIZATION ************************************************************/

static
VOID
MiInitializeWsl(
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMWSL Wsl)
{
    WSLE_NUMBER Last;

    RtlZeroMemory(Wsl, sizeof(MMWSL));

    Wsl->Wsle = (PMMWSLE)ALIGN_UP_POINTER_BY(Wsl + 1, sizeof(MMWSLE));
    Wsl->HashTableStart = (PVOID)((ULONG_PTR)Wsl + MI_WSL_HASH_OFFSET);
    Wsl->HighestPermittedHashAddress = (PVOID)((ULONG_PTR)Wsl->HashTableStart + MI_WSL_HASH_MAXIMUM_BYTES);
    Wsl->HashTable = NULL;
    Wsl->HashTableSize = 0;
    Wsl->NonDirectCount = 0;
    Wsl->FirstDynamic = 0;
    Wsl->NextSlot = 0;
    Wsl->LastEntry = 0;
    Wsl->FirstFree = MI_WSLE_LIST_END;

    //
    // The rest of the header page holds the first entries
    //
    Last = (WSLE_NUMBER)(((PMMWSLE)((ULONG_PTR)Wsl + PAGE_SIZE) - Wsl->Wsle) - 1);
    MiInitializeFreeWsles(Wsl, 0, Last);

    WsInfo->VmWorkingSetList = Wsl;
    WsInfo->WorkingSetSize = 0;
    WsInfo->PeakWorkingSetSize = 0;
    WsInfo->PageFaultCount = 0;
    WsInfo->Flags.BeingTrimmed = 0;
}

VOID
NTAPI
MiInitializeWorkingSetList(
    _In_ PEPROCESS CurrentProcess)
{
    PMMSUPPORT WsInfo = &CurrentProcess->Vm;

    ASSERT(CurrentProcess == PsGetCurrentProcess());
    ASSERT(MI_IS_PTE_VALID(*MiGetPteAddress(MmWorkingSetList)));

    ExInitializePushLock(&WsInfo->WorkingSetMutex);
    MiInitializeWsl(WsInfo, MmWorkingSetList);
    MmWsle = MmWorkingSetList->Wsle;

    if (!WsInfo->MinimumWorkingSetSize) WsInfo->MinimumWorkingSetSize = MI_DEFAULT_MINIMUM_WORKING_SET;
    if (!WsInfo->MaximumWorkingSetSize) WsInfo->MaximumWorkingSetSize = MI_DEFAULT_MAXIMUM_WORKING_SET;
    if (WsInfo->MaximumWorkingSetSize < WsInfo->MinimumWorkingSetSize)
    {
        WsInfo->MaximumWorkingSetSize = WsInfo->MinimumWorkingSetSize;
    }

    WsInfo->Flags.MemoryPriority = 0;
    KeQuerySystemTime(&WsInfo->LastTrimTime);

    MiInsertWorkingSetIntoExpansionList(WsInfo);
}

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSystemCacheWorkingSet(VOID)
{
    PMMWSL Wsl = (PMMWSL)MI_SYSTEM_CACHE_WS_START;
    PFN_NUMBER Maximum;

    ExInitializePushLock(&MmSystemCacheWs.WorkingSetMutex);

    if (!MiCommitWslPage(&MmSystemCacheWs, Wsl))
    {
        KeBugCheckEx(INSTALL_MORE_MEMORY, MmNumberOfPhysicalPages, 0, 0, 0);
    }

    MiInitializeWsl(&MmSystemCacheWs, Wsl);
    MmSystemCacheWorkingSetList = Wsl;
    MmSystemCacheWsle = Wsl->Wsle;

    //
    // The system cache may use up to half of memory on a large-cache system,
    // an eighth otherwise; trimming starts above the maximum
    //
    Maximum = MmLargeSystemCache ? (MmNumberOfPhysicalPages / 2) : (MmNumberOfPhysicalPages / 8);
    MmSystemCacheWs.MinimumWorkingSetSize = (ULONG)min(Maximum / 4, 4096);
    MmSystemCacheWs.MaximumWorkingSetSize = (ULONG)max(Maximum, 1024);
    MmSystemCacheWs.Flags.MemoryPriority = 0;
    KeQuerySystemTime(&MmSystemCacheWs.LastTrimTime);

    MiInsertWorkingSetIntoExpansionList(&MmSystemCacheWs);
}

/* LOOKUP ********************************************************************/

WSLE_NUMBER
NTAPI
MiLocateWsle(
    _In_ PVOID VirtualAddress,
    _In_ PMMWSL WorkingSetList,
    _In_ WSLE_NUMBER WsPfnIndex)
{
    PMMWSLE Wsle;

    VirtualAddress = PAGE_ALIGN(VirtualAddress);

    if (WsPfnIndex <= WorkingSetList->LastEntry)
    {
        Wsle = &WorkingSetList->Wsle[WsPfnIndex];
        if (MI_WSLE_IS_VALID(Wsle) && (MI_WSLE_VA(Wsle) == VirtualAddress)) return WsPfnIndex;
    }

    return MiLookupWsleHash(WorkingSetList, VirtualAddress);
}

/* INSERTION *****************************************************************/

BOOLEAN
NTAPI
MiEnsureFreeWsle(
    _In_ PMMSUPPORT WsInfo)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    BOOLEAN MayGrow;

    //
    // Room for one more shared page in the hash table
    //
    if ((Wsl->NonDirectCount + 1) * 2 > Wsl->HashTableSize)
    {
        if (!MiGrowWsleHash(WsInfo) && ((Wsl->NonDirectCount + 1) >= Wsl->HashTableSize))
        {
            return FALSE;
        }
    }

    //
    // Above the maximum the working set replaces its own pages unless memory
    // is plentiful and the maximum is soft
    //
    MayGrow = (WsInfo->WorkingSetSize < WsInfo->MaximumWorkingSetSize) ||
              (!WsInfo->Flags.MaximumWorkingSetHard && (MmAvailablePages > MmPlentyFreePages));

    if (!MayGrow)
    {
        if (!MiTrimWorkingSet(MI_REPLACE_BATCH, WsInfo, 1))
        {
            (VOID)MiTrimWorkingSet(MI_REPLACE_BATCH, WsInfo, 0);
        }
    }

    if (Wsl->FirstFree != MI_WSLE_LIST_END) return TRUE;

    if (MiGrowWsleArray(WsInfo)) return TRUE;

    //
    // No memory for a new list page: replace an existing entry
    //
    (VOID)MiTrimWorkingSet(1, WsInfo, 0);
    return (Wsl->FirstFree != MI_WSLE_LIST_END);
}

WSLE_NUMBER
NTAPI
MiAllocateWsle(
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMPTE PointerPte,
    _In_ PMMPFN Pfn1,
    _In_ ULONG_PTR WsleMask)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    WSLE_NUMBER Index;
    PMMWSLE Wsle;
    PVOID VirtualAddress;

    if ((Wsl->FirstFree == MI_WSLE_LIST_END) ||
        (Pfn1->u3.e1.PrototypePte && ((Wsl->NonDirectCount + 1) >= Wsl->HashTableSize)))
    {
        if (!MiEnsureFreeWsle(WsInfo)) return MI_WSLE_LIST_END;
    }

    Index = Wsl->FirstFree;
    Wsle = &Wsl->Wsle[Index];
    Wsl->FirstFree = MiGetNextFreeWsle(Wsle);

    VirtualAddress = MiGetVirtualAddressMappedByPte(PointerPte);
    ASSERT(BYTE_OFFSET(VirtualAddress) == 0);

    Wsle->u1.Long = (ULONG_PTR)VirtualAddress | MI_WSLE_VALID |
                    (WsleMask & ~(ULONG_PTR)(MI_WSLE_HASHED | MI_WSLE_DIRECT | MI_WSLE_VALID));

    if (Pfn1->u3.e1.PrototypePte)
    {
        //
        // Shared pages cannot keep our index in their PFN
        //
        Wsle->u1.Long |= MI_WSLE_HASHED;
        MiInsertWsleHash(Wsl, VirtualAddress, Index);
        Wsl->NonDirectCount++;
    }
    else
    {
        Wsle->u1.Long |= MI_WSLE_DIRECT;
        Pfn1->u1.WsIndex = Index;
    }

    if (Index > Wsl->LastEntry) Wsl->LastEntry = Index;

    WsInfo->WorkingSetSize++;
    if (WsInfo->WorkingSetSize > WsInfo->PeakWorkingSetSize)
    {
        WsInfo->PeakWorkingSetSize = WsInfo->WorkingSetSize;
    }

    return Index;
}

/* REMOVAL *******************************************************************/

VOID
NTAPI
MiRemoveWsle(
    _In_ WSLE_NUMBER Entry,
    _In_ PMMWSL WorkingSetList)
{
    PMMWSLE Wsle = &WorkingSetList->Wsle[Entry];

    ASSERT(Entry <= WorkingSetList->LastEntry);
    ASSERT(MI_WSLE_IS_VALID(Wsle));

    if (Wsle->u1.Long & MI_WSLE_HASHED)
    {
        MiRemoveWsleHash(WorkingSetList, MI_WSLE_VA(Wsle));
        WorkingSetList->NonDirectCount--;
    }

    Wsle->u1.Long &= ~(ULONG_PTR)(MI_WSLE_VALID | MI_WSLE_HASHED | MI_WSLE_DIRECT);
}

VOID
NTAPI
MiReleaseWsle(
    _In_ WSLE_NUMBER Entry,
    _In_ PMMSUPPORT WsInfo)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);

    ASSERT(!MI_WSLE_IS_VALID(&Wsl->Wsle[Entry]));

    MiSetFreeWsle(&Wsl->Wsle[Entry], Wsl->FirstFree);
    Wsl->FirstFree = Entry;

    ASSERT(WsInfo->WorkingSetSize != 0);
    WsInfo->WorkingSetSize--;
}

VOID
NTAPI
MiRemoveWsleForAddress(
    _In_ PVOID VirtualAddress,
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMPFN Pfn1)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    WSLE_NUMBER Index;

    Index = MiLocateWsle(VirtualAddress,
                         Wsl,
                         Pfn1->u3.e1.PrototypePte ? MI_WSLE_LIST_END : Pfn1->u1.WsIndex);
    if (Index == MI_WSLE_LIST_END)
    {
        KeBugCheckEx(MEMORY_MANAGEMENT, MI_BUGCHECK_WSLE_CORRUPT,
                     (ULONG_PTR)Wsl, (ULONG_PTR)VirtualAddress, 2);
    }

    MiRemoveWsle(Index, Wsl);
    MiReleaseWsle(Index, WsInfo);
}

/* TRIMMING ******************************************************************/

//
// Take a valid PTE out of the working set: private pages go to transition,
// views of sections go back to a prototype PTE. The frame keeps its share
// until the TB is flushed; the caller then drops it.
//
static
BOOLEAN
MiTrimPte(
    _In_ PMMWSLE Wsle,
    _In_ PMMPTE PointerPte,
    _Out_ PMI_TRIM_ENTRY TrimEntry)
{
    MMPTE TempPte, OldPte, NewPte;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    ULONG Protection;

    MI_ASSERT_PFN_LOCK_HELD();

    TempPte = *PointerPte;
    if (!MI_IS_PTE_VALID(TempPte))
    {
        KeBugCheckEx(MEMORY_MANAGEMENT, MI_BUGCHECK_WSLE_CORRUPT,
                     (ULONG_PTR)Wsle, (ULONG_PTR)PointerPte, TempPte.u.Long);
    }

    PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
    Pfn1 = MiGetPfnEntry(PageFrameIndex);
    if (!Pfn1 || Pfn1->u3.e1.LockedDown) return FALSE;

    if (Pfn1->u3.e1.PrototypePte)
    {
        Protection = (ULONG)((Wsle->u1.Long & MI_WSLE_PROTECTION_MASK) >> MI_WSLE_PROTECTION_SHIFT);
        MI_MAKE_PROTOTYPE_PTE(&NewPte, Pfn1->PteAddress, Protection);
        TrimEntry->PageTableFrame = MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte));
    }
    else
    {
        Protection = MI_GET_PROTECTION_FROM_SOFT_PTE(&Pfn1->OriginalPte);
        MI_MAKE_TRANSITION_PTE(&NewPte, PageFrameIndex, Protection);
        TrimEntry->PageTableFrame = 0;
    }

    OldPte = MI_CAPTURE_AND_CLEAR_PTE(PointerPte, NewPte);

    if (OldPte.u.Long & MM_PTE_DIRTY_MASK)
    {
        Pfn1->u3.e1.Modified = 1;

        //
        // A private page's copy in the paging file is stale now
        //
        if (!Pfn1->u3.e1.PrototypePte && MI_IS_PTE_IN_PAGEFILE(Pfn1->OriginalPte))
        {
            MiReleasePageFileSpace(Pfn1->OriginalPte);
            MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, Protection);
        }
    }

    TrimEntry->VirtualAddress = MiGetVirtualAddressMappedByPte(PointerPte);
    TrimEntry->Pfn = Pfn1;
    TrimEntry->PageFrameIndex = PageFrameIndex;
    return TRUE;
}

static
VOID
MiCompleteTrim(
    _In_ PMMSUPPORT WsInfo,
    _In_reads_(Count) PMI_TRIM_ENTRY Entries,
    _In_ ULONG Count)
{
    ULONG i;
    PMMPFN PtePfn;
    KIRQL OldIrql;

    if (!Count) return;

    //
    // No processor may keep using the old translations once the frames can
    // be reused
    //
    if (Count == 1)
    {
        MiFlushTbEntry(Entries[0].VirtualAddress);
    }
    else if (!MI_IS_SYSTEM_WORKING_SET(WsInfo))
    {
        MiFlushProcessTb();
    }
    else if (Count > MI_FLUSH_RANGE_THRESHOLD)
    {
        MiFlushEntireTb();
    }
    else
    {
        for (i = 0; i < Count; i++) MiFlushTbEntry(Entries[i].VirtualAddress);
    }

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        if (Entries[i].PageTableFrame)
        {
            PtePfn = MiGetPfnEntry(Entries[i].PageTableFrame);
            if (PtePfn) MiDecrementShareCount(PtePfn, Entries[i].PageTableFrame);
        }

        MiDecrementShareCount(Entries[i].Pfn, Entries[i].PageFrameIndex);
    }
    MiReleasePfnLock(OldIrql);
}

BOOLEAN
NTAPI
MiFreeWsle(
    _In_ WSLE_NUMBER WorkingSetIndex,
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMPTE PointerPte)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    PMMWSLE Wsle = &Wsl->Wsle[WorkingSetIndex];
    MI_TRIM_ENTRY Entry;
    KIRQL OldIrql;
    BOOLEAN Trimmed;

    ASSERT(MI_WSLE_IS_VALID(Wsle));

    if (Wsle->u1.Long & (MI_WSLE_LOCKED_IN_WS | MI_WSLE_LOCKED_IN_MEMORY)) return FALSE;

    OldIrql = MiAcquirePfnLock();
    Trimmed = MiTrimPte(Wsle, PointerPte, &Entry);
    MiReleasePfnLock(OldIrql);

    if (!Trimmed) return FALSE;

    MiRemoveWsle(WorkingSetIndex, Wsl);
    MiReleaseWsle(WorkingSetIndex, WsInfo);
    MiCompleteTrim(WsInfo, &Entry, 1);
    return TRUE;
}

ULONG
NTAPI
MiTrimWorkingSet(
    _In_ ULONG Reduction,
    _In_ PMMSUPPORT WsInfo,
    _In_ ULONG TrimAge)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    MI_TRIM_ENTRY Batch[MI_TRIM_BATCH];
    WSLE_NUMBER Index, Total, Scanned;
    PMMWSLE Wsle;
    PMMPTE PointerPte;
    ULONG Count, Trimmed = 0;
    KIRQL OldIrql;

    if (!WsInfo->WorkingSetSize || (Wsl->LastEntry < Wsl->FirstDynamic)) return 0;

    Total = Wsl->LastEntry - Wsl->FirstDynamic + 1;
    Index = Wsl->NextSlot;
    if ((Index < Wsl->FirstDynamic) || (Index > Wsl->LastEntry)) Index = Wsl->FirstDynamic;
    Scanned = 0;

    while ((Trimmed < Reduction) && (Scanned < Total))
    {
        Count = 0;
        OldIrql = MiAcquirePfnLock();

        while ((Count < MI_TRIM_BATCH) && ((Trimmed + Count) < Reduction) && (Scanned < Total))
        {
            WSLE_NUMBER Current = Index;

            Wsle = &Wsl->Wsle[Current];
            Scanned++;
            Index = (Index >= Wsl->LastEntry) ? Wsl->FirstDynamic : (Index + 1);

            if (!MI_WSLE_IS_VALID(Wsle)) continue;
            if (Wsle->u1.Long & (MI_WSLE_LOCKED_IN_WS | MI_WSLE_LOCKED_IN_MEMORY)) continue;

            PointerPte = MiGetPteAddress(MI_WSLE_VA(Wsle));

            //
            // Recently used pages survive an aged trim
            //
            if (TrimAge)
            {
                if (PointerPte->u.Long & MM_PTE_ACCESS_MASK)
                {
                    InterlockedAnd64((volatile LONG64 *)&PointerPte->u.Long, ~(LONG64)MM_PTE_ACCESS_MASK);
                    MI_WSLE_SET_AGE(Wsle, 0);
                    continue;
                }

                if (MI_WSLE_GET_AGE(Wsle) < TrimAge) continue;
            }

            if (!MiTrimPte(Wsle, PointerPte, &Batch[Count])) continue;

            MiRemoveWsle(Current, Wsl);
            MiReleaseWsle(Current, WsInfo);
            Count++;
        }

        MiReleasePfnLock(OldIrql);

        MiCompleteTrim(WsInfo, Batch, Count);
        Trimmed += Count;
    }

    Wsl->NextSlot = Index;
    return Trimmed;
}

VOID
NTAPI
MiAgeWorkingSet(
    _In_ PMMSUPPORT WsInfo)
{
    PMMWSL Wsl = MiGetWorkingSetList(WsInfo);
    WSLE_NUMBER i;
    PMMWSLE Wsle;
    PMMPTE PointerPte;
    ULONG Age;

    for (i = Wsl->FirstDynamic; i <= Wsl->LastEntry; i++)
    {
        Wsle = &Wsl->Wsle[i];
        if (!MI_WSLE_IS_VALID(Wsle)) continue;

        PointerPte = MiGetPteAddress(MI_WSLE_VA(Wsle));
        if (PointerPte->u.Long & MM_PTE_ACCESS_MASK)
        {
            InterlockedAnd64((volatile LONG64 *)&PointerPte->u.Long, ~(LONG64)MM_PTE_ACCESS_MASK);
            MI_WSLE_SET_AGE(Wsle, 0);
        }
        else
        {
            Age = MI_WSLE_GET_AGE(Wsle);
            if (Age < MI_WSLE_MAXIMUM_AGE) MI_WSLE_SET_AGE(Wsle, Age + 1);
        }
    }
}

VOID
NTAPI
MiEmptyWorkingSet(
    _In_ PMMSUPPORT WsInfo)
{
    (VOID)MiTrimWorkingSet(MAXULONG, WsInfo, 0);
}

/* EOF */
