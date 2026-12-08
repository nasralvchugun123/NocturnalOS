/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Views of sections in system space
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * System views live in the dynamic VA region, allocated in 64 KB chunks
 * from a bitmap. A hash table keyed by base address remembers each view.
 * Mapping writes prototype-format PTEs only; pages come in through faults
 * charged to the system cache working set.
 */

/* GLOBALS *******************************************************************/

#define MI_SYSTEM_VIEW_REGION_SIZE          (64ULL * _1GB)
#define MI_SYSTEM_VIEW_HASH_INITIAL         1024

#define MI_VIEW_BASE(Entry)                 ((Entry) & ~(ULONG_PTR)(MI_SYSTEM_VIEW_BUCKET_SIZE - 1))
#define MI_VIEW_CHUNKS(Entry)               ((ULONG)((Entry) & (MI_SYSTEM_VIEW_BUCKET_SIZE - 1)))

/* HASH TABLE ****************************************************************/

FORCEINLINE
ULONG
MiSystemViewHash(_In_ PMMSESSION Session, _In_ ULONG_PTR Base)
{
    return (ULONG)((Base >> 16) * 0x9E3779B1UL) & (Session->SystemSpaceHashSize - 1);
}

static
BOOLEAN
MiGrowSystemViewTable(
    _In_ PMMSESSION Session)
{
    PMMVIEW OldTable = Session->SystemSpaceViewTable, NewTable;
    ULONG OldSize = Session->SystemSpaceHashSize, NewSize, i, Slot;

    NewSize = OldSize ? OldSize * 2 : MI_SYSTEM_VIEW_HASH_INITIAL;
    NewTable = ExAllocatePoolZero(NonPagedPool, NewSize * sizeof(MMVIEW), TAG_MM_VIEW);
    if (!NewTable) return FALSE;

    Session->SystemSpaceViewTable = NewTable;
    Session->SystemSpaceHashSize = NewSize;

    for (i = 0; i < OldSize; i++)
    {
        if (!OldTable[i].Entry) continue;
        Slot = MiSystemViewHash(Session, MI_VIEW_BASE(OldTable[i].Entry));
        while (NewTable[Slot].Entry) Slot = (Slot + 1) & (NewSize - 1);
        NewTable[Slot] = OldTable[i];
    }

    if (OldTable) ExFreePoolWithTag(OldTable, TAG_MM_VIEW);
    return TRUE;
}

static
ULONG
MiFindSystemView(
    _In_ PMMSESSION Session,
    _In_ ULONG_PTR Base)
{
    ULONG Slot, Probes;

    if (!Session->SystemSpaceHashSize) return MAXULONG;

    Slot = MiSystemViewHash(Session, Base);
    for (Probes = 0; Probes < Session->SystemSpaceHashSize; Probes++)
    {
        if (!Session->SystemSpaceViewTable[Slot].Entry) return MAXULONG;
        if (MI_VIEW_BASE(Session->SystemSpaceViewTable[Slot].Entry) == Base) return Slot;
        Slot = (Slot + 1) & (Session->SystemSpaceHashSize - 1);
    }

    return MAXULONG;
}

