/*
 * PROJECT:     NocturnalOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory Manager interface for the rest of the executive
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include <internal/arch/mm.h>

#ifdef __cplusplus
extern "C" {
#endif

//
// Allocation granularity reported to user mode
//
#define MM_VIRTMEM_GRANULARITY              (64 * 1024)

//
// Special IRQL value used in assertions
//
#define MM_NOIRQL                           ((KIRQL)0xFF)

//
// Pool type masks (shared with Ps quota code)
//
#define BASE_POOL_TYPE_MASK                 1
#define PAGED_POOL_MASK                     1
#define MUST_SUCCEED_POOL_MASK              2
#define CACHE_ALIGNED_POOL_MASK             4
#define QUOTA_POOL_MASK                     8
#define SESSION_POOL_MASK                   32
#define VERIFIER_POOL_MASK                  64

//
// Pool quota tuning
//
#define MI_QUOTA_NON_PAGED_NEEDED_PAGES     64
#define MI_NON_PAGED_QUOTA_MIN_RESIDENT_PAGES 200
#define MI_CHARGE_PAGED_POOL_QUOTA          0x80000
#define MI_CHARGE_NON_PAGED_POOL_QUOTA      0x10000

//
// MmDbgCopyMemory flags
//
#define MMDBG_COPY_WRITE                    0x00000001
#define MMDBG_COPY_PHYSICAL                 0x00000002
#define MMDBG_COPY_UNSAFE                   0x00000004
#define MMDBG_COPY_CACHED                   0x00000008
#define MMDBG_COPY_UNCACHED                 0x00000010
#define MMDBG_COPY_WRITE_COMBINED           0x00000020
#define MMDBG_COPY_MAX_SIZE                 0x8

//
// MmLoadSystemImage flags
//
#define MM_LOAD_SYSTEM_IMAGE_SESSION        0x00000001
#define MM_LOAD_SYSTEM_IMAGE_NO_PAGING      0x00000002

//
// Import list sentinels shared with the I/O manager's boot driver loader
//
#define MM_SYSLDR_NO_IMPORTS                ((PVOID)(ULONG_PTR)-2)
#define MM_SYSLDR_BOOT_LOADED               ((PVOID)(ULONG_PTR)-1)
#define MM_SYSLDR_SINGLE_ENTRY              0x1

//
// Loader memory types that Mm (and the debugger) must never touch
//
FORCEINLINE
BOOLEAN
MiIsMemoryTypeInvisible(_In_ TYPE_OF_MEMORY MemoryType)
{
    return ((MemoryType == LoaderFirmwarePermanent) ||
            (MemoryType == LoaderSpecialMemory) ||
            (MemoryType == LoaderHALCachedMemory) ||
            (MemoryType == LoaderBBTMemory));
}

FORCEINLINE
BOOLEAN
MiIsMemoryTypeFree(_In_ TYPE_OF_MEMORY MemoryType)
{
    return ((MemoryType == LoaderFree) ||
            (MemoryType == LoaderLoadedProgram) ||
            (MemoryType == LoaderFirmwareTemporary) ||
            (MemoryType == LoaderOsloaderStack));
}

//
// Rounding helpers
//
#define PAGE_ROUND_UP_64(x)                 (((x) + PAGE_SIZE - 1) & ~((ULONGLONG)PAGE_SIZE - 1))
#define PAGE_ROUND_DOWN_64(x)               ((x) & ~((ULONGLONG)PAGE_SIZE - 1))
#define MM_ROUND_UP(x, s)                   ((PVOID)(((ULONG_PTR)(x) + (s) - 1) & ~((ULONG_PTR)(s) - 1)))
#define MM_ROUND_DOWN(x, s)                 ((PVOID)(((ULONG_PTR)(x)) & ~((ULONG_PTR)(s) - 1)))

//
// Page lists exposed to the debugger data block
//
typedef struct _MMPFNLIST
{
    PFN_NUMBER Total;
    MMLISTS ListName;
    PFN_NUMBER Flink;
    PFN_NUMBER Blink;
    ULONG_PTR Lock;
} MMPFNLIST, *PMMPFNLIST;

//
// Physical memory layout as seen by Mm after boot
//
typedef struct _PHYSICAL_MEMORY_RUN
{
    PFN_NUMBER BasePage;
    PFN_NUMBER PageCount;
} PHYSICAL_MEMORY_RUN, *PPHYSICAL_MEMORY_RUN;

typedef struct _PHYSICAL_MEMORY_DESCRIPTOR
{
    ULONG NumberOfRuns;
    PFN_NUMBER NumberOfPages;
    PHYSICAL_MEMORY_RUN Run[1];
} PHYSICAL_MEMORY_DESCRIPTOR, *PPHYSICAL_MEMORY_DESCRIPTOR;

//
// Paged pool bookkeeping exposed to the debugger data block
//
typedef struct _MM_PAGED_POOL_INFO
{
    PRTL_BITMAP PagedPoolAllocationMap;
    PRTL_BITMAP EndOfPagedPoolBitmap;
    PMMPTE FirstPteForPagedPool;
    PMMPTE LastPteForPagedPool;
    PMMPTE NextPdeForPagedPoolExpansion;
    ULONG PagedPoolHint;
    SIZE_T PagedPoolCommit;
    SIZE_T AllocatedPagedPool;
} MM_PAGED_POOL_INFO, *PMM_PAGED_POOL_INFO;

//
// System-wide physical memory and commit accounting
//
extern PFN_NUMBER MmNumberOfPhysicalPages;
extern PFN_NUMBER MmLowestPhysicalPage;
extern PFN_NUMBER MmHighestPhysicalPage;
extern PFN_NUMBER MmAvailablePages;
extern PFN_NUMBER MmResidentAvailablePages;
extern PPHYSICAL_MEMORY_DESCRIPTOR MmPhysicalMemoryBlock;
extern SIZE_T MmTotalCommitLimit;
extern SIZE_T MmTotalCommittedPages;
extern SIZE_T MmSharedCommit;
extern SIZE_T MmDriverCommit;
extern SIZE_T MmProcessCommit;
extern SIZE_T MmPagedPoolCommit;
extern SIZE_T MmPeakCommitment;
extern SIZE_T MmtotalCommitLimitMaximum;
extern ULONG MmThrottleTop;
extern ULONG MmThrottleBottom;
extern ULONG MmNumberOfPagingFiles;
extern PFN_NUMBER MmPagingFileUsedPages;
extern PFN_NUMBER MmPagingFileTotalPages;
extern PFN_NUMBER MmSystemCachePages;
extern PFN_NUMBER MmSystemCachePeakPages;
extern ULONG MmPageFaultCount;
extern ULONG MmTransitionFaultCount;
extern ULONG MmCopyOnWriteCount;
extern ULONG MmDemandZeroCount;
extern ULONG MmPageReadCount;
extern ULONG MmPageReadIoCount;
extern ULONG MmDirtyPagesWriteCount;
extern ULONG MmDirtyWriteIoCount;
extern ULONG MmMappedPagesWriteCount;
extern ULONG MmMappedWriteIoCount;
extern KEVENT MmWorkingSetManagerEvent;

//
// Page list heads
//
extern MMPFNLIST MmZeroedPageListHead;
extern MMPFNLIST MmFreePageListHead;
extern MMPFNLIST MmStandbyPageListHead;
extern MMPFNLIST MmModifiedPageListHead;
extern MMPFNLIST MmModifiedNoWritePageListHead;
extern MMPFNLIST MmBadPageListHead;

//
// Address space layout
//
extern PVOID MmHighestUserAddress;
extern PVOID MmSystemRangeStart;
extern ULONG_PTR MmUserProbeAddress;
extern PVOID MmPagedPoolStart;
extern PVOID MmPagedPoolEnd;
extern PVOID MmNonPagedPoolStart;
extern PVOID MmNonPagedPoolEnd;
extern PVOID MmNonPagedSystemStart;
extern PVOID MmSystemCacheStart;
extern PVOID MmSystemCacheEnd;
extern PMMPTE MmSystemPtesStart[2];
extern PMMPTE MmSystemPtesEnd[2];
extern PVOID MmSessionBase;
extern SIZE_T MmSessionSize;
extern PVOID MmPfnDatabase;
extern ULONG_PTR MmSubsectionBase;
extern MM_PAGED_POOL_INFO MmPagedPoolInfo;
extern MMSUPPORT MmSystemCacheWs;
extern SIZE_T MmSizeOfNonPagedPoolInBytes;
extern SIZE_T MmMaximumNonPagedPoolInBytes;
extern SIZE_T MmSizeOfPagedPoolInBytes;
extern SIZE_T MmAllocatedNonPagedPool;
extern ULONG MmNumberOfSystemPtes;
extern ULONG MmSecondaryColors;

//
// Tunables read from the registry (Session Manager\Memory Management)
//
extern ULONG MmLargeSystemCache;
extern ULONG MmLargeStackSize;
extern ULONG MmMoveImages;
extern SIZE_T MmMinimumStackCommitInBytes;
extern ULONG MmDisablePagingExecutive;
extern ULONG MmProtectFreedNonPagedPool;
extern ULONG MmTrackLockedPages;
extern ULONG MmTrackPtes;
extern ULONG MmEnforceWriteProtection;
extern ULONG MmZeroPageFile;
extern ULONG MmDynamicPfn;
extern ULONG MmMirroring;
extern ULONG MmMakeLowMemory;
extern ULONG MmAllocationFragment;
extern ULONG MmConsumedPoolPercentage;
extern ULONG MmCritsectTimeoutSeconds;
extern SIZE_T MmLowMemoryThreshold;
extern SIZE_T MmHighMemoryThreshold;
extern ULONG MmVerifyDriverBufferType;
extern ULONG MmVerifyDriverBufferLength;
extern WCHAR MmVerifyDriverBuffer[512];
extern ULONG MmVerifyDriverLevel;
extern ULONG MmProductType;
extern ULONG MmReadClusterSize;
extern SIZE_T MmHeapSegmentReserve;
extern SIZE_T MmHeapSegmentCommit;
extern SIZE_T MmHeapDeCommitTotalFreeThreshold;
extern SIZE_T MmHeapDeCommitFreeBlockThreshold;

//
// Loaded modules, unloaded driver tracking and verifier state
//
extern LIST_ENTRY MmLoadedUserImageList;
extern KMUTANT MmSystemLoadLock;
extern PVOID MmUnloadedDrivers;
extern PVOID MmLastUnloadedDrivers;
extern PVOID MmTriageActionTaken;
extern PVOID KernelVerifier;
extern ULONG MmSpecialPoolTag;
extern MM_DRIVER_VERIFIER_DATA MmVerifierData;
extern LIST_ENTRY PsLoadedModuleList;
extern ERESOURCE PsLoadedModuleResource;
extern KSPIN_LOCK PsLoadedModuleSpinLock;
extern ULONG_PTR PsNtosImageBase;

//
// Executive pool. The block allocator lives in Mm because it is tightly
// coupled with the pool page allocator; the layouts match NT x64 so that
// debugger extensions can walk them.
//
#define POOL_BLOCK_SHIFT                    4
#define POOL_BLOCK_SIZE                     (1 << POOL_BLOCK_SHIFT)
#define POOL_LISTS_PER_PAGE                 (PAGE_SIZE / POOL_BLOCK_SIZE)
#define POOL_SMALL_LISTS                    32
#define POOL_MAXIMUM_PAGED_POOLS            16

typedef struct _POOL_HEADER
{
    union
    {
        struct
        {
            USHORT PreviousSize:8;
            USHORT PoolIndex:8;
            USHORT BlockSize:8;
            USHORT PoolType:8;
        };
        ULONG Ulong1;
    };
    ULONG PoolTag;
    union
    {
        PEPROCESS ProcessBilled;
        struct
        {
            USHORT AllocatorBackTraceIndex;
            USHORT PoolTagHash;
        };
    };
} POOL_HEADER, *PPOOL_HEADER;

C_ASSERT(sizeof(POOL_HEADER) == POOL_BLOCK_SIZE);

#define POOL_MAX_ALLOC                      (PAGE_SIZE - (sizeof(POOL_HEADER) + POOL_BLOCK_SIZE))

typedef struct _POOL_DESCRIPTOR
{
    POOL_TYPE PoolType;
    ULONG PoolIndex;
    LONG RunningAllocs;
    LONG RunningDeAllocs;
    LONG TotalPages;
    LONG TotalBigPages;
    ULONG Threshold;
    PVOID LockAddress;
    PVOID PendingFrees;
    LONG PendingFreeDepth;
    SIZE_T TotalBytes;
    SIZE_T Spare0;
    LIST_ENTRY ListHeads[POOL_LISTS_PER_PAGE];
} POOL_DESCRIPTOR, *PPOOL_DESCRIPTOR;

typedef struct _POOL_TRACKER_TABLE
{
    ULONG Key;
    LONG NonPagedAllocs;
    LONG NonPagedFrees;
    SIZE_T NonPagedBytes;
    LONG PagedAllocs;
    LONG PagedFrees;
    SIZE_T PagedBytes;
} POOL_TRACKER_TABLE, *PPOOL_TRACKER_TABLE;

typedef struct _POOL_TRACKER_BIG_PAGES
{
    PVOID Va;
    ULONG Key;
    ULONG NumberOfPages;
    PVOID QuotaObject;
} POOL_TRACKER_BIG_PAGES, *PPOOL_TRACKER_BIG_PAGES;

#define POOL_BIG_TABLE_ENTRY_FREE           0x1

//
// BAD_POOL_HEADER / BAD_POOL_CALLER subcodes
//
#define POOL_CORRUPTED_LIST                 3
#define POOL_SIZE_OR_INDEX_MISMATCH         5
#define POOL_ENTRIES_NOT_ALIGNED_PREVIOUS   6
#define POOL_HEADER_NOT_ALIGNED             7
#define POOL_HEADER_IS_ZERO                 8
#define POOL_ENTRIES_NOT_ALIGNED_NEXT       9
#define POOL_ENTRY_NOT_FOUND                10
#define POOL_ENTRY_CORRUPTED                1
#define POOL_ENTRY_ALREADY_FREE             6
#define POOL_ENTRY_NOT_ALLOCATED            7
#define POOL_ALLOC_IRQL_INVALID             8
#define POOL_FREE_IRQL_INVALID              9
#define POOL_BILLED_PROCESS_INVALID         13
#define POOL_HEADER_SIZE_INVALID            32

extern PPOOL_TRACKER_TABLE PoolTrackTable;
extern SIZE_T PoolTrackTableSize;
extern PPOOL_TRACKER_BIG_PAGES PoolBigPageTable;
extern SIZE_T PoolBigPageTableSize;
extern POOL_DESCRIPTOR NonPagedPoolDescriptor;
extern PPOOL_DESCRIPTOR ExpPagedPoolDescriptor[POOL_MAXIMUM_PAGED_POOLS + 1];
extern ULONG ExpNumberOfPagedPools;
extern ULONG ExpPoolFlags;
extern ULONG PoolHitTag;

//
// Section object type
//
extern POBJECT_TYPE MmSectionObjectType;

/* mminit.c ******************************************************************/

