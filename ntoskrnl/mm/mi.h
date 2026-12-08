/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory Manager private definitions
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include "amd64/mi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* POOL TAGS ****************************************************************/

#define TAG_MM                              '  mM'
#define TAG_MM_VAD                          ' daV'
#define TAG_MM_VADL                         'ldaV'
#define TAG_MM_VADS                         'SdaV'
#define TAG_MM_SECTION                      'tSmM'
#define TAG_MM_SEGMENT                      'tSmM'
#define TAG_MM_CONTROL_AREA                 'aCmM'
#define TAG_MM_SUBSECTION                   'bSmM'
#define TAG_MM_EXTEND                       'xEmM'
#define TAG_MM_INPAGE                       'pImM'
#define TAG_MM_WRITER                       'wMmM'
#define TAG_MM_PAGEFILE                     'fPmM'
#define TAG_MM_LOADER                       'dLmM'
#define TAG_MM_SESSION                      'sSmM'
#define TAG_MM_MDL                          'lDmM'
#define TAG_MM_AWE                          'wAmM'
#define TAG_MM_VIEW                         'wVmM'
#define TAG_MM_SECURE                       'eSmM'
#define TAG_MM_WRITE_WATCH                  'wWmM'
#define TAG_MM_IOSPACE                      'oImM'
#define TAG_MM_DRIVER                       'rDmM'
#define TAG_MM_EVENT                        'vEmM'

/* BUGCHECK SUBCODES FOR MEMORY_MANAGEMENT ***********************************/

#define MI_BUGCHECK_PFN_LIST_CORRUPT        0x99
#define MI_BUGCHECK_BAD_SHARE_COUNT         0x1001
#define MI_BUGCHECK_BAD_REFERENCE_COUNT     0x1002
#define MI_BUGCHECK_BAD_PAGE_LOCATION       0x1003
#define MI_BUGCHECK_WSLE_CORRUPT            0x1004
#define MI_BUGCHECK_VAD_CORRUPT             0x1005
#define MI_BUGCHECK_CONTROL_AREA_CORRUPT    0x1006
#define MI_BUGCHECK_SYSTEM_PTE_CORRUPT      0x1007
#define MI_BUGCHECK_POOL_PAGES_CORRUPT      0x1008
#define MI_BUGCHECK_PAGE_TABLE_CORRUPT      0x1009
#define MI_BUGCHECK_COMMIT_UNDERFLOW        0x100A
#define MI_BUGCHECK_INPAGE_CORRUPT          0x100B

/* PAGE FRAME NUMBER DATABASE ************************************************/

//
// Flags carried by every PFN entry
//
typedef struct _MMPFNENTRY
{
    USHORT Modified:1;
    USHORT ReadInProgress:1;
    USHORT WriteInProgress:1;
    USHORT PrototypePte:1;
    USHORT PageLocation:3;
    USHORT RemovalRequested:1;
    USHORT CacheAttribute:2;
    USHORT Rom:1;
    USHORT ParityError:1;
    USHORT InPageError:1;
    USHORT StartOfAllocation:1;
    USHORT EndOfAllocation:1;
    USHORT LockedDown:1;
} MMPFNENTRY;

//
// Cache attribute recorded for a mapped page (MMPFNENTRY.CacheAttribute)
//
typedef enum _MI_PFN_CACHE_ATTRIBUTE
{
    MiNonCached,
    MiCached,
    MiWriteCombined,
    MiNotMapped
} MI_PFN_CACHE_ATTRIBUTE, *PMI_PFN_CACHE_ATTRIBUTE;

//
// Page usage classes for diagnostics (MMPFN.u4.Usage)
//
typedef enum _MI_PFN_USAGE
{
    MiPfnUsageUnknown = 0,
    MiPfnUsageProcessPrivate,
    MiPfnUsageFile,
    MiPfnUsagePageFileBacked,
    MiPfnUsagePageTable,
    MiPfnUsagePagedPool,
    MiPfnUsageNonPagedPool,
    MiPfnUsageSystemPte,
    MiPfnUsageSessionPrivate,
    MiPfnUsageAwe,
    MiPfnUsageDriverLocked,
    MiPfnUsageKernelStack,
    MiPfnUsageDriverImage,
    MiPfnUsageLoader,
    MiPfnUsageContiguous,
    MiPfnUsageMdl,
    MiPfnUsageWorkingSetList,
    MiPfnUsageSystemCache,
    MiPfnUsageMaximum
} MI_PFN_USAGE;

//
// Page frame descriptor: 48 bytes, one per physical page
//
typedef struct _MMPFN
{
    union
    {
        PFN_NUMBER Flink;                   // on a list: next frame
        ULONG WsIndex;                      // active: working set index (private pages)
        struct _MMINPAGE_SUPPORT *InPageSupport; // read in progress
        PVOID Next;                         // free page SLIST / pool owner
        SINGLE_LIST_ENTRY NextStackPfn;     // kernel stack cache
        ULONG_PTR PoolAllocationPages;      // first page of a nonpaged pool run
    } u1;
    PMMPTE PteAddress;                      // PTE or prototype PTE mapping this frame
    union
    {
        PFN_NUMBER Blink;                   // on a list: previous frame
        ULONG_PTR ShareCount;               // active: number of valid PTEs
    } u2;
    union
    {
        struct
        {
            USHORT ReferenceCount;
            MMPFNENTRY e1;
        };
        struct
        {
            USHORT ReferenceCount;
            USHORT ShortFlags;
        } e2;
        ULONG EntireField;
    } u3;
    ULONG UsedPageTableEntries;             // page table pages: non-zero entries
    MMPTE OriginalPte;                      // contents restored when the frame leaves
    union
    {
        struct
        {
            ULONG_PTR PteFrame:MI_PFN_BITS; // frame of the page table holding PteAddress
            ULONG_PTR Priority:3;           // standby list priority
            ULONG_PTR AweAllocation:1;
            ULONG_PTR VerifierAllocation:1;
            ULONG_PTR MustBeCached:1;
            ULONG_PTR Usage:5;              // MI_PFN_USAGE
            ULONG_PTR PoolFree:1;           // nonpaged pool page on a free run
            ULONG_PTR Spare:11;
        };
        ULONG_PTR EntireFrame;
    } u4;
} MMPFN, *PMMPFN;

C_ASSERT(sizeof(MMPFN) == 48);

#define MI_PFN_PRIORITY_DEFAULT             5
#define MI_PFN_PRIORITY_MAXIMUM             7
#define MI_STANDBY_PRIORITIES               8

//
// Colored free and zeroed page lists
//
typedef struct _MMCOLOR_TABLES
{
    PFN_NUMBER Flink;
    PFN_NUMBER Blink;
    PFN_NUMBER Count;
} MMCOLOR_TABLES, *PMMCOLOR_TABLES;

extern PMMPFN MiPfnDatabase;
extern PMMCOLOR_TABLES MmFreePagesByColor[FreePageList + 1];
extern ULONG MmSecondaryColorMask;
extern ULONG MiSystemPageColor;
extern MMPFNLIST MmStandbyPageListByPriority[MI_STANDBY_PRIORITIES];
extern RTL_BITMAP MiPfnBitMap;
extern PMMPFNLIST MmPageLocationList[];

#define MI_PFN_ELEMENT(Index)               (&MiPfnDatabase[(Index)])
#define MI_PFN_INDEX(Pfn)                   ((PFN_NUMBER)((Pfn) - MiPfnDatabase))

//
// A frame whose PTE no longer refers to it (address space or segment gone)
// carries the low bit in PteAddress; it goes to the free list, not standby
//
#define MI_PFN_IS_DELETED(Pfn)              (((ULONG_PTR)(Pfn)->PteAddress & 1) != 0)
#define MI_SET_PFN_DELETED(Pfn)             ((Pfn)->PteAddress = (PMMPTE)((ULONG_PTR)(Pfn)->PteAddress | 1))
#define MI_PFN_PTE_ADDRESS(Pfn)             ((PMMPTE)((ULONG_PTR)(Pfn)->PteAddress & ~(ULONG_PTR)1))

FORCEINLINE
PMMPFN
MiGetPfnEntry(_In_ PFN_NUMBER PageFrameIndex)
{
    if (PageFrameIndex > MmHighestPhysicalPage) return NULL;
    if ((MiPfnBitMap.Buffer != NULL) &&
        !RtlCheckBit(&MiPfnBitMap, (ULONG)PageFrameIndex))
    {
        return NULL;
    }
    return MI_PFN_ELEMENT(PageFrameIndex);
}

FORCEINLINE
BOOLEAN
MiIsPfnRam(_In_ PFN_NUMBER PageFrameIndex)
{
    return (MiGetPfnEntry(PageFrameIndex) != NULL);
}

//
// Page colors are derived from the physical address so that consecutive
// virtual pages land in different cache sets.
//
#define MI_GET_COLOR_FROM_PFN(Pfn)          ((ULONG)((Pfn) & MmSecondaryColorMask))
#define MI_GET_COLOR_FROM_VA(Va, Seed)      ((ULONG)((((ULONG_PTR)(Va) >> PAGE_SHIFT) + (Seed)) & MmSecondaryColorMask))
#define MI_GET_NEXT_COLOR()                 ((ULONG)(InterlockedIncrement((PLONG)&MiSystemPageColor) & MmSecondaryColorMask))

FORCEINLINE
ULONG
MI_GET_NEXT_PROCESS_COLOR(_In_ PEPROCESS Process)
{
    return (ULONG)(Process->NextPageColor++) & MmSecondaryColorMask;
}

/* PFN LOCK *****************************************************************/

