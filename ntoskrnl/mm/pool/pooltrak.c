/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Pool tag tracking and big page allocation table
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "../mi.h"

/* GLOBALS *******************************************************************/

PPOOL_TRACKER_TABLE PoolTrackTable;
SIZE_T PoolTrackTableSize;
PPOOL_TRACKER_BIG_PAGES PoolBigPageTable;
SIZE_T PoolBigPageTableSize;

static SIZE_T PoolTrackTableMask;
static SIZE_T PoolBigPageTableHash;
static SIZE_T ExpPoolBigEntriesInUse;
static KSPIN_LOCK ExpTaggedPoolLock;
static KSPIN_LOCK ExpLargePoolTableLock;

#define EXP_TRACKER_TABLE_SIZE              2048
#define EXP_BIG_TABLE_INITIAL_SIZE          4096
#define TAG_OVERFLOW                        'lfvO'

/* TAG TRACKER ***************************************************************/

FORCEINLINE
SIZE_T
ExpComputeHashForTag(
    _In_ ULONG Tag,
    _In_ SIZE_T BucketMask)
{
    ULONG64 Result = 40543ULL * ((((((Tag >> 24) ^ Tag) >> 16) ^ Tag) >> 8) ^ Tag);
    return (SIZE_T)((Result >> 2) & BucketMask);
}

CODE_SEG("INIT")
VOID
NTAPI
ExpInitializePoolTracking(VOID)
{
    KeInitializeSpinLock(&ExpTaggedPoolLock);
    KeInitializeSpinLock(&ExpLargePoolTableLock);

    //
    // The last tracker entry catches tags that do not fit anymore
    //
    PoolTrackTableSize = EXP_TRACKER_TABLE_SIZE + 1;
    PoolTrackTableMask = EXP_TRACKER_TABLE_SIZE - 1;
    PoolTrackTable = MiAllocatePoolPages(NonPagedPool, PoolTrackTableSize * sizeof(POOL_TRACKER_TABLE));
    if (!PoolTrackTable) KeBugCheckEx(MUST_SUCCEED_POOL_EMPTY, PoolTrackTableSize, 0, 0, 1);
    RtlZeroMemory(PoolTrackTable, PoolTrackTableSize * sizeof(POOL_TRACKER_TABLE));
    PoolTrackTable[EXP_TRACKER_TABLE_SIZE].Key = TAG_OVERFLOW;

    PoolBigPageTableSize = EXP_BIG_TABLE_INITIAL_SIZE;
    PoolBigPageTableHash = PoolBigPageTableSize - 1;
    PoolBigPageTable = MiAllocatePoolPages(NonPagedPool, PoolBigPageTableSize * sizeof(POOL_TRACKER_BIG_PAGES));
    if (!PoolBigPageTable) KeBugCheckEx(MUST_SUCCEED_POOL_EMPTY, PoolBigPageTableSize, 0, 0, 2);
    RtlZeroMemory(PoolBigPageTable, PoolBigPageTableSize * sizeof(POOL_TRACKER_BIG_PAGES));
    {
        SIZE_T i;
        for (i = 0; i < PoolBigPageTableSize; i++)
        {
            PoolBigPageTable[i].Va = (PVOID)POOL_BIG_TABLE_ENTRY_FREE;
        }
    }
    ExpPoolBigEntriesInUse = 0;
}

static
PPOOL_TRACKER_TABLE
ExpFindTrackerEntry(
    _In_ ULONG Key,
    _In_ BOOLEAN Insert)
{
    PPOOL_TRACKER_TABLE Entry;
    SIZE_T Hash, Index;
    KIRQL OldIrql;

    if (!PoolTrackTable) return NULL;

    Hash = ExpComputeHashForTag(Key, PoolTrackTableMask);
    Index = Hash;

    //
    // Lock-free lookup of an existing tag
    //
    do
    {
        Entry = &PoolTrackTable[Index];
        if (Entry->Key == Key) return Entry;
        if (Entry->Key == 0) break;
        Index = (Index + 1) & PoolTrackTableMask;
    } while (Index != Hash);

    if (!Insert) return &PoolTrackTable[EXP_TRACKER_TABLE_SIZE];

    //
    // New tags are claimed under the lock so two processors cannot take the
    // same slot
    //
    KeAcquireSpinLock(&ExpTaggedPoolLock, &OldIrql);
    Index = Hash;
    do
    {
        Entry = &PoolTrackTable[Index];
        if (Entry->Key == Key) break;
        if (Entry->Key == 0)
        {
            Entry->Key = Key;
            break;
        }
        Index = (Index + 1) & PoolTrackTableMask;
        Entry = NULL;
    } while (Index != Hash);
    KeReleaseSpinLock(&ExpTaggedPoolLock, OldIrql);

    return Entry ? Entry : &PoolTrackTable[EXP_TRACKER_TABLE_SIZE];
}