CODE_SEG("INIT")
BOOLEAN
NTAPI
MmInitSystem(
    _In_ ULONG Phase,
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

VOID
NTAPI
MmFreeLoaderBlock(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

/* zeropage.c ****************************************************************/

DECLSPEC_NORETURN
VOID
NTAPI
MmZeroPageThread(VOID);

/* mmfault.c *****************************************************************/

NTSTATUS
NTAPI
MmAccessFault(
    _In_ ULONG FaultCode,
    _In_ PVOID Address,
    _In_ KPROCESSOR_MODE Mode,
    _In_ PVOID TrapInformation);

/* wsmanage.c ****************************************************************/

VOID
NTAPI
MmWorkingSetManager(VOID);

NTSTATUS
NTAPI
MmAdjustWorkingSetSize(
    _In_ SIZE_T WorkingSetMinimumInBytes,
    _In_ SIZE_T WorkingSetMaximumInBytes,
    _In_ ULONG SystemCache,
    _In_ BOOLEAN IncreaseOkay);

/* procsup.c *****************************************************************/

BOOLEAN
NTAPI
MmCreateProcessAddressSpace(
    _In_ ULONG MinimumWorkingSetSize,
    _In_ PEPROCESS Process,
    _Out_ PULONG_PTR DirectoryTableBase);

NTSTATUS
NTAPI
MmInitializeProcessAddressSpace(
    _In_ PEPROCESS Process,
    _In_opt_ PEPROCESS ProcessClone,
    _In_opt_ PVOID Section,
    _Inout_ PULONG Flags,
    _In_opt_ POBJECT_NAME_INFORMATION *AuditName);

CODE_SEG("INIT")
NTSTATUS
NTAPI
MmInitializeHandBuiltProcess(
    _In_ PEPROCESS Process,
    _Out_ PULONG_PTR DirectoryTableBase);

CODE_SEG("INIT")
NTSTATUS
NTAPI
MmInitializeHandBuiltProcess2(
    _In_ PEPROCESS Process);

VOID
NTAPI
MmCleanProcessAddressSpace(
    _In_ PEPROCESS Process);

VOID
NTAPI
MmDeleteProcessAddressSpace(
    _In_ PEPROCESS Process);

NTSTATUS
NTAPI
MmCreatePeb(
    _In_ PEPROCESS Process,
    _In_ PINITIAL_PEB InitialPeb,
    _Out_ PPEB *BasePeb);

NTSTATUS
NTAPI
MmCreateTeb(
    _In_ PEPROCESS Process,
    _In_ PCLIENT_ID ClientId,
    _In_ PINITIAL_TEB InitialTeb,
    _Out_ PTEB *BaseTeb);

VOID
NTAPI
MmDeleteTeb(
    _In_ PEPROCESS Process,
    _In_ PTEB Teb);

PVOID
NTAPI
MmCreateKernelStack(
    _In_ BOOLEAN LargeStack,
    _In_ UCHAR Node);

VOID
NTAPI
MmDeleteKernelStack(
    _In_ PVOID StackBase,
    _In_ BOOLEAN LargeStack);

NTSTATUS
NTAPI
MmGrowKernelStack(
    _In_ PVOID CurrentStack);

NTSTATUS
NTAPI
MmGrowKernelStackEx(
    _In_ PVOID CurrentStack,
    _In_ ULONG GrowSize);

NTSTATUS
NTAPI
MmSetMemoryPriorityProcess(
    _In_ PEPROCESS Process,
    _In_ UCHAR MemoryPriority);

NTSTATUS
NTAPI
MmSetExecuteOptions(
    _In_ ULONG ExecuteOptions);

NTSTATUS
NTAPI
MmGetExecuteOptions(
    _Out_ PULONG ExecuteOptions);

/* session.c *****************************************************************/

ULONG
NTAPI
MmGetSessionId(
    _In_ PEPROCESS Process);

ULONG
NTAPI
MmGetSessionIdEx(
    _In_ PEPROCESS Process);

BOOLEAN
NTAPI
MmIsSessionAddress(
    _In_ PVOID Address);

ULONG
NTAPI
MmGetSessionLocaleId(VOID);

_IRQL_requires_max_(APC_LEVEL)
VOID
NTAPI
MmSetSessionLocaleId(
    _In_ LCID LocaleId);

NTSTATUS
NTAPI
MmSessionCreate(
    _Out_ PULONG SessionId);

NTSTATUS
NTAPI
MmSessionDelete(
    _In_ ULONG SessionId);

_IRQL_requires_max_(APC_LEVEL)
NTSTATUS
NTAPI
MmAttachSession(
    _Inout_ PVOID SessionEntry,
    _Out_ PKAPC_STATE ApcState);

_IRQL_requires_max_(APC_LEVEL)
VOID
NTAPI
MmDetachSession(
    _Inout_ PVOID SessionEntry,
    _Out_ PKAPC_STATE ApcState);

VOID
NTAPI
MmQuitNextSession(
    _Inout_ PVOID SessionEntry);

PVOID
NTAPI
MmGetSessionById(
    _In_ ULONG SessionId);

/* readwrt.c *****************************************************************/

NTSTATUS
NTAPI
MmCopyVirtualMemory(
    _In_ PEPROCESS SourceProcess,
    _In_ PVOID SourceAddress,
    _In_ PEPROCESS TargetProcess,
    _Out_ PVOID TargetAddress,
    _In_ SIZE_T BufferSize,
    _In_ KPROCESSOR_MODE PreviousMode,
    _Out_ PSIZE_T ReturnSize);

/* creasect.c / sectsup.c ****************************************************/

CODE_SEG("INIT")
BOOLEAN
NTAPI
MmInitSectionImplementation(VOID);

VOID
NTAPI
MmGetImageInformation(
    _Out_ PSECTION_IMAGE_INFORMATION ImageInformation);

PFILE_OBJECT
NTAPI
MmGetFileObjectForSection(
    _In_ PVOID Section);

NTSTATUS
NTAPI
MmGetFileNameForAddress(
    _In_ PVOID Address,
    _Out_ PUNICODE_STRING ModuleName);

NTSTATUS
NTAPI
MmGetFileNameForSection(
    _In_ PVOID Section,
    _Out_ POBJECT_NAME_INFORMATION *ModuleName);

NTSTATUS
NTAPI
MmExtendSection(
    _In_ PVOID Section,
    _Inout_ PLARGE_INTEGER NewSize);

/* mapcache.c: cache manager support *****************************************/

NTSTATUS
NTAPI
MmMapViewInSystemSpaceEx(
    _In_ PVOID Section,
    _Outptr_result_bytebuffer_(*ViewSize) PVOID *MappedBase,
    _Inout_ PSIZE_T ViewSize,
    _Inout_ PLARGE_INTEGER SectionOffset,
    _In_ ULONG_PTR Flags);

BOOLEAN
NTAPI
MmIsDataSectionResident(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length);

NTSTATUS
NTAPI
MmMakeDataSectionResident(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length,
    _In_ PLARGE_INTEGER ValidDataLength);

NTSTATUS
NTAPI
MmMakeSegmentDirty(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length);

NTSTATUS
NTAPI
MmFlushSegment(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ ULONG Length,
    _Out_opt_ PIO_STATUS_BLOCK Iosb);

BOOLEAN
NTAPI
MmPurgeSegment(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ ULONG Length);

PFN_NUMBER
NTAPI
MmGetZeroPage(VOID);

/* pagefile.c ****************************************************************/

BOOLEAN
NTAPI
MmIsFileObjectAPagingFile(
    _In_ PFILE_OBJECT FileObject);

VOID
NTAPI
MmQueryPagingFileUsage(
    _Out_ PFN_NUMBER *TotalPages,
    _Out_ PFN_NUMBER *UsedPages,
    _Out_ PFN_NUMBER *PeakPages);

/* expool.c ******************************************************************/

VOID
NTAPI
ExReturnPoolQuota(
    _In_ PVOID P);

BOOLEAN
NTAPI
MmRaisePoolQuota(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T CurrentMaxQuota,
    _Out_ PSIZE_T NewMaxQuota);

VOID
NTAPI
MmReturnPoolQuota(
    _In_ POOL_TYPE PoolType,
    _In_ SIZE_T QuotaToReturn);

/* specpool.c ****************************************************************/

BOOLEAN
NTAPI
MmIsSpecialPoolAddress(
    _In_ PVOID P);

BOOLEAN
NTAPI
MmIsSpecialPoolAddressFree(
    _In_ PVOID P);

/* sysload.c *****************************************************************/

NTSTATUS
NTAPI
MmLoadSystemImage(
    _In_ PUNICODE_STRING FileName,
    _In_opt_ PUNICODE_STRING NamePrefix,
    _In_opt_ PUNICODE_STRING LoadedName,
    _In_ ULONG Flags,
    _Out_ PVOID *ModuleObject,
    _Out_ PVOID *ImageBaseAddress);

NTSTATUS
NTAPI
MmUnloadSystemImage(
    _In_ PVOID ImageHandle);

NTSTATUS
NTAPI
MmCheckSystemImage(
    _In_ HANDLE ImageHandle);

NTSTATUS
NTAPI
MmCallDllInitialize(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry,
    _In_ PLIST_ENTRY ModuleListHead);

VOID
NTAPI
MmFreeDriverInitialization(
    _In_ PLDR_DATA_TABLE_ENTRY LdrEntry);

NTSTATUS
NTAPI
MiResolveImageReferences(
    _In_ PVOID ImageBase,
    _In_ PUNICODE_STRING ImageFileDirectory,
    _In_opt_ PUNICODE_STRING NamePrefix,
    _Out_opt_ PCHAR *MissingApi,
    _Out_opt_ PWCHAR *MissingDriver,
    _Out_ PLOAD_IMPORTS *LoadImports);

BOOLEAN
NTAPI
MmVerifyImageIsOkForMpUse(
    _In_ PVOID BaseAddress);

VOID
NTAPI
MmMakeKernelResourceSectionWritable(VOID);

NTSTATUS
NTAPI
RtlpFindExportedRoutineByName(
    _In_ PVOID ImageBase,
    _In_ PCSTR ExportName,
    _Out_ PVOID *Function,
    _Out_opt_ PBOOLEAN IsForwarder,
    _In_ NTSTATUS NotFoundStatus);

PVOID
NTAPI
RtlFindExportedRoutineByName(
    _In_ PVOID ImageBase,
    _In_ PCSTR ExportName);

/* debugsup.c ****************************************************************/

NTSTATUS
NTAPI
MmDbgCopyMemory(
    _In_ ULONG64 Address,
    _In_ PVOID Buffer,
    _In_ ULONG Size,
    _In_ ULONG Flags);

VOID
NTAPI
MmDumpPfnDatabase(
    _In_ BOOLEAN StatusOnly);

/* shutdown.c ****************************************************************/

VOID
NTAPI
MmShutdownSystem(
    _In_ ULONG Phase);

#ifdef __cplusplus
} // extern "C"
#endif