_IRQL_raises_(DISPATCH_LEVEL)
_Acquires_lock_(MmPfnLock)
FORCEINLINE
KIRQL
MiAcquirePfnLock(VOID)
{
    return KeAcquireQueuedSpinLock(LockQueuePfnLock);
}

_Releases_lock_(MmPfnLock)
FORCEINLINE
VOID
MiReleasePfnLock(_In_ KIRQL OldIrql)
{
    KeReleaseQueuedSpinLock(LockQueuePfnLock, OldIrql);
}

FORCEINLINE
VOID
MiAcquirePfnLockAtDpcLevel(VOID)
{
    ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);
    KeAcquireQueuedSpinLockAtDpcLevel(&KeGetCurrentPrcb()->LockQueue[LockQueuePfnLock]);
}

FORCEINLINE
VOID
MiReleasePfnLockFromDpcLevel(VOID)
{
    KeReleaseQueuedSpinLockFromDpcLevel(&KeGetCurrentPrcb()->LockQueue[LockQueuePfnLock]);
}

#define MI_ASSERT_PFN_LOCK_HELD()           ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL)

/* AVAILABLE PAGE THRESHOLDS ************************************************/

extern PFN_NUMBER MmMinimumFreePages;
extern PFN_NUMBER MmPlentyFreePages;
extern PFN_NUMBER MmLowMemoryThresholdPages;
extern PFN_NUMBER MmHighMemoryThresholdPages;
extern PFN_NUMBER MmModifiedPageMaximum;
extern PFN_NUMBER MmModifiedPageMinimum;
extern PFN_NUMBER MmMinimumFreePagesToZero;
extern PFN_NUMBER MiZeroedPagesTarget;
extern PKEVENT MiLowMemoryEvent;
extern PKEVENT MiHighMemoryEvent;
extern KEVENT MmAvailablePagesEvent;
extern KEVENT MmZeroingPageEvent;
extern BOOLEAN MmZeroingPageThreadActive;
extern KEVENT MmModifiedPageWriterEvent;
extern KEVENT MmWorkingSetManagerEvent;
extern KEVENT MiMappedPageWriterEvent;

#define MI_MINIMUM_AVAILABLE_PAGES          32
#define MI_FREE_PAGES_FOR_ZEROING           8

//
// Number of resident pages that must stay available for the system to make
// forward progress (used when charging resident available)
//
#define MI_MINIMUM_RESIDENT_AVAILABLE       128

/* WORKING SETS *************************************************************/

typedef ULONG WSLE_NUMBER, *PWSLE_NUMBER;

#define MI_WSLE_VALID                       0x1
#define MI_WSLE_LOCKED_IN_WS                0x2
#define MI_WSLE_LOCKED_IN_MEMORY            0x4
#define MI_WSLE_HASHED                      0x100
#define MI_WSLE_DIRECT                      0x200
#define MI_WSLE_AGE_SHIFT                   10
#define MI_WSLE_AGE_MASK                    (0x3ULL << MI_WSLE_AGE_SHIFT)
#define MI_WSLE_PROTECTION_SHIFT            3
#define MI_WSLE_PROTECTION_MASK             (0x1FULL << MI_WSLE_PROTECTION_SHIFT)
#define MI_WSLE_PROTECTION(P)               ((ULONG_PTR)((P) & 0x1F) << MI_WSLE_PROTECTION_SHIFT)
#define MI_WSLE_FREE_SHIFT                  4
#define MI_WSLE_LIST_END                    ((WSLE_NUMBER)0x0FFFFFFF)
#define MI_WSLE_MAXIMUM_AGE                 3

#define MI_MINIMUM_WORKING_SET              20
#define MI_DEFAULT_MINIMUM_WORKING_SET      50
#define MI_DEFAULT_MAXIMUM_WORKING_SET      345
#define MI_MAXIMUM_WORKING_SET              ((ULONG)((MI_WORKING_SET_LIST_END - MI_WORKING_SET_LIST) / sizeof(MMWSLE)))

#define MI_WSL_HASH_MULTIPLIER              0x9E3779B97F4A7C15ULL

extern PMMWSL MmWorkingSetList;
extern PMMWSLE MmWsle;
extern PMMWSL MmSystemCacheWorkingSetList;
extern PMMWSLE MmSystemCacheWsle;
extern LIST_ENTRY MmWorkingSetExpansionHead;
extern KSPIN_LOCK MmExpansionLock;
extern ULONG MmWorkingSetReductionMin;
extern ULONG MmWorkingSetReductionMax;
extern ULONG MiWorkingSetTrimAge;

FORCEINLINE PVOID MI_WSLE_VA(_In_ PMMWSLE Wsle)
{
    return (PVOID)(Wsle->u1.Long & ~(ULONG_PTR)(PAGE_SIZE - 1));
}

FORCEINLINE BOOLEAN MI_WSLE_IS_VALID(_In_ PMMWSLE Wsle)
{
    return ((Wsle->u1.Long & MI_WSLE_VALID) != 0);
}

FORCEINLINE ULONG MI_WSLE_GET_AGE(_In_ PMMWSLE Wsle)
{
    return (ULONG)((Wsle->u1.Long & MI_WSLE_AGE_MASK) >> MI_WSLE_AGE_SHIFT);
}

FORCEINLINE VOID MI_WSLE_SET_AGE(_Inout_ PMMWSLE Wsle, _In_ ULONG Age)
{
    Wsle->u1.Long = (Wsle->u1.Long & ~MI_WSLE_AGE_MASK) | ((ULONG_PTR)Age << MI_WSLE_AGE_SHIFT);
}

//
// Working set mutex. Taken inside a guarded region so that no APC can
// re-enter the fault path while the working set list is inconsistent.
//
FORCEINLINE
BOOLEAN
MI_IS_SYSTEM_WORKING_SET(_In_ PMMSUPPORT WorkingSet)
{
    return (WorkingSet == &MmSystemCacheWs);
}

FORCEINLINE
VOID
MiLockWorkingSet(_In_ PETHREAD Thread, _In_ PMMSUPPORT WorkingSet)
{
    KeEnterGuardedRegion();
    ExAcquirePushLockExclusive(&WorkingSet->WorkingSetMutex);
    if (MI_IS_SYSTEM_WORKING_SET(WorkingSet))
    {
        Thread->OwnsSystemWorkingSetExclusive = 1;
    }
    else
    {
        Thread->OwnsProcessWorkingSetExclusive = 1;
    }
}

FORCEINLINE
VOID
MiUnlockWorkingSet(_In_ PETHREAD Thread, _In_ PMMSUPPORT WorkingSet)
{
    if (MI_IS_SYSTEM_WORKING_SET(WorkingSet))
    {
        Thread->OwnsSystemWorkingSetExclusive = 0;
    }
    else
    {
        Thread->OwnsProcessWorkingSetExclusive = 0;
    }
    ExReleasePushLockExclusive(&WorkingSet->WorkingSetMutex);
    KeLeaveGuardedRegion();
}

FORCEINLINE
BOOLEAN
MiIsWorkingSetOwner(_In_ PETHREAD Thread, _In_ PMMSUPPORT WorkingSet)
{
    if (MI_IS_SYSTEM_WORKING_SET(WorkingSet)) return Thread->OwnsSystemWorkingSetExclusive;
    return Thread->OwnsProcessWorkingSetExclusive;
}

FORCEINLINE
VOID
MiLockProcessWorkingSet(_In_ PEPROCESS Process, _In_ PETHREAD Thread)
{
    MiLockWorkingSet(Thread, &Process->Vm);
}

FORCEINLINE
VOID
MiUnlockProcessWorkingSet(_In_ PEPROCESS Process, _In_ PETHREAD Thread)
{
    MiUnlockWorkingSet(Thread, &Process->Vm);
}

FORCEINLINE
VOID
MiLockSystemWorkingSet(_In_ PETHREAD Thread)
{
    MiLockWorkingSet(Thread, &MmSystemCacheWs);
}

FORCEINLINE
VOID
MiUnlockSystemWorkingSet(_In_ PETHREAD Thread)
{
    MiUnlockWorkingSet(Thread, &MmSystemCacheWs);
}

//
// Address space (VAD tree) lock
//
FORCEINLINE
VOID
MiLockProcessAddressSpace(_In_ PEPROCESS Process)
{
    KeAcquireGuardedMutex(&Process->AddressCreationLock);
}

FORCEINLINE
VOID
MiUnlockProcessAddressSpace(_In_ PEPROCESS Process)
{
    KeReleaseGuardedMutex(&Process->AddressCreationLock);
}

/* IN-PAGE I/O **************************************************************/

#define MI_MAXIMUM_READ_CLUSTER             16
#define MI_MAXIMUM_WRITE_CLUSTER            16

typedef struct _MMINPAGE_SUPPORT
{
    LIST_ENTRY ListEntry;
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER ReadOffset;
    LONG WaitCount;                         // threads waiting + the issuer
    PETHREAD Thread;
    PFILE_OBJECT FilePointer;
    PMMPTE BasePte;                         // first PTE/proto PTE being read
    PMMPFN Pfn;                             // frame that triggered the read
    BOOLEAN Completed;
    BOOLEAN PrefetchMdl;
    MDL Mdl;
    PFN_NUMBER Page[MI_MAXIMUM_READ_CLUSTER];
} MMINPAGE_SUPPORT, *PMMINPAGE_SUPPORT;

/* PAGING FILES *************************************************************/

#define MI_MAXIMUM_PAGING_FILES             16
#define MI_MINIMUM_PAGEFILE_SIZE            ((256 * _1KB) >> PAGE_SHIFT)
#define MI_PAGEFILE_ALLOCATION_CLUSTER      16