static
VOID
MiRemoveSystemViewSlot(
    _In_ PMMSESSION Session,
    _In_ ULONG Hole)
{
    PMMVIEW Table = Session->SystemSpaceViewTable;
    ULONG Mask = Session->SystemSpaceHashSize - 1, Next = Hole, Home;

    for (;;)
    {
        Next = (Next + 1) & Mask;
        if (!Table[Next].Entry) break;

        Home = MiSystemViewHash(Session, MI_VIEW_BASE(Table[Next].Entry));
        if (((Next > Hole) && ((Home <= Hole) || (Home > Next))) ||
            ((Next < Hole) && ((Home <= Hole) && (Home > Next))))
        {
            Table[Hole] = Table[Next];
            Hole = Next;
        }
    }

    Table[Hole].Entry = 0;
    Table[Hole].ControlArea = NULL;
    Session->SystemSpaceHashEntries--;
}

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
BOOLEAN
NTAPI
MiInitializeSystemSpaceMap(
    _In_ PMMSESSION InputSession)
{
    PMMSESSION Session = InputSession ? InputSession : &MmSession;
    ULONG Buckets;
    SIZE_T BitmapSize;

    KeInitializeGuardedMutex(&Session->SystemSpaceViewLock);
    Session->SystemSpaceViewLockPointer = &Session->SystemSpaceViewLock;

    Session->SystemSpaceViewStart = (PCHAR)MI_DYNAMIC_VA_START;
    MiSystemViewStart = (PVOID)MI_DYNAMIC_VA_START;
    MmSystemViewSize = (SIZE_T)MI_SYSTEM_VIEW_REGION_SIZE;
    MmSystemCacheStart = MiSystemViewStart;
    MmSystemCacheEnd = (PVOID)((ULONG_PTR)MiSystemViewStart + MmSystemViewSize - 1);

    Buckets = (ULONG)(MI_SYSTEM_VIEW_REGION_SIZE / MI_SYSTEM_VIEW_BUCKET_SIZE);
    BitmapSize = sizeof(RTL_BITMAP) + ((Buckets + 31) / 32) * sizeof(ULONG);

    Session->SystemSpaceBitMap = ExAllocatePoolWithTag(NonPagedPool, BitmapSize, TAG_MM_VIEW);
    if (!Session->SystemSpaceBitMap) return FALSE;

    RtlInitializeBitMap(Session->SystemSpaceBitMap, (PULONG)(Session->SystemSpaceBitMap + 1), Buckets);
    RtlClearAllBits(Session->SystemSpaceBitMap);

    Session->SystemSpaceViewTable = NULL;
    Session->SystemSpaceHashSize = 0;
    Session->SystemSpaceHashEntries = 0;
    Session->BitmapFailures = 0;

    return MiGrowSystemViewTable(Session);
}

/* MAPPING *******************************************************************/