VOID
NTAPI
ExpInsertPoolTracker(
    _In_ ULONG Key,
    _In_ SIZE_T NumberOfBytes,
    _In_ POOL_TYPE PoolType)
{
    PPOOL_TRACKER_TABLE Entry;

    Entry = ExpFindTrackerEntry(Key, TRUE);
    if (!Entry) return;

    if ((PoolType & BASE_POOL_TYPE_MASK) == PagedPool)
    {
        InterlockedIncrement(&Entry->PagedAllocs);
        InterlockedExchangeAddSizeT(&Entry->PagedBytes, NumberOfBytes);
    }
    else
    {
        InterlockedIncrement(&Entry->NonPagedAllocs);
        InterlockedExchangeAddSizeT(&Entry->NonPagedBytes, NumberOfBytes);
    }
}

VOID
NTAPI
ExpRemovePoolTracker(
    _In_ ULONG Key,
    _In_ SIZE_T NumberOfBytes,
    _In_ POOL_TYPE PoolType)
{
    PPOOL_TRACKER_TABLE Entry;

    Entry = ExpFindTrackerEntry(Key, FALSE);
    if (!Entry) return;

    if ((PoolType & BASE_POOL_TYPE_MASK) == PagedPool)
    {
        InterlockedIncrement(&Entry->PagedFrees);
        InterlockedExchangeAddSizeT(&Entry->PagedBytes, (SIZE_T)0 - NumberOfBytes);
    }
    else
    {
        InterlockedIncrement(&Entry->NonPagedFrees);
        InterlockedExchangeAddSizeT(&Entry->NonPagedBytes, (SIZE_T)0 - NumberOfBytes);
    }
}

NTSTATUS
NTAPI
ExGetPoolTagInfo(
    IN PSYSTEM_POOLTAG_INFORMATION SystemInformation,
    IN ULONG SystemInformationLength,
    IN OUT PULONG ReturnLength OPTIONAL)
{
    PPOOL_TRACKER_TABLE Entry;
    PSYSTEM_POOLTAG TagInfo;
    ULONG Count = 0, Fits, Required;
    SIZE_T i;

    for (i = 0; i < PoolTrackTableSize; i++)
    {
        if (PoolTrackTable[i].Key) Count++;
    }

    Required = FIELD_OFFSET(SYSTEM_POOLTAG_INFORMATION, TagInfo) + Count * sizeof(SYSTEM_POOLTAG);
    if (ReturnLength) *ReturnLength = Required;

    if (SystemInformationLength < FIELD_OFFSET(SYSTEM_POOLTAG_INFORMATION, TagInfo))
    {
        return STATUS_INFO_LENGTH_MISMATCH;
    }

    Fits = (SystemInformationLength - FIELD_OFFSET(SYSTEM_POOLTAG_INFORMATION, TagInfo)) / sizeof(SYSTEM_POOLTAG);
    SystemInformation->Count = Count;

    TagInfo = SystemInformation->TagInfo;
    for (i = 0; (i < PoolTrackTableSize) && Fits; i++)
    {
        Entry = &PoolTrackTable[i];
        if (!Entry->Key) continue;

        TagInfo->TagUlong = Entry->Key;
        TagInfo->PagedAllocs = Entry->PagedAllocs;
        TagInfo->PagedFrees = Entry->PagedFrees;
        TagInfo->PagedUsed = Entry->PagedBytes;
        TagInfo->NonPagedAllocs = Entry->NonPagedAllocs;
        TagInfo->NonPagedFrees = Entry->NonPagedFrees;
        TagInfo->NonPagedUsed = Entry->NonPagedBytes;
        TagInfo++;
        Fits--;
    }

    return (Required > SystemInformationLength) ? STATUS_INFO_LENGTH_MISMATCH : STATUS_SUCCESS;
}

/* BIG PAGE TABLE ************************************************************/

FORCEINLINE
SIZE_T
ExpBigPageHash(
    _In_ PVOID Va)
{
    return (SIZE_T)(((ULONG_PTR)Va >> PAGE_SHIFT) * 0x9E3779B1) & PoolBigPageTableHash;
}

static
BOOLEAN
ExpExpandBigPageTable(VOID)
{
    PPOOL_TRACKER_BIG_PAGES NewTable, OldTable;
    SIZE_T NewSize, OldSize, i, Index;

    //
    // Called with the table lock held at DISPATCH_LEVEL; nonpaged pool pages
    // can be allocated there
    //
    OldTable = PoolBigPageTable;
    OldSize = PoolBigPageTableSize;
    NewSize = OldSize * 2;

    NewTable = MiAllocatePoolPages(NonPagedPool, NewSize * sizeof(POOL_TRACKER_BIG_PAGES));
    if (!NewTable) return FALSE;

    for (i = 0; i < NewSize; i++)
    {
        NewTable[i].Va = (PVOID)POOL_BIG_TABLE_ENTRY_FREE;
        NewTable[i].Key = 0;
        NewTable[i].NumberOfPages = 0;
        NewTable[i].QuotaObject = NULL;
    }

    PoolBigPageTable = NewTable;
    PoolBigPageTableSize = NewSize;
    PoolBigPageTableHash = NewSize - 1;

    for (i = 0; i < OldSize; i++)
    {
        if ((ULONG_PTR)OldTable[i].Va & POOL_BIG_TABLE_ENTRY_FREE) continue;

        Index = ExpBigPageHash(OldTable[i].Va);
        while (!((ULONG_PTR)NewTable[Index].Va & POOL_BIG_TABLE_ENTRY_FREE))
        {
            Index = (Index + 1) & PoolBigPageTableHash;
        }
        NewTable[Index] = OldTable[i];
    }

    MiFreePoolPages(OldTable);
    return TRUE;
}