typedef struct _MMPAGING_FILE
{
    PFN_NUMBER Size;                        // current size in pages
    PFN_NUMBER MaximumSize;
    PFN_NUMBER MinimumSize;
    PFN_NUMBER FreeSpace;
    PFN_NUMBER CurrentUsage;
    PFN_NUMBER PeakUsage;
    ULONG Hint;
    ULONG PageFileNumber;
    PFILE_OBJECT File;
    HANDLE FileHandle;
    UNICODE_STRING PageFileName;
    PRTL_BITMAP Bitmap;                     // set bit = slot in use
    BOOLEAN BootPartition;
    BOOLEAN Deleted;
} MMPAGING_FILE, *PMMPAGING_FILE;

extern PMMPAGING_FILE MmPagingFile[MI_MAXIMUM_PAGING_FILES];
extern KSPIN_LOCK MiPageFileLock;
extern KGUARDED_MUTEX MmPageFileCreationLock;

/* MODIFIED PAGE WRITER *****************************************************/

typedef struct _MMMOD_WRITER_MDL_ENTRY
{
    LIST_ENTRY Links;
    LARGE_INTEGER WriteOffset;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    PMMPAGING_FILE PagingFile;              // NULL for mapped file writes
    PCONTROL_AREA ControlArea;              // mapped file writes only
    PFILE_OBJECT File;
    ULONG PageCount;
    ULONG PageFileOffset;                   // first slot (paging file writes)
    MDL Mdl;
    PFN_NUMBER Page[MI_MAXIMUM_WRITE_CLUSTER];
} MMMOD_WRITER_MDL_ENTRY, *PMMMOD_WRITER_MDL_ENTRY;

extern BOOLEAN MiModifiedWriterActive;

/* SYSTEM PTES **************************************************************/

typedef enum _MMSYSTEM_PTE_POOL_TYPE
{
    SystemPteSpace,
    NonPagedPoolExpansion,
    MaximumPtePoolTypes
} MMSYSTEM_PTE_POOL_TYPE;

extern PMMPTE MiSystemPteBase;
extern ULONG MiSystemPteInUse[MaximumPtePoolTypes];

/* SYSTEM VIRTUAL ADDRESS SPACE *********************************************/

typedef enum _MI_SYSTEM_VA_TYPE
{
    MiVaUnused,
    MiVaSessionSpace,
    MiVaProcessSpace,
    MiVaBootLoaded,
    MiVaPfnDatabase,
    MiVaNonPagedPool,
    MiVaPagedPool,
    MiVaSpecialPoolPaged,
    MiVaSystemCache,
    MiVaSystemPtes,
    MiVaHal,
    MiVaSessionGlobalSpace,
    MiVaDriverImages,
    MiVaSpecialPoolNonPaged,
    MiVaMaximumType
} MI_SYSTEM_VA_TYPE;

extern PVOID MiSystemViewStart;
extern SIZE_T MmSystemViewSize;
extern PVOID MiDynamicVaStart;
extern PVOID MiDynamicVaEnd;
extern PVOID MmNonPagedPoolExpansionStart;
extern PFN_NUMBER MmMaximumNonPagedPoolInPages;
extern PVOID MmHyperSpaceEnd;
extern PVOID MiSpecialPoolStart;
extern PVOID MiSpecialPoolEnd;

/* SYSTEM VIEW SPACE ********************************************************/

//
// A section the cache manager made for a file object: its growth never
// changes the size of the file (the file system did that already)
//
#define MI_SECTION_IGNORES_FILE_SIZE(Section)   ((Section)->u.Flags.filler0)

typedef struct _MMVIEW
{
    ULONG_PTR Entry;                        // base VA | number of 64KB chunks
    PCONTROL_AREA ControlArea;
    ULONG64 OffsetPages;                    // first page of the section in the view
} MMVIEW, *PMMVIEW;

typedef struct _MMSESSION
{
    KGUARDED_MUTEX SystemSpaceViewLock;
    PKGUARDED_MUTEX SystemSpaceViewLockPointer;
    PCHAR SystemSpaceViewStart;
    PMMVIEW SystemSpaceViewTable;
    ULONG SystemSpaceHashSize;
    ULONG SystemSpaceHashEntries;
    ULONG SystemSpaceHashKey;
    ULONG BitmapFailures;
    PRTL_BITMAP SystemSpaceBitMap;
} MMSESSION, *PMMSESSION;

#define MI_SYSTEM_VIEW_BUCKET_SIZE          _64K

extern MMSESSION MmSession;

/* SESSIONS *****************************************************************/

typedef struct _MM_SESSION_SPACE_FLAGS
{
    ULONG Initialized:1;
    ULONG DeletePending:1;
    ULONG PoolInitialized:1;
    ULONG DynamicVaInitialized:1;
    ULONG WsInitialized:1;
    ULONG PoolDestroyed:1;
    ULONG ObjectInitialized:1;
    ULONG Filler:25;
} MM_SESSION_SPACE_FLAGS;

typedef struct _MM_SESSION_SPACE
{
    struct _MM_SESSION_SPACE *GlobalVirtualAddress;
    LONG ReferenceCount;
    union
    {
        ULONG LongFlags;
        MM_SESSION_SPACE_FLAGS Flags;
    } u;
    ULONG SessionId;
    LIST_ENTRY ProcessList;
    LARGE_INTEGER LastProcessSwappedOutTime;
    PFN_NUMBER SessionPageDirectoryIndex;
    SIZE_T NonPagablePages;
    SIZE_T CommittedPages;
    PVOID PagedPoolStart;
    PVOID PagedPoolEnd;
    PMMPTE PagedPoolBasePde;
    ULONG Color;
    LONG ResidentProcessCount;
    ULONG SessionPoolAllocationFailures[4];
    LIST_ENTRY ImageList;
    LCID LocaleId;
    ULONG AttachCount;
    KEVENT AttachEvent;
    PEPROCESS LastProcess;
    LONG ProcessReferenceToSession;
    LIST_ENTRY WsListEntry;
    GENERAL_LOOKASIDE Lookaside[SESSION_POOL_LOOKASIDES];
    MMSESSION Session;
    KGUARDED_MUTEX PagedPoolMutex;
    MM_PAGED_POOL_INFO PagedPoolInfo;
    MMSUPPORT Vm;
    PMMWSLE Wsle;
    PDRIVER_UNLOAD Win32KDriverUnload;
    POOL_DESCRIPTOR PagedPool;
    PMMPTE PageTables;
    MMPTE PageDirectory;
} MM_SESSION_SPACE, *PMM_SESSION_SPACE;

extern PMM_SESSION_SPACE MmSessionSpace;
extern PVOID MiSessionSpaceEnd;
extern PVOID MiSessionImageStart;
extern PVOID MiSessionImageEnd;
extern PVOID MiSessionViewStart;
extern PVOID MiSessionPoolStart;
extern PVOID MiSessionPoolEnd;
extern PVOID MiSessionSpaceWs;
extern SIZE_T MmSessionViewSize;
extern SIZE_T MmSessionPoolSize;
extern SIZE_T MmSessionImageSize;
extern PMMPTE MiSessionBasePte;
extern PMMPTE MiSessionLastPte;
extern PMMPTE MiSessionImagePteStart;
extern PMMPTE MiSessionImagePteEnd;
extern LIST_ENTRY MiSessionWsList;
extern LIST_ENTRY MmSessionGlobalList;
extern KGUARDED_MUTEX MiSessionIdMutex;

FORCEINLINE
BOOLEAN
MI_IS_SESSION_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= (ULONG_PTR)MmSessionBase) &&
            ((ULONG_PTR)Address < (ULONG_PTR)MiSessionSpaceEnd));
}

FORCEINLINE
BOOLEAN
MI_IS_SESSION_IMAGE_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= (ULONG_PTR)MiSessionImageStart) &&
            ((ULONG_PTR)Address < (ULONG_PTR)MiSessionImageEnd));
}

FORCEINLINE
BOOLEAN
MI_IS_SESSION_PTE(_In_ PMMPTE Pte)
{
    return ((Pte >= MiSessionBasePte) && (Pte < MiSessionLastPte));
}

/* POOL *********************************************************************/

typedef struct _MMFREE_POOL_ENTRY
{
    LIST_ENTRY List;
    PFN_COUNT Size;
    ULONG Signature;
    struct _MMFREE_POOL_ENTRY *Owner;
} MMFREE_POOL_ENTRY, *PMMFREE_POOL_ENTRY;

#define MM_FREE_POOL_SIGNATURE              'RFmM'
#define MI_MAX_FREE_LIST_HEADS              4

extern LIST_ENTRY MmNonPagedPoolFreeListHead[MI_MAX_FREE_LIST_HEADS];
extern KGUARDED_MUTEX MmPagedPoolMutex;
extern PFN_NUMBER MmAllocatedPagedPoolPages;
extern PFN_NUMBER MmAllocatedNonPagedPoolPages;
extern PFN_NUMBER MiNonPagedPoolPagesReserve;

FORCEINLINE
BOOLEAN
MI_IS_NONPAGED_POOL_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= (ULONG_PTR)MmNonPagedPoolStart) &&
            ((ULONG_PTR)Address < (ULONG_PTR)MmNonPagedPoolEnd));
}

FORCEINLINE
BOOLEAN
MI_IS_PAGED_POOL_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= (ULONG_PTR)MmPagedPoolStart) &&
            ((ULONG_PTR)Address <= (ULONG_PTR)MmPagedPoolEnd));
}