NTSTATUS
NTAPI
MiMapViewInSystemSpace(
    _In_ PSECTION Section,
    _In_ PMMSESSION Session,
    _Out_ PVOID *MappedBase,
    _Inout_ PSIZE_T ViewSize,
    _In_ ULONG64 SectionOffsetPages,
    _In_ BOOLEAN SystemCache)
{
    PCONTROL_AREA ControlArea = Section->Segment->ControlArea;
    ULONG64 SectionPages;
    SIZE_T Size;
    ULONG Chunks, StartBucket, Slot, Protection;
    ULONG_PTR Base;
    PMMPTE PointerPte, ProtoPte;
    MMPTE TempPte;
    PFN_NUMBER Pages, i;
    KIRQL OldIrql;
    NTSTATUS Status;

    if (ControlArea->u.Flags.PhysicalMemory) return STATUS_NOT_MAPPED_DATA;

    SectionPages = BYTES_TO_PAGES(Section->SizeOfSection.QuadPart);
    if (SectionOffsetPages >= SectionPages) return STATUS_INVALID_VIEW_SIZE;

    Size = *ViewSize ? *ViewSize : (SIZE_T)((SectionPages - SectionOffsetPages) << PAGE_SHIFT);
    Size = ROUND_TO_PAGES(Size);
    if (!Size || (Size >= MI_SYSTEM_VIEW_BUCKET_SIZE * (ULONG64)(MI_SYSTEM_VIEW_BUCKET_SIZE - 1)))
    {
        return STATUS_INVALID_VIEW_SIZE;
    }

    Chunks = (ULONG)(ALIGN_UP_BY(Size, MI_SYSTEM_VIEW_BUCKET_SIZE) / MI_SYSTEM_VIEW_BUCKET_SIZE);
    Pages = Size >> PAGE_SHIFT;

    KeAcquireGuardedMutex(Session->SystemSpaceViewLockPointer);

    if ((Session->SystemSpaceHashEntries + 1) * 4 > Session->SystemSpaceHashSize * 3)
    {
        if (!MiGrowSystemViewTable(Session))
        {
            KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);
            return STATUS_NO_MEMORY;
        }
    }

    StartBucket = RtlFindClearBitsAndSet(Session->SystemSpaceBitMap, Chunks, 0);
    if (StartBucket == MAXULONG)
    {
        Session->BitmapFailures++;
        KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);
        return STATUS_NO_MEMORY;
    }

    Base = (ULONG_PTR)Session->SystemSpaceViewStart + (ULONG_PTR)StartBucket * MI_SYSTEM_VIEW_BUCKET_SIZE;

    Status = MiFillSystemPageDirectory((PVOID)Base, Size);
    if (!NT_SUCCESS(Status))
    {
        RtlClearBits(Session->SystemSpaceBitMap, StartBucket, Chunks);
        KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);
        return Status;
    }

    Slot = MiSystemViewHash(Session, Base);
    while (Session->SystemSpaceViewTable[Slot].Entry) Slot = (Slot + 1) & (Session->SystemSpaceHashSize - 1);
    Session->SystemSpaceViewTable[Slot].Entry = Base | Chunks;
    Session->SystemSpaceViewTable[Slot].ControlArea = ControlArea;
    Session->SystemSpaceViewTable[Slot].OffsetPages = SectionOffsetPages;
    Session->SystemSpaceHashEntries++;

    KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);

    OldIrql = MiAcquirePfnLock();
    ControlArea->NumberOfMappedViews++;
    if (SystemCache) ControlArea->NumberOfSystemCacheViews++;
    MiReleasePfnLock(OldIrql);

    //
    // Prototype-format PTEs; pages past the segment stay empty
    //
    PointerPte = MiGetPteAddress((PVOID)Base);
    for (i = 0; i < Pages; i++)
    {
        ProtoPte = MiGetProtoPteForOffset(ControlArea, SectionOffsetPages + i, NULL);
        if (!ProtoPte)
        {
            MI_ERASE_PTE(&PointerPte[i]);
            continue;
        }

        if (ControlArea->u.Flags.Image)
        {
            Protection = MI_IS_PTE_VALID(*ProtoPte) ?
                         MI_GET_PROTECTION_FROM_SOFT_PTE(&MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_PTE(ProtoPte))->OriginalPte) :
                         MI_GET_PROTECTION_FROM_SOFT_PTE(ProtoPte);
            if (Protection == MM_ZERO_ACCESS) Protection = MM_READONLY;
        }
        else
        {
            Protection = MM_READWRITE;
        }

        MI_MAKE_PROTOTYPE_PTE(&TempPte, ProtoPte, Protection);
        MI_WRITE_INVALID_PTE(&PointerPte[i], TempPte);
    }

    *MappedBase = (PVOID)Base;
    *ViewSize = Size;
    return STATUS_SUCCESS;
}

PCONTROL_AREA
NTAPI
MiLookupSystemView(
    _In_ PMMSESSION Session,
    _In_ PVOID MappedBase,
    _Out_opt_ PSIZE_T ViewSize)
{
    PCONTROL_AREA ControlArea = NULL;
    ULONG Slot;

    KeAcquireGuardedMutex(Session->SystemSpaceViewLockPointer);
    Slot = MiFindSystemView(Session, (ULONG_PTR)MappedBase);
    if (Slot != MAXULONG)
    {
        ControlArea = Session->SystemSpaceViewTable[Slot].ControlArea;
        if (ViewSize)
        {
            *ViewSize = (SIZE_T)MI_VIEW_CHUNKS(Session->SystemSpaceViewTable[Slot].Entry) * MI_SYSTEM_VIEW_BUCKET_SIZE;
        }
    }
    KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);

    return ControlArea;
}