BOOLEAN
NTAPI
ExpAddTagForBigPages(
    _In_ PVOID Va,
    _In_ ULONG Key,
    _In_ ULONG NumberOfPages,
    _In_ POOL_TYPE PoolType,
    _In_opt_ PVOID QuotaObject)
{
    SIZE_T Index, Start;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PoolType);

    if (!PoolBigPageTable) return FALSE;

    KeAcquireSpinLock(&ExpLargePoolTableLock, &OldIrql);

    if ((ExpPoolBigEntriesInUse + 1) > (PoolBigPageTableSize * 3) / 4)
    {
        if (!ExpExpandBigPageTable() && (ExpPoolBigEntriesInUse + 1 >= PoolBigPageTableSize))
        {
            KeReleaseSpinLock(&ExpLargePoolTableLock, OldIrql);
            return FALSE;
        }
    }

    Start = Index = ExpBigPageHash(Va);
    do
    {
        if ((ULONG_PTR)PoolBigPageTable[Index].Va & POOL_BIG_TABLE_ENTRY_FREE)
        {
            PoolBigPageTable[Index].Key = Key;
            PoolBigPageTable[Index].NumberOfPages = NumberOfPages;
            PoolBigPageTable[Index].QuotaObject = QuotaObject;
            PoolBigPageTable[Index].Va = Va;
            ExpPoolBigEntriesInUse++;
            KeReleaseSpinLock(&ExpLargePoolTableLock, OldIrql);
            return TRUE;
        }
        Index = (Index + 1) & PoolBigPageTableHash;
    } while (Index != Start);

    KeReleaseSpinLock(&ExpLargePoolTableLock, OldIrql);
    return FALSE;
}

static
SSIZE_T
ExpFindBigPageEntry(
    _In_ PVOID Va)
{
    SIZE_T Index, Start;

    Start = Index = ExpBigPageHash(Va);
    do
    {
        if (PoolBigPageTable[Index].Va == Va) return (SSIZE_T)Index;

        //
        // Free slots never stop the probe: entries are removed in place
        //
        Index = (Index + 1) & PoolBigPageTableHash;
    } while (Index != Start);

    return -1;
}

ULONG
NTAPI
ExpFindAndRemoveTagBigPages(
    _In_ PVOID Va,
    _Out_ PULONG_PTR BigPages,
    _In_ POOL_TYPE PoolType,
    _Out_opt_ PVOID *QuotaObject)
{
    SSIZE_T Index;
    ULONG Key;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PoolType);

    *BigPages = 0;
    if (QuotaObject) *QuotaObject = NULL;
    if (!PoolBigPageTable) return 0;

    KeAcquireSpinLock(&ExpLargePoolTableLock, &OldIrql);

    Index = ExpFindBigPageEntry(Va);
    if (Index < 0)
    {
        KeReleaseSpinLock(&ExpLargePoolTableLock, OldIrql);
        return 0;
    }

    Key = PoolBigPageTable[Index].Key;
    *BigPages = PoolBigPageTable[Index].NumberOfPages;
    if (QuotaObject) *QuotaObject = PoolBigPageTable[Index].QuotaObject;

    PoolBigPageTable[Index].Va = (PVOID)((ULONG_PTR)Va | POOL_BIG_TABLE_ENTRY_FREE);
    PoolBigPageTable[Index].QuotaObject = NULL;
    ExpPoolBigEntriesInUse--;

    KeReleaseSpinLock(&ExpLargePoolTableLock, OldIrql);
    return Key;
}

PVOID
NTAPI
ExpGetBigPageQuotaObject(
    _In_ PVOID Va,
    _In_ BOOLEAN Remove)
{
    SSIZE_T Index;
    PVOID QuotaObject = NULL;
    KIRQL OldIrql;

    if (!PoolBigPageTable) return NULL;

    KeAcquireSpinLock(&ExpLargePoolTableLock, &OldIrql);
    Index = ExpFindBigPageEntry(Va);
    if (Index >= 0)
    {
        QuotaObject = PoolBigPageTable[Index].QuotaObject;
        if (Remove) PoolBigPageTable[Index].QuotaObject = NULL;
    }
    KeReleaseSpinLock(&ExpLargePoolTableLock, OldIrql);

    return QuotaObject;
}

/* EOF */