FORCEINLINE
BOOLEAN
MI_IS_SYSTEM_CACHE_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= (ULONG_PTR)MiSystemViewStart) &&
            ((ULONG_PTR)Address < (ULONG_PTR)MiSystemViewStart + MmSystemViewSize));
}

FORCEINLINE
BOOLEAN
MI_IS_SYSTEM_PTE_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= MI_SYSTEM_PTE_START) &&
            ((ULONG_PTR)Address <= MI_SYSTEM_PTE_END));
}

FORCEINLINE
BOOLEAN
MI_IS_KSEG0_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= MI_KSEG0_START) &&
            ((ULONG_PTR)Address <= MI_KSEG0_END));
}

FORCEINLINE
BOOLEAN
MI_IS_PAGE_TABLE_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= PTE_BASE) && ((ULONG_PTR)Address <= PTE_TOP));
}

FORCEINLINE
BOOLEAN
MI_IS_HYPERSPACE_ADDRESS(_In_ PVOID Address)
{
    return (((ULONG_PTR)Address >= MI_HYPER_SPACE_START) &&
            ((ULONG_PTR)Address <= MI_HYPER_SPACE_END));
}

FORCEINLINE
BOOLEAN
MI_IS_USER_ADDRESS(_In_ PVOID Address)
{
    return ((ULONG_PTR)Address <= (ULONG_PTR)MmHighestUserAddress);
}

/* COMMITMENT ***************************************************************/

typedef enum _MI_COMMIT_CHARGE_TYPE
{
    MmCommitPrivate,
    MmCommitPageFileBacked,
    MmCommitPagedPool,
    MmCommitNonPagedPool,
    MmCommitKernelStack,
    MmCommitDriverImages,
    MmCommitSession,
    MmCommitPageTables,
    MmCommitTeb,
    MmCommitProcessCreation,
    MmCommitMaximum
} MI_COMMIT_CHARGE_TYPE;

extern SIZE_T MmCommitChargeByType[MmCommitMaximum];
extern SIZE_T MmSystemCommitReserve;
extern BOOLEAN MiPagingFilesExtensible;

/* SECTIONS *****************************************************************/

//
// Our segment layout appends the first subsection's prototype PTEs to the
// SEGMENT. A data file control area is followed by its first subsection.
//
typedef struct _MI_CONTROL_AREA_HEADER
{
    CONTROL_AREA ControlArea;
    SUBSECTION Subsection;
} MI_CONTROL_AREA_HEADER, *PMI_CONTROL_AREA_HEADER;

#define MI_FIRST_SUBSECTION(ControlArea)    ((PSUBSECTION)((PCONTROL_AREA)(ControlArea) + 1))

//
// Base relocations of an image the memory manager moved to a new base. Every
// page read from the file gets its fixups before anyone can map it, so the
// moved image is shared like one loaded at its own base. Fixups lying wholly
// in a page are kept per page; the few that cross a page boundary keep their
// original 8 bytes, since only half of them comes in with either page.
//
typedef struct _MI_IMAGE_STRADDLER
{
    ULONG Rva;
    ULONG64 Original;
} MI_IMAGE_STRADDLER, *PMI_IMAGE_STRADDLER;

typedef struct _MI_IMAGE_FIXUPS
{
    LONG64 Delta;                           // new base - linked base
    ULONG NumberOfPages;
    ULONG NumberOfStraddlers;
    PMI_IMAGE_STRADDLER Straddlers;
    PUSHORT Offsets;                        // DIR64 fixup offsets inside their page
    ULONG PageStart[ANYSIZE_ARRAY];         // NumberOfPages + 1 indexes into Offsets
} MI_IMAGE_FIXUPS, *PMI_IMAGE_FIXUPS;

//
// Extension of the image control area with image specific data
//
typedef struct _MI_IMAGE_INFORMATION
{
    SECTION_IMAGE_INFORMATION ImageInformation;
    ULONG_PTR ImageBase;                    // base the segment is meant for
    SIZE_T ImageSize;
    ULONG NumberOfSubsections;
    BOOLEAN ImageMappedAtBase;
    PMI_IMAGE_FIXUPS Fixups;                // NULL when the image keeps its linked base
} MI_IMAGE_INFORMATION, *PMI_IMAGE_INFORMATION;

#define MI_GET_IMAGE_INFORMATION(Segment)   CONTAINING_RECORD((Segment)->u2.ImageInformation, \
                                                              MI_IMAGE_INFORMATION, ImageInformation)

extern KGUARDED_MUTEX MmSectionCommitMutex;
extern KGUARDED_MUTEX MmSectionBasedMutex;
extern LIST_ENTRY MmUnusedSegmentList;
extern ULONG MmUnusedSegmentCount;
extern ULONG MmUnusedSegmentTrimLevel;
extern KEVENT MmUnusedSegmentCleanup;
extern LIST_ENTRY MmDereferenceSegmentHeader;
extern KSEMAPHORE MmDereferenceSegmentSemaphore;
extern PCONTROL_AREA MiPhysicalMemoryControlArea;
extern ERESOURCE MmSectionExtendResource;
extern ERESOURCE MmSectionExtendSetResource;
extern PSECTION MiPhysicalMemorySection;

#define MI_SECTION_CREATE_IMAGE             0x1
#define MI_SECTION_CREATE_DATA              0x2

//
// MMVAD extension for views of sections. The NDK MMVAD_LONG has room for the
// extended information; views always use long VADs.
//
#define MI_GET_VAD_PROTECTION(Vad)          ((ULONG)(Vad)->u.VadFlags.Protection)
#define MI_VAD_START_VA(Vad)                ((PVOID)((Vad)->StartingVpn << PAGE_SHIFT))
#define MI_VAD_END_VA(Vad)                  ((PVOID)(((Vad)->EndingVpn << PAGE_SHIFT) | (PAGE_SIZE - 1)))
#define MI_VAD_SIZE_IN_PAGES(Vad)           ((PFN_NUMBER)((Vad)->EndingVpn - (Vad)->StartingVpn + 1))

/* VAD AVL TREES ************************************************************/

typedef enum _MI_TABLE_SEARCH_RESULT
{
    MiTableEmptyTree,
    MiTableFoundNode,
    MiTableInsertAsLeft,
    MiTableInsertAsRight
} MI_TABLE_SEARCH_RESULT;

#define MI_GET_AVL_PARENT(Node)             ((PMMADDRESS_NODE)((ULONG_PTR)(Node)->u1.Parent & ~(ULONG_PTR)3))
#define MI_GET_AVL_BALANCE(Node)            ((LONG)(((LONG_PTR)((ULONG_PTR)(Node)->u1.Parent << 62)) >> 62))

/* LOCKED PAGE TRACKING / SECURE VIEWS **************************************/

typedef struct _MMSECURE_ENTRY
{
    LIST_ENTRY List;
    ULONG_PTR StartVpn;
    ULONG_PTR EndVpn;
    ULONG_PTR Probe;                        // 1: read-only secure, 2: read-write secure
} MMSECURE_ENTRY, *PMMSECURE_ENTRY;

/* WRITE WATCH **************************************************************/

typedef struct _MI_WRITE_WATCH
{
    LIST_ENTRY Links;
    PMMVAD Vad;
    ULONG_PTR StartVpn;
    ULONG_PTR NumberOfPages;
    RTL_BITMAP Bitmap;
    ULONG BitmapBuffer[1];
} MI_WRITE_WATCH, *PMI_WRITE_WATCH;

/* AWE **********************************************************************/

typedef struct _MI_AWE_INFO
{
    EX_PUSH_LOCK PushLock;
    LIST_ENTRY VadList;
    PRTL_BITMAP PhysicalPageBitmap;         // owned frames
    PFN_NUMBER NumberOfPages;
} MI_AWE_INFO, *PMI_AWE_INFO;

/* SYSTEM IMAGES ************************************************************/

typedef struct _MI_UNLOADED_DRIVER
{
    UNICODE_STRING Name;
    PVOID StartAddress;
    PVOID EndAddress;
    LARGE_INTEGER CurrentTime;
} MI_UNLOADED_DRIVER, *PMI_UNLOADED_DRIVER;

#define MI_UNLOADED_DRIVERS                 50

extern KSPIN_LOCK MiLoadedModuleListLock;
extern PLDR_DATA_TABLE_ENTRY MiKernelLdrEntry;
extern PLDR_DATA_TABLE_ENTRY MiHalLdrEntry;
extern BOOLEAN MiBootDriversRelocated;

/* MISCELLANEOUS GLOBALS ****************************************************/

extern PLOADER_PARAMETER_BLOCK MiLoaderBlock;
extern MMPTE ValidKernelPde;
extern MMPTE ValidKernelPte;
extern MMPTE DemandZeroPde;
extern MMPTE DemandZeroPte;
extern MMPTE MmDecommittedPte;
extern MMPTE MiNoAccessPte;
extern PMMPTE MiDebugPte;
extern PVOID MiDebugMapping;
extern PFN_NUMBER MiZeroPageFrame;
extern PFN_NUMBER MmSystemProcessPageDirectory;
extern BOOLEAN MmLargePagesSupported;
extern BOOLEAN MiNoExecuteSupported;
extern ULONG MmLargePageMinimum;
extern PFN_NUMBER MmPagedPoolMaximumDesired;
extern SIZE_T MmMinimumNonPagedPoolSize;
extern ULONG MmMinAdditionNonPagedPoolPerMb;
extern SIZE_T MmDefaultMaximumNonPagedPool;
extern ULONG MmMaxAdditionNonPagedPoolPerMb;
extern ULONG MmMaximumNonPagedPoolPercent;
extern PFN_NUMBER MiKernelStackPages;
extern ULONG MmMaximumDeadKernelStacks;
extern SLIST_HEADER MmDeadStackSListHead;
extern ULONG MmSystemPageDirtyCount;
extern ULONG MmSystemSize;
extern BOOLEAN MiInitializationComplete;
extern ULONG MiPhase;
extern PFN_NUMBER MiLowestPageForContiguous;
extern ULONG MmLargeStackSize;
extern ULONG MiSecondaryColorSeed;