//
// An empty PTE inside a system view: the page lay past the end of the
// segment when the view was made, and the section has been extended since
// (the cache manager maps whole 256 KB windows of growing files). Point the
// PTE at the prototype PTE that exists now. TRUE when the PTE was filled.
//
BOOLEAN
NTAPI
MiCheckSystemViewPte(
    _In_ PVOID Address,
    _In_ PMMPTE PointerPte)
{
    PMMSESSION Session = &MmSession;
    ULONG_PTR Va = (ULONG_PTR)Address, Start = (ULONG_PTR)Session->SystemSpaceViewStart;
    ULONG Bucket, Candidate, Slot, Limit;
    PCONTROL_AREA ControlArea;
    PMMPTE ProtoPte;
    MMPTE TempPte;
    ULONG_PTR Base;
    BOOLEAN Filled = FALSE;

    if ((Va < Start) || (Va >= Start + MmSystemViewSize)) return FALSE;
    if (KeGetCurrentIrql() > APC_LEVEL) return FALSE;

    Bucket = (ULONG)((Va - Start) / MI_SYSTEM_VIEW_BUCKET_SIZE);

    KeAcquireGuardedMutex(Session->SystemSpaceViewLockPointer);

    //
    // Walk back over the busy chunks to the base of the view holding the
    // address
    //
    Limit = (Bucket > 65536) ? Bucket - 65536 : 0;
    for (Candidate = Bucket; ; Candidate--)
    {
        if (!RtlCheckBit(Session->SystemSpaceBitMap, Candidate)) break;

        Base = Start + (ULONG_PTR)Candidate * MI_SYSTEM_VIEW_BUCKET_SIZE;
        Slot = MiFindSystemView(Session, Base);
        if (Slot != MAXULONG)
        {
            if (Va >= Base + (ULONG_PTR)MI_VIEW_CHUNKS(Session->SystemSpaceViewTable[Slot].Entry) *
                             MI_SYSTEM_VIEW_BUCKET_SIZE)
            {
                break;
            }

            ControlArea = Session->SystemSpaceViewTable[Slot].ControlArea;
            ProtoPte = MiGetProtoPteForOffset(ControlArea,
                                              Session->SystemSpaceViewTable[Slot].OffsetPages +
                                              ((Va - Base) >> PAGE_SHIFT),
                                              NULL);
            if (ProtoPte && !ControlArea->u.Flags.Image)
            {
                MI_MAKE_PROTOTYPE_PTE(&TempPte, ProtoPte, MM_READWRITE);
                Filled = (InterlockedCompareExchange64((PLONG64)&PointerPte->u.Long,
                                                       (LONG64)TempPte.u.Long, 0) == 0) ||
                         (PointerPte->u.Long != 0);
            }
            break;
        }

        if (Candidate == Limit) break;
    }

    KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);
    return Filled;
}

NTSTATUS
NTAPI
MiUnmapViewInSystemSpace(
    _In_ PMMSESSION Session,
    _In_ PVOID MappedBase)
{
    PETHREAD Thread = PsGetCurrentThread();
    PCONTROL_AREA ControlArea;
    ULONG Slot, Chunks, StartBucket;
    ULONG_PTR Entry;
    KIRQL OldIrql;

    KeAcquireGuardedMutex(Session->SystemSpaceViewLockPointer);

    Slot = MiFindSystemView(Session, (ULONG_PTR)MappedBase);
    if (Slot == MAXULONG)
    {
        KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);
        return STATUS_NOT_MAPPED_VIEW;
    }

    Entry = Session->SystemSpaceViewTable[Slot].Entry;
    ControlArea = Session->SystemSpaceViewTable[Slot].ControlArea;
    Chunks = MI_VIEW_CHUNKS(Entry);
    MiRemoveSystemViewSlot(Session, Slot);

    KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);

    //
    // Pages go back to their segment; the TB is flushed before the VA is
    // reused
    //
    MiLockSystemWorkingSet(Thread);
    MiRemoveMappedPtes(MappedBase, (PFN_NUMBER)Chunks * (MI_SYSTEM_VIEW_BUCKET_SIZE >> PAGE_SHIFT),
                       ControlArea, &MmSystemCacheWs);
    MiUnlockSystemWorkingSet(Thread);

    StartBucket = (ULONG)(((ULONG_PTR)MappedBase - (ULONG_PTR)Session->SystemSpaceViewStart) /
                          MI_SYSTEM_VIEW_BUCKET_SIZE);

    KeAcquireGuardedMutex(Session->SystemSpaceViewLockPointer);
    RtlClearBits(Session->SystemSpaceBitMap, StartBucket, Chunks);
    KeReleaseGuardedMutex(Session->SystemSpaceViewLockPointer);

    OldIrql = MiAcquirePfnLock();
    ASSERT(ControlArea->NumberOfMappedViews != 0);
    ControlArea->NumberOfMappedViews--;
    if (ControlArea->NumberOfSystemCacheViews) ControlArea->NumberOfSystemCacheViews--;
    MiCheckControlArea(ControlArea, OldIrql);

    return STATUS_SUCCESS;
}