#define MI_KERNEL_STACK_PAGES               (KERNEL_STACK_SIZE >> PAGE_SHIFT)
#define MI_LARGE_STACK_PAGES                (KERNEL_LARGE_STACK_SIZE >> PAGE_SHIFT)
#define MI_LARGE_STACK_COMMIT_PAGES         (KERNEL_LARGE_STACK_COMMIT >> PAGE_SHIFT)

//
// Lock-free statistic helpers
//
#define MI_INCREMENT_COUNTER(c)             InterlockedIncrement((PLONG)&(c))
#define MI_ADD_COUNTER(c, n)                InterlockedExchangeAddSizeT(&(c), (n))
#define MI_SUB_COUNTER(c, n)                InterlockedExchangeAddSizeT(&(c), (SIZE_T)(-(SSIZE_T)(n)))

/* amd64/init.c ************************************************************/

CODE_SEG("INIT")
NTSTATUS
NTAPI
MiInitMachineDependent(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

CODE_SEG("INIT")
PFN_NUMBER
NTAPI
MiEarlyAllocPages(
    _In_ PFN_NUMBER NumberOfPages);

CODE_SEG("INIT")
VOID
NTAPI
MiEarlyMapRange(
    _In_ PVOID StartingAddress,
    _In_ PVOID EndingAddress,
    _In_ BOOLEAN MapLeafPtes);

extern PMEMORY_ALLOCATION_DESCRIPTOR MxFreeDescriptor;
extern MEMORY_ALLOCATION_DESCRIPTOR MxOldFreeDescriptor;
extern PULONG MiNonPagedPoolVaBitMapBuffer;

/* mminit.c *****************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiComputeColorInformation(VOID);

CODE_SEG("INIT")
VOID
NTAPI
MiScanMemoryDescriptors(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

CODE_SEG("INIT")
VOID
NTAPI
MiComputeMemoryThresholds(VOID);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeColorTables(VOID);

CODE_SEG("INIT")
VOID
NTAPI
MiBuildPfnDatabase(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSystemThreads(VOID);

VOID
NTAPI
MiReadRegistryTunables(VOID);

/* pfnlist.c ****************************************************************/

VOID
FASTCALL
MiInsertPageInFreeList(
    _In_ PFN_NUMBER PageFrameIndex);

VOID
FASTCALL
MiInsertPageInZeroedList(
    _In_ PFN_NUMBER PageFrameIndex);

VOID
FASTCALL
MiInsertPageInList(
    _In_ PMMPFNLIST ListHead,
    _In_ PFN_NUMBER PageFrameIndex);

VOID
FASTCALL
MiInsertStandbyListAtFront(
    _In_ PFN_NUMBER PageFrameIndex);

VOID
FASTCALL
MiUnlinkPageFromList(
    _In_ PMMPFN Pfn1);

VOID
FASTCALL
MiUnlinkFreeOrZeroedPage(
    _In_ PMMPFN Pfn1);

PFN_NUMBER
FASTCALL
MiRemoveZeroPage(
    _In_ ULONG Color);

PFN_NUMBER
FASTCALL
MiRemoveZeroPageIfAny(
    _In_ ULONG Color);

PFN_NUMBER
FASTCALL
MiRemoveAnyPage(
    _In_ ULONG Color);

PFN_NUMBER
FASTCALL
MiRemoveFreePageForZeroing(
    _In_ ULONG Color);

VOID
FASTCALL
MiRestoreTransitionPte(
    _In_ PMMPFN Pfn1);

VOID
NTAPI
MiInitializePfn(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte,
    _In_ BOOLEAN Modified);

VOID
NTAPI
MiInitializePfnForOtherProcess(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte,
    _In_ PFN_NUMBER PteFramePage);

VOID
NTAPI
MiInitializePfnAndMakePteValid(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte,
    _In_ MMPTE NewPteContents);

VOID
NTAPI
MiInitializeTransitionPfn(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte);

BOOLEAN
NTAPI
MiEnsureAvailablePageOrWait(
    _In_opt_ PEPROCESS Process,
    _In_ KIRQL OldIrql);

PFN_NUMBER
NTAPI
MiAllocatePfn(
    _In_ PMMPTE PointerPte,
    _In_ ULONG Protection);

BOOLEAN
NTAPI
MiChargeResidentAvailable(
    _In_ PFN_NUMBER NumberOfPages,
    _In_ BOOLEAN PfnLockHeld);

VOID
NTAPI
MiReturnResidentAvailable(
    _In_ PFN_NUMBER NumberOfPages);

VOID
NTAPI
MiSignalAvailablePages(VOID);

/* pfndec.c *****************************************************************/

VOID
NTAPI
MiDecrementShareCount(
    _In_ PMMPFN Pfn1,
    _In_ PFN_NUMBER PageFrameIndex);

VOID
NTAPI
MiDecrementReferenceCount(
    _In_ PMMPFN Pfn1,
    _In_ PFN_NUMBER PageFrameIndex);

VOID
NTAPI
MiReleaseFrame(
    _In_ PMMPFN Pfn1,
    _In_ PFN_NUMBER PageFrameIndex);

VOID
NTAPI
MiDecrementPageTableReferences(
    _In_ PVOID VirtualAddress,
    _In_ PEPROCESS Process);

VOID
NTAPI
MiIncrementPageTableReferences(
    _In_ PVOID VirtualAddress);

VOID
NTAPI
MiReleasePageFileSpace(
    _In_ MMPTE PteContents);

VOID
NTAPI
MiFreePhysicalPages(
    _In_ PPFN_NUMBER PageArray,
    _In_ PFN_NUMBER NumberOfPages);

/* hypermap.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeHyperSpace(VOID);

PVOID
NTAPI
MiMapPageInHyperSpace(
    _In_opt_ PEPROCESS Process,
    _In_ PFN_NUMBER PageFrameIndex,
    _Out_ PKIRQL OldIrql);

VOID
NTAPI
MiUnmapPageInHyperSpace(
    _In_opt_ PEPROCESS Process,
    _In_ PVOID Address,
    _In_ KIRQL OldIrql);

PVOID
NTAPI
MiMapPageInHyperSpaceAtDpc(
    _In_opt_ PEPROCESS Process,
    _In_ PFN_NUMBER PageFrameIndex);

VOID
NTAPI
MiUnmapPageInHyperSpaceFromDpc(
    _In_opt_ PEPROCESS Process,
    _In_ PVOID Address);

PVOID
NTAPI
MiMapPagesInZeroSpace(
    _In_ PPFN_NUMBER PageArray,
    _In_ PFN_NUMBER NumberOfPages);

VOID
NTAPI
MiUnmapPagesInZeroSpace(
    _In_ PVOID VirtualAddress,
    _In_ PFN_NUMBER NumberOfPages);

VOID
NTAPI
MiZeroPhysicalPage(
    _In_ PFN_NUMBER PageFrameIndex);

VOID
NTAPI
MiCopyPhysicalPage(
    _In_ PFN_NUMBER DestinationPage,
    _In_ PFN_NUMBER SourcePage);

VOID
NTAPI
MiCopyFromPhysicalPage(
    _Out_ PVOID Destination,
    _In_ PFN_NUMBER SourcePage,
    _In_ ULONG Offset,
    _In_ ULONG Length);

/* zeropage.c ***************************************************************/

VOID
NTAPI
MiZeroInParallel(VOID);

/* sysptes.c ****************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSystemPtes(
    _In_ PMMPTE StartingPte,
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType);

NTSTATUS
NTAPI
MiFillSystemPageDirectory(
    _In_ PVOID Base,
    _In_ SIZE_T NumberOfBytes);

PMMPTE
NTAPI
MiReserveSystemPtes(
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType);

PMMPTE
NTAPI
MiReserveAlignedSystemPtes(
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType,
    _In_ ULONG Alignment);

VOID
NTAPI
MiReleaseSystemPtes(
    _In_ PMMPTE StartingPte,
    _In_ ULONG NumberOfPtes,
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType);

VOID
NTAPI
MiFlushDeferredSystemPtes(
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType);

ULONG
NTAPI
MiGetSystemPteFreeCount(
    _In_ MMSYSTEM_PTE_POOL_TYPE PoolType);

PVOID
NTAPI
MiMapPagesToSystemPtes(
    _In_ PPFN_NUMBER PageArray,
    _In_ PFN_NUMBER NumberOfPages,
    _In_ ULONG Protection,
    _In_ MI_PFN_CACHE_ATTRIBUTE CacheAttribute);

VOID
NTAPI
MiUnmapSystemPtes(
    _In_ PVOID BaseAddress,
    _In_ PFN_NUMBER NumberOfPages);

/* allocpag.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeNonPagedPool(VOID);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializePagedPool(VOID);

PVOID
NTAPI
MiAllocatePoolPages(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T SizeInBytes);

ULONG
NTAPI
MiFreePoolPages(
    _In_ PVOID StartingAddress);

POOL_TYPE
NTAPI
MmDeterminePoolType(
    _In_ PVOID VirtualAddress);

SIZE_T
NTAPI
MiGetPoolAllocationSize(
    _In_ PVOID StartingAddress);

BOOLEAN
NTAPI
MiIsPoolPageAllocationStart(
    _In_ PVOID StartingAddress);

/* addrsup.c ****************************************************************/

MI_TABLE_SEARCH_RESULT
NTAPI
MiFindNodeOrParent(
    _In_ PMM_AVL_TABLE Table,
    _In_ ULONG_PTR StartingVpn,
    _Out_ PMMADDRESS_NODE *NodeOrParent);

VOID
NTAPI
MiInsertNode(
    _In_ PMM_AVL_TABLE Table,
    _In_ PMMADDRESS_NODE NewNode,
    _In_ PMMADDRESS_NODE Parent,
    _In_ MI_TABLE_SEARCH_RESULT Result);

VOID
NTAPI
MiRemoveNode(
    _In_ PMM_AVL_TABLE Table,
    _In_ PMMADDRESS_NODE Node);

PMMADDRESS_NODE
NTAPI
MiLocateAddressInTree(
    _In_ ULONG_PTR Vpn,
    _In_ PMM_AVL_TABLE Table);

PMMADDRESS_NODE
NTAPI
MiCheckForConflictingNode(
    _In_ ULONG_PTR StartVpn,
    _In_ ULONG_PTR EndVpn,
    _In_ PMM_AVL_TABLE Table);

PMMADDRESS_NODE
NTAPI
MiGetFirstNode(
    _In_ PMM_AVL_TABLE Table);

PMMADDRESS_NODE
NTAPI
MiGetNextNode(
    _In_ PMMADDRESS_NODE Node);

PMMADDRESS_NODE
NTAPI
MiGetPreviousNode(
    _In_ PMMADDRESS_NODE Node);

NTSTATUS
NTAPI
MiFindEmptyAddressRangeInTree(
    _In_ SIZE_T SizeOfRange,
    _In_ ULONG_PTR Alignment,
    _In_ PMM_AVL_TABLE Table,
    _In_ ULONG_PTR LowestAddress,
    _In_ ULONG_PTR HighestAddress,
    _Out_ PULONG_PTR Base);

NTSTATUS
NTAPI
MiFindEmptyAddressRangeDownTree(
    _In_ SIZE_T SizeOfRange,
    _In_ ULONG_PTR HighestAddressToEndAt,
    _In_ ULONG_PTR Alignment,
    _In_ PMM_AVL_TABLE Table,
    _In_ ULONG_PTR LowestAddress,
    _Out_ PULONG_PTR Base);

BOOLEAN
NTAPI
MiCheckAvlTable(
    _In_ PMM_AVL_TABLE Table);

/* vadtree.c ****************************************************************/

NTSTATUS
NTAPI
MiInsertVad(
    _In_ PMMVAD Vad,
    _In_ PEPROCESS Process);

VOID
NTAPI
MiRemoveVad(
    _In_ PMMVAD Vad,
    _In_ PEPROCESS Process);

PMMVAD
NTAPI
MiLocateAddress(
    _In_ PVOID VirtualAddress);

PMMVAD
NTAPI
MiLocateVad(
    _In_ PEPROCESS Process,
    _In_ PVOID VirtualAddress);

PMMVAD
NTAPI
MiCheckForConflictingVad(
    _In_ PEPROCESS Process,
    _In_ PVOID StartingAddress,
    _In_ PVOID EndingAddress);

NTSTATUS
NTAPI
MiFindEmptyAddressRange(
    _In_ PEPROCESS Process,
    _In_ SIZE_T SizeOfRange,
    _In_ ULONG_PTR Alignment,
    _In_ ULONG_PTR ZeroBits,
    _In_ BOOLEAN TopDown,
    _Out_ PVOID *Base);

NTSTATUS
NTAPI
MiInsertVadAtAddress(
    _In_ PEPROCESS Process,
    _In_ PMMVAD Vad,
    _Inout_ PVOID *BaseAddress,
    _In_ SIZE_T ViewSize,
    _In_ ULONG_PTR ZeroBits,
    _In_ ULONG_PTR Alignment,
    _In_ ULONG AllocationType);

VOID
NTAPI
MiFreeVad(
    _In_ PMMVAD Vad);

PMMVAD
NTAPI
MiAllocateVad(
    _In_ BOOLEAN LongVad);

/* procsup.c ****************************************************************/

NTSTATUS
NTAPI
MiCreatePebOrTeb(
    _In_ PEPROCESS Process,
    _In_ ULONG Size,
    _Out_ PULONG_PTR BaseAddress);

VOID
NTAPI
MiDeleteAddressSpacePages(
    _In_ PEPROCESS Process);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeKernelStacks(VOID);

/* wslist.c *****************************************************************/

VOID
NTAPI
MiInitializeWorkingSetList(
    _In_ PEPROCESS CurrentProcess);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSystemCacheWorkingSet(VOID);

BOOLEAN
NTAPI
MiEnsureFreeWsle(
    _In_ PMMSUPPORT WsInfo);

WSLE_NUMBER
NTAPI
MiAllocateWsle(
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMPTE PointerPte,
    _In_ PMMPFN Pfn1,
    _In_ ULONG_PTR WsleMask);

VOID
NTAPI
MiRemoveWsle(
    _In_ WSLE_NUMBER Entry,
    _In_ PMMWSL WorkingSetList);

VOID
NTAPI
MiReleaseWsle(
    _In_ WSLE_NUMBER Entry,
    _In_ PMMSUPPORT WsInfo);

WSLE_NUMBER
NTAPI
MiLocateWsle(
    _In_ PVOID VirtualAddress,
    _In_ PMMWSL WorkingSetList,
    _In_ WSLE_NUMBER WsPfnIndex);

BOOLEAN
NTAPI
MiFreeWsle(
    _In_ WSLE_NUMBER WorkingSetIndex,
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMPTE PointerPte);

VOID
NTAPI
MiRemoveWsleForAddress(
    _In_ PVOID VirtualAddress,
    _In_ PMMSUPPORT WsInfo,
    _In_ PMMPFN Pfn1);

ULONG
NTAPI
MiTrimWorkingSet(
    _In_ ULONG Reduction,
    _In_ PMMSUPPORT WsInfo,
    _In_ ULONG TrimAge);

VOID
NTAPI
MiAgeWorkingSet(
    _In_ PMMSUPPORT WsInfo);

VOID
NTAPI
MiEmptyWorkingSet(
    _In_ PMMSUPPORT WsInfo);

FORCEINLINE
PMMWSL
MiGetWorkingSetList(_In_ PMMSUPPORT WsInfo)
{
    return WsInfo->VmWorkingSetList;
}

/* wsmanage.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeWorkingSetManager(VOID);

VOID
NTAPI
MiInsertWorkingSetIntoExpansionList(
    _In_ PMMSUPPORT WsInfo);

VOID
NTAPI
MiRemoveWorkingSetFromExpansionList(
    _In_ PMMSUPPORT WsInfo);

VOID
NTAPI
MiTrimAllSystemPageableMemory(VOID);

/* pagfault.c ***************************************************************/

NTSTATUS
NTAPI
MiDispatchFault(
    _In_ ULONG FaultCode,
    _In_ PVOID VirtualAddress,
    _In_ PMMPTE PointerPte,
    _In_opt_ PMMPTE PointerProtoPte,
    _In_ BOOLEAN RecheckAccess,
    _In_opt_ PEPROCESS Process,
    _In_ PMMSUPPORT WsInfo,
    _In_opt_ PMMVAD Vad);

NTSTATUS
NTAPI
MiResolveDemandZeroFault(
    _In_ PVOID VirtualAddress,
    _In_ PMMPTE PointerPte,
    _In_ ULONG Protection,
    _In_opt_ PEPROCESS Process,
    _In_ PMMSUPPORT WsInfo);

NTSTATUS
NTAPI
MiCopyOnWrite(
    _In_ PVOID FaultingAddress,
    _In_ PMMPTE PointerPte,
    _In_ PMMSUPPORT WsInfo);

NTSTATUS
NTAPI
MiMakeSystemAddressValid(
    _In_ PVOID VirtualAddress,
    _In_opt_ PEPROCESS CurrentProcess);

BOOLEAN
NTAPI
MiMakeSystemAddressValidPfn(
    _In_ PVOID VirtualAddress,
    _In_ KIRQL OldIrql);

PMMPTE
NTAPI
MiGetProtoPteAddress(
    _In_ PMMVAD Vad,
    _In_ ULONG_PTR Vpn);

NTSTATUS
NTAPI
MiReadPrototypePte(
    _In_ PMMPTE ProtoPte);

VOID
NTAPI
MiPrefetchVirtualRange(
    _In_ PEPROCESS Process,
    _In_ PVOID StartingAddress,
    _In_ SIZE_T NumberOfBytes);

/* mmfault.c ****************************************************************/

NTSTATUS
NTAPI
MiMakePdeExistAndMakeValid(
    _In_ PMMPTE PointerPde,
    _In_ PEPROCESS TargetProcess,
    _In_ BOOLEAN UserMapping);

NTSTATUS
NTAPI
MiMakePageTablesExist(
    _In_ PVOID VirtualAddress,
    _In_opt_ PEPROCESS Process);

/* acceschk.c ***************************************************************/

NTSTATUS
NTAPI
MiAccessCheck(
    _In_ PMMPTE PointerPte,
    _In_ BOOLEAN WriteOperation,
    _In_ KPROCESSOR_MODE PreviousMode,
    _In_ ULONG Protection,
    _In_ BOOLEAN ExecuteOperation);

NTSTATUS
NTAPI
MiCheckForUserStackOverflow(
    _In_ PVOID FaultingAddress);

PMMPTE
NTAPI
MiCheckVirtualAddress(
    _In_ PVOID VirtualAddress,
    _Out_ PULONG ProtectCode,
    _Out_ PMMVAD *ProtoVad);

ULONG
NTAPI
MiMakeProtectionMask(
    _In_ ULONG Win32Protect);

ULONG
NTAPI
MiProtectionToWin32(
    _In_ ULONG ProtectionMask);

BOOLEAN
NTAPI
MiIsProtectionCompatible(
    _In_ ULONG SectionPageProtection,
    _In_ ULONG NewSectionPageProtection);

/* deleteva.c ***************************************************************/

VOID
NTAPI
MiDeleteVirtualAddresses(
    _In_ ULONG_PTR StartingAddress,
    _In_ ULONG_PTR EndingAddress,
    _In_opt_ PMMVAD Vad);

VOID
NTAPI
MiDeletePte(
    _In_ PMMPTE PointerPte,
    _In_ PVOID VirtualAddress,
    _In_ PEPROCESS CurrentProcess,
    _In_opt_ PMMPTE PrototypePte);

VOID
NTAPI
MiDeletePageTablesForRange(
    _In_ ULONG_PTR StartingAddress,
    _In_ ULONG_PTR EndingAddress,
    _In_ PEPROCESS Process);

ULONG
NTAPI
MiDecommitPages(
    _In_ PVOID StartingAddress,
    _In_ PMMPTE EndingPte,
    _In_ PEPROCESS Process,
    _In_ PMMVAD Vad);

VOID
NTAPI
MiRemoveMappedPtes(
    _In_ PVOID BaseAddress,
    _In_ PFN_NUMBER NumberOfPtes,
    _In_ PCONTROL_AREA ControlArea,
    _In_ PMMSUPPORT WsInfo);

/* allocvm.c / freevm.c / protect.c / queryvm.c ****************************/

NTSTATUS
NTAPI
MiAllocateVirtualMemory(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _Inout_ PSIZE_T RegionSize,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect);

NTSTATUS
NTAPI
MiFreeVirtualMemory(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T RegionSize,
    _In_ ULONG FreeType);

NTSTATUS
NTAPI
MiProtectVirtualMemory(
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _Inout_ PSIZE_T NumberOfBytesToProtect,
    _In_ ULONG NewAccessProtection,
    _Out_ PULONG OldAccessProtection);

ULONG
NTAPI
MiQueryAddressState(
    _In_ PVOID Va,
    _In_ PMMVAD Vad,
    _In_ PEPROCESS TargetProcess,
    _Out_ PULONG ReturnedProtect,
    _Out_ PVOID *NextVa);

ULONG
NTAPI
MiGetPageProtection(
    _In_ PMMPTE PointerPte);

/* mmquota.c ****************************************************************/

BOOLEAN
NTAPI
MiChargeCommitment(
    _In_ SIZE_T QuotaCharge,
    _In_opt_ PEPROCESS Process);

BOOLEAN
NTAPI
MiChargeCommitmentCantExpand(
    _In_ SIZE_T QuotaCharge,
    _In_ BOOLEAN MustSucceed);

VOID
NTAPI
MiReturnCommitment(
    _In_ SIZE_T QuotaCharge);

NTSTATUS
NTAPI
MiChargeProcessCommitment(
    _In_ PEPROCESS Process,
    _In_ SIZE_T Pages,
    _In_ MI_COMMIT_CHARGE_TYPE Type);

VOID
NTAPI
MiReturnProcessCommitment(
    _In_ PEPROCESS Process,
    _In_ SIZE_T Pages,
    _In_ MI_COMMIT_CHARGE_TYPE Type);

VOID
NTAPI
MiTrackCommit(
    _In_ MI_COMMIT_CHARGE_TYPE Type,
    _In_ SSIZE_T Pages);

/* creasect.c ***************************************************************/

NTSTATUS
NTAPI
MiCreateDataFileMap(
    _In_ PFILE_OBJECT File,
    _Out_ PSEGMENT *Segment,
    _In_ PUINT64 MaximumSize,
    _In_ ULONG SectionPageProtection,
    _In_ ULONG AllocationAttributes,
    _In_ BOOLEAN IgnoreFileSizing);

NTSTATUS
NTAPI
MiCreatePagingFileMap(
    _Out_ PSEGMENT *Segment,
    _In_ PUINT64 MaximumSize,
    _In_ ULONG ProtectionMask,
    _In_ ULONG AllocationAttributes);

NTSTATUS
NTAPI
MiCreateImageFileMap(
    _In_ PFILE_OBJECT File,
    _In_ BOOLEAN MayRelocate,
    _Out_ PSEGMENT *Segment);

NTSTATUS
NTAPI
MiReadFileBytes(
    _In_ PFILE_OBJECT File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _In_ LONGLONG Offset);

NTSTATUS
NTAPI
MiGetFileSize(
    _In_ PFILE_OBJECT File,
    _Out_ PLARGE_INTEGER FileSize);

NTSTATUS
NTAPI
MiSetFileSize(
    _In_ PFILE_OBJECT File,
    _In_ PLARGE_INTEGER FileSize);

/* imgsect.c ****************************************************************/

NTSTATUS
NTAPI
MiVerifyImageHeader(
    _In_ PIMAGE_NT_HEADERS NtHeader,
    _In_ PIMAGE_DOS_HEADER DosHeader,
    _In_ ULONG NtHeaderSize);

ULONG
NTAPI
MiImageSectionProtection(
    _In_ ULONG SectionCharacteristics);

/* aslr.c *******************************************************************/

VOID
NTAPI
MiRelocateImageSegment(
    _In_ PFILE_OBJECT File,
    _In_ PIMAGE_DOS_HEADER DosHeader,
    _In_ PIMAGE_NT_HEADERS64 NtHeaders,
    _In_ LONGLONG FileSize,
    _In_ PSEGMENT Segment);

VOID
NTAPI
MiApplyImageFixups(
    _In_ PMI_IMAGE_FIXUPS Fixups,
    _In_ ULONG PageIndex,
    _Inout_ PVOID PageVa);

VOID
NTAPI
MiFreeImageFixups(
    _In_ PSEGMENT Segment);

/* sectsup.c ****************************************************************/

VOID
NTAPI
MiDereferenceControlArea(
    _In_ PCONTROL_AREA ControlArea);

VOID
NTAPI
MiCheckControlArea(
    _In_ PCONTROL_AREA ControlArea,
    _In_ KIRQL OldIrql);

VOID
NTAPI
MiSegmentDelete(
    _In_ PSEGMENT Segment);

VOID
NTAPI
MiInsertUnusedSegment(
    _In_ PCONTROL_AREA ControlArea);

VOID
NTAPI
MiRemoveUnusedSegment(
    _In_ PCONTROL_AREA ControlArea);

BOOLEAN
NTAPI
MiCheckControlAreaStatus(
    _In_ ULONG SectionCheckType,
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointers,
    _In_ BOOLEAN DelayClose,
    _Out_ PCONTROL_AREA *ControlAreaOut,
    _Out_ PKIRQL OldIrql);

VOID
NTAPI
MiCleanSection(
    _In_ PCONTROL_AREA ControlArea,
    _In_ BOOLEAN DirtyDataPagesOk);

PSUBSECTION
NTAPI
MiGetSubsectionForProto(
    _In_ PCONTROL_AREA ControlArea,
    _In_ PMMPTE ProtoPte);

PMMPTE
NTAPI
MiGetProtoPteForOffset(
    _In_ PCONTROL_AREA ControlArea,
    _In_ ULONG64 PageOffset,
    _Out_opt_ PSUBSECTION *SubsectionOut);

ULONG64
NTAPI
MiStartingOffset(
    _In_ PSUBSECTION Subsection,
    _In_ PMMPTE PteAddress);

VOID
NTAPI
MiDeleteSegmentPages(
    _In_ PSEGMENT Segment);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSectionSupport(VOID);

VOID
NTAPI
MiDereferenceSegmentThread(
    _In_ PVOID StartContext);

VOID
NTAPI
MiSectionDelete(
    _In_ PVOID Object);

/* mapview.c / umapview.c ***************************************************/

NTSTATUS
NTAPI
MiMapViewOfSection(
    _In_ PSECTION Section,
    _In_ PEPROCESS Process,
    _Inout_ PVOID *BaseAddress,
    _In_ ULONG_PTR ZeroBits,
    _In_ SIZE_T CommitSize,
    _Inout_opt_ PLARGE_INTEGER SectionOffset,
    _Inout_ PSIZE_T ViewSize,
    _In_ SECTION_INHERIT InheritDisposition,
    _In_ ULONG AllocationType,
    _In_ ULONG Protect);

NTSTATUS
NTAPI
MiUnmapViewOfSection(
    _In_ PEPROCESS Process,
    _In_ PVOID BaseAddress,
    _In_ ULONG Flags);

VOID
NTAPI
MiRemoveMappedView(
    _In_ PEPROCESS CurrentProcess,
    _In_ PMMVAD Vad);

/* sysview.c ****************************************************************/

CODE_SEG("INIT")
BOOLEAN
NTAPI
MiInitializeSystemSpaceMap(
    _In_ PMMSESSION InputSession);

NTSTATUS
NTAPI
MiMapViewInSystemSpace(
    _In_ PSECTION Section,
    _In_ PMMSESSION Session,
    _Out_ PVOID *MappedBase,
    _Inout_ PSIZE_T ViewSize,
    _In_ ULONG64 SectionOffsetPages,
    _In_ BOOLEAN SystemCache);

NTSTATUS
NTAPI
MiUnmapViewInSystemSpace(
    _In_ PMMSESSION Session,
    _In_ PVOID MappedBase);

PCONTROL_AREA
NTAPI
MiLookupSystemView(
    _In_ PMMSESSION Session,
    _In_ PVOID MappedBase,
    _Out_opt_ PSIZE_T ViewSize);

BOOLEAN
NTAPI
MiCheckSystemViewPte(
    _In_ PVOID Address,
    _In_ PMMPTE PointerPte);

/* flushsec.c ***************************************************************/

NTSTATUS
NTAPI
MiFlushSectionInternal(
    _In_ PMMPTE StartingPte,
    _In_ PMMPTE FinalPte,
    _In_ PSUBSECTION FirstSubsection,
    _In_ PSUBSECTION LastSubsection,
    _In_ BOOLEAN Synchronize,
    _Out_ PIO_STATUS_BLOCK IoStatus);

NTSTATUS
NTAPI
MiWritePageRun(
    _In_ PFILE_OBJECT File,
    _In_ PLARGE_INTEGER Offset,
    _In_reads_(Count) PPFN_NUMBER Pages,
    _In_ ULONG Count,
    _In_ ULONG ByteCount,
    _Out_ PIO_STATUS_BLOCK IoStatus);

NTSTATUS
NTAPI
MmFlushSection(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ SIZE_T RegionSize,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _In_ ULONG AcquireFile);

BOOLEAN
NTAPI
MmPurgeSection(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ SIZE_T RegionSize,
    _In_ ULONG IgnoreCacheViews);

/* pagefile.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializePagingFiles(VOID);

ULONG
NTAPI
MiAllocatePageFileSpace(
    _In_ ULONG NumberOfPages,
    _Out_ PULONG PageFileIndex);

VOID
NTAPI
MiFreePageFileSpace(
    _In_ ULONG PageFileIndex,
    _In_ ULONG PageFileOffset,
    _In_ ULONG NumberOfPages);

NTSTATUS
NTAPI
MiReadPageFile(
    _In_ PMMINPAGE_SUPPORT InPage,
    _In_ ULONG PageFileIndex,
    _In_ ULONG PageFileOffset);

BOOLEAN
NTAPI
MiExtendPagingFiles(
    _In_ SIZE_T DesiredPages);

/* modwrite.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeModifiedWriter(VOID);

VOID
NTAPI
MiModifiedPageWriter(
    _In_ PVOID StartContext);

VOID
NTAPI
MiWriteModifiedPagesForControlArea(
    _In_ PCONTROL_AREA ControlArea);

NTSTATUS
NTAPI
MiWriteModifiedPagesNow(
    _In_ BOOLEAN Wait);

FORCEINLINE
VOID
MiSignalModifiedWriter(VOID)
{
    KeSetEvent(&MmModifiedPageWriterEvent, IO_NO_INCREMENT, FALSE);
}

/* inpage.c *****************************************************************/

PMMINPAGE_SUPPORT
NTAPI
MiGetInPageSupportBlock(
    _In_ BOOLEAN PfnLockHeld);

VOID
NTAPI
MiFreeInPageSupportBlock(
    _In_ PMMINPAGE_SUPPORT Support);

NTSTATUS
NTAPI
MiWaitForInPageComplete(
    _In_ PMMPFN Pfn1,
    _In_ PMMINPAGE_SUPPORT Support);

VOID
NTAPI
MiCompleteInPage(
    _In_ PMMINPAGE_SUPPORT Support,
    _In_ NTSTATUS Status);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeInPageSupport(VOID);

/* iosup.c / iospace.c / contmem.c / physical.c *****************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeIoSpaceTracking(VOID);

MI_PFN_CACHE_ATTRIBUTE
NTAPI
MiTranslateCacheType(
    _In_ MEMORY_CACHING_TYPE CacheType,
    _In_ BOOLEAN IoSpace);

ULONG
NTAPI
MiCacheAttributeToProtection(
    _In_ MI_PFN_CACHE_ATTRIBUTE CacheAttribute,
    _In_ ULONG Protection);

PVOID
NTAPI
MiAllocateContiguousMemory(
    _In_ SIZE_T NumberOfBytes,
    _In_ PFN_NUMBER LowestAcceptablePfn,
    _In_ PFN_NUMBER HighestAcceptablePfn,
    _In_ PFN_NUMBER BoundaryPfn,
    _In_ MEMORY_CACHING_TYPE CacheType);

PFN_NUMBER
NTAPI
MiFindContiguousPages(
    _In_ PFN_NUMBER LowestPfn,
    _In_ PFN_NUMBER HighestPfn,
    _In_ PFN_NUMBER BoundaryPfn,
    _In_ PFN_NUMBER SizeInPages,
    _In_ MEMORY_CACHING_TYPE CacheType);

VOID
NTAPI
MiFreeContiguousPages(
    _In_ PFN_NUMBER BasePage,
    _In_ PFN_NUMBER NumberOfPages);

BOOLEAN
NTAPI
MiIsFrameIoSpace(
    _In_ PFN_NUMBER PageFrameIndex);

/* session.c ****************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSessionSpaceLayout(VOID);

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSessionIds(VOID);

VOID
NTAPI
MiSessionAddProcess(
    _In_ PEPROCESS NewProcess);

VOID
NTAPI
MiSessionRemoveProcess(VOID);

NTSTATUS
NTAPI
MiSessionCommitPageTables(
    _In_ PVOID StartVa,
    _In_ PVOID EndVa);

VOID
NTAPI
MiInitializeSessionPool(VOID);

/* sysload.c / ldrsup.c / drvpage.c *****************************************/

CODE_SEG("INIT")
BOOLEAN
NTAPI
MiInitializeLoadedModuleList(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

CODE_SEG("INIT")
VOID
NTAPI
MiReloadBootLoadedDrivers(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

CODE_SEG("INIT")
VOID
NTAPI
MiFreeInitializationCode(VOID);

VOID
NTAPI
MiProcessLoaderEntry(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry,
    _In_ BOOLEAN Insert);

PLDR_DATA_TABLE_ENTRY
NTAPI
MiLookupDataTableEntry(
    _In_ PVOID Address);

VOID
NTAPI
MiSetSystemCodeProtection(
    _In_ PMMPTE FirstPte,
    _In_ PMMPTE LastPte,
    _In_ ULONG Protection);

VOID
NTAPI
MiWriteProtectSystemImage(
    _In_ PVOID ImageBase);

PVOID
NTAPI
MiFindExportedRoutineByName(
    _In_ PVOID DllBase,
    _In_ PANSI_STRING ExportName);

NTSTATUS
NTAPI
MiSnapThunk(
    _In_ PVOID DllBase,
    _In_ PVOID ImageBase,
    _In_ PIMAGE_THUNK_DATA Name,
    _In_ PIMAGE_THUNK_DATA Address,
    _In_ PIMAGE_EXPORT_DIRECTORY ExportDirectory,
    _In_ ULONG ExportSize,
    _In_ BOOLEAN SnapForwarder,
    _Out_ PCHAR *MissingApi);

VOID
NTAPI
MiRememberUnloadedDriver(
    _In_ PUNICODE_STRING DriverName,
    _In_ PVOID Address,
    _In_ ULONG Length);

/* specpool.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSpecialPool(VOID);

BOOLEAN
NTAPI
MmUseSpecialPool(
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag);

PVOID
NTAPI
MmAllocateSpecialPool(
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG Tag,
    _In_ POOL_TYPE PoolType,
    _In_ ULONG SpecialType);

VOID
NTAPI
MmFreeSpecialPool(
    _In_ PVOID P);

/* verifier.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeDriverVerifier(VOID);

BOOLEAN
NTAPI
MiIsDriverVerified(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry);

/* debugsup.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeDebuggerMapping(VOID);

/* shutdown.c ***************************************************************/

/* largepag.c ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeLargePageSupport(VOID);

PFN_NUMBER
NTAPI
MiAllocateLargePage(
    _In_ ULONG Color,
    _In_ MI_PFN_CACHE_ATTRIBUTE CacheAttribute);

VOID
NTAPI
MiFreeLargePage(
    _In_ PFN_NUMBER BasePage);

/* expool.c *****************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
InitializePool(
    _In_ POOL_TYPE PoolType,
    _In_ ULONG Threshold);

CODE_SEG("INIT")
VOID
NTAPI
ExpInitializePoolTracking(VOID);

VOID
NTAPI
ExpInitializeSessionPool(
    _In_ PPOOL_DESCRIPTOR PoolDescriptor,
    _In_ PKGUARDED_MUTEX PoolLock);

VOID
NTAPI
ExpInsertPoolTracker(
    _In_ ULONG Key,
    _In_ SIZE_T NumberOfBytes,
    _In_ POOL_TYPE PoolType);

VOID
NTAPI
ExpRemovePoolTracker(
    _In_ ULONG Key,
    _In_ SIZE_T NumberOfBytes,
    _In_ POOL_TYPE PoolType);

BOOLEAN
NTAPI
ExpAddTagForBigPages(
    _In_ PVOID Va,
    _In_ ULONG Key,
    _In_ ULONG NumberOfPages,
    _In_ POOL_TYPE PoolType,
    _In_opt_ PVOID QuotaObject);

ULONG
NTAPI
ExpFindAndRemoveTagBigPages(
    _In_ PVOID Va,
    _Out_ PULONG_PTR BigPages,
    _In_ POOL_TYPE PoolType,
    _Out_opt_ PVOID *QuotaObject);

PVOID
NTAPI
ExpGetBigPageQuotaObject(
    _In_ PVOID Va,
    _In_ BOOLEAN Remove);

#ifdef __cplusplus
} // extern "C"
#endif