/* EXPORTED INTERFACES *******************************************************/

NTSTATUS
NTAPI
MmMapViewInSystemSpace(
    _In_ PVOID Section,
    _Out_ PVOID *MappedBase,
    _Inout_ PSIZE_T ViewSize)
{
    return MiMapViewInSystemSpace((PSECTION)Section, &MmSession, MappedBase, ViewSize, 0, FALSE);
}

NTSTATUS
NTAPI
MmUnmapViewInSystemSpace(
    _In_ PVOID MappedBase)
{
    return MiUnmapViewInSystemSpace(&MmSession, MappedBase);
}

NTSTATUS
NTAPI
MmMapViewInSessionSpace(
    _In_ PVOID Section,
    _Out_ PVOID *MappedBase,
    _Inout_ PSIZE_T ViewSize)
{
    //
    // Session space shares the global system view space
    //
    return MiMapViewInSystemSpace((PSECTION)Section, &MmSession, MappedBase, ViewSize, 0, FALSE);
}

NTSTATUS
NTAPI
MmUnmapViewInSessionSpace(
    _In_ PVOID MappedBase)
{
    return MiUnmapViewInSystemSpace(&MmSession, MappedBase);
}

NTSTATUS
NTAPI
MmCommitSessionMappedView(
    _In_ PVOID MappedAddress,
    _In_ SIZE_T ViewSize)
{
    PCONTROL_AREA ControlArea;
    PSEGMENT Segment;
    SIZE_T MappedSize;
    PMMPTE PointerPte, ProtoPte;
    ULONG_PTR Va;
    SIZE_T Needed = 0;
    KIRQL OldIrql;

    ControlArea = MiLookupSystemView(&MmSession, PAGE_ALIGN(MappedAddress), &MappedSize);
    if (!ControlArea) return STATUS_NOT_MAPPED_VIEW;
    if (ControlArea->FilePointer) return STATUS_ALREADY_COMMITTED;

    Segment = ControlArea->Segment;

    KeAcquireGuardedMutex(&MmSectionCommitMutex);

    for (Va = (ULONG_PTR)PAGE_ALIGN(MappedAddress); Va < (ULONG_PTR)MappedAddress + ViewSize; Va += PAGE_SIZE)
    {
        PointerPte = MiGetPteAddress((PVOID)Va);
        if (!MI_IS_PTE_PROTOTYPE(*PointerPte)) continue;
        ProtoPte = MI_GET_PROTO_ADDRESS(PointerPte);
        if (ProtoPte->u.Long == 0) Needed++;
    }

    if (Needed && !MiChargeCommitment(Needed, NULL))
    {
        KeReleaseGuardedMutex(&MmSectionCommitMutex);
        return STATUS_COMMITMENT_LIMIT;
    }

    OldIrql = MiAcquirePfnLock();
    for (Va = (ULONG_PTR)PAGE_ALIGN(MappedAddress); Va < (ULONG_PTR)MappedAddress + ViewSize; Va += PAGE_SIZE)
    {
        PointerPte = MiGetPteAddress((PVOID)Va);
        if (!MI_IS_PTE_PROTOTYPE(*PointerPte)) continue;
        ProtoPte = MI_GET_PROTO_ADDRESS(PointerPte);
        if (ProtoPte->u.Long == 0) MI_WRITE_INVALID_PTE(ProtoPte, Segment->SegmentPteTemplate);
    }
    MiReleasePfnLock(OldIrql);

    Segment->NumberOfCommittedPages += (ULONG)Needed;
    InterlockedExchangeAddSizeT(&MmSharedCommit, Needed);
    MiTrackCommit(MmCommitPageFileBacked, (SSIZE_T)Needed);

    KeReleaseGuardedMutex(&MmSectionCommitMutex);
    return STATUS_SUCCESS;
}

/* EOF */
