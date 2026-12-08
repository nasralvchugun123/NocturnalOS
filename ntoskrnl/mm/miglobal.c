/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory Manager global data
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* PHYSICAL MEMORY ***********************************************************/

PFN_NUMBER MmNumberOfPhysicalPages;
PFN_NUMBER MmLowestPhysicalPage = (PFN_NUMBER)-1;
PFN_NUMBER MmHighestPhysicalPage;
PFN_NUMBER MmAvailablePages;
PFN_NUMBER MmResidentAvailablePages;
PPHYSICAL_MEMORY_DESCRIPTOR MmPhysicalMemoryBlock;
PFN_NUMBER MiLowestPageForContiguous;

/* PFN DATABASE **************************************************************/

PVOID MmPfnDatabase;
PMMPFN MiPfnDatabase;
RTL_BITMAP MiPfnBitMap;
PMMCOLOR_TABLES MmFreePagesByColor[FreePageList + 1];
ULONG MmSecondaryColors;
ULONG MmSecondaryColorMask;
ULONG MiSystemPageColor;
ULONG MiSecondaryColorSeed;

MMPFNLIST MmZeroedPageListHead = {0, ZeroedPageList, MM_EMPTY_LIST, MM_EMPTY_LIST, 0};
MMPFNLIST MmFreePageListHead = {0, FreePageList, MM_EMPTY_LIST, MM_EMPTY_LIST, 0};
MMPFNLIST MmStandbyPageListHead = {0, StandbyPageList, MM_EMPTY_LIST, MM_EMPTY_LIST, 0};
MMPFNLIST MmModifiedPageListHead = {0, ModifiedPageList, MM_EMPTY_LIST, MM_EMPTY_LIST, 0};
MMPFNLIST MmModifiedNoWritePageListHead = {0, ModifiedNoWritePageList, MM_EMPTY_LIST, MM_EMPTY_LIST, 0};
MMPFNLIST MmBadPageListHead = {0, BadPageList, MM_EMPTY_LIST, MM_EMPTY_LIST, 0};
MMPFNLIST MmStandbyPageListByPriority[MI_STANDBY_PRIORITIES];

PMMPFNLIST MmPageLocationList[] =
{
    &MmZeroedPageListHead,
    &MmFreePageListHead,
    &MmStandbyPageListHead,
    &MmModifiedPageListHead,
    &MmModifiedNoWritePageListHead,
    &MmBadPageListHead,
    NULL,
    NULL
};

/* AVAILABLE PAGE THRESHOLDS AND EVENTS **************************************/

PFN_NUMBER MmMinimumFreePages = 26;
PFN_NUMBER MmPlentyFreePages = 400;
PFN_NUMBER MmLowMemoryThresholdPages;
PFN_NUMBER MmHighMemoryThresholdPages;
PFN_NUMBER MmModifiedPageMaximum;
PFN_NUMBER MmModifiedPageMinimum;
PFN_NUMBER MmMinimumFreePagesToZero = MI_FREE_PAGES_FOR_ZEROING;
PFN_NUMBER MiZeroedPagesTarget;
PFN_NUMBER MiNonPagedPoolPagesReserve;

PKEVENT MiLowMemoryEvent;
PKEVENT MiHighMemoryEvent;
KEVENT MmAvailablePagesEvent;
KEVENT MmZeroingPageEvent;
BOOLEAN MmZeroingPageThreadActive;
KEVENT MmModifiedPageWriterEvent;
KEVENT MmWorkingSetManagerEvent;
KEVENT MiMappedPageWriterEvent;

/* COMMIT ACCOUNTING *********************************************************/

SIZE_T MmTotalCommitLimit;
SIZE_T MmtotalCommitLimitMaximum;
SIZE_T MmTotalCommittedPages;
SIZE_T MmSharedCommit;
SIZE_T MmDriverCommit;
SIZE_T MmProcessCommit;
SIZE_T MmPagedPoolCommit;
SIZE_T MmPeakCommitment;
SIZE_T MmSystemCommitReserve = 500;
SIZE_T MmCommitChargeByType[MmCommitMaximum];
BOOLEAN MiPagingFilesExtensible;

/* STATISTICS ****************************************************************/

ULONG MmThrottleTop;
ULONG MmThrottleBottom;
ULONG MmPageFaultCount;
ULONG MmTransitionFaultCount;
ULONG MmCopyOnWriteCount;
ULONG MmDemandZeroCount;
ULONG MmPageReadCount;
ULONG MmPageReadIoCount;
ULONG MmDirtyPagesWriteCount;
ULONG MmDirtyWriteIoCount;
ULONG MmMappedPagesWriteCount;
ULONG MmMappedWriteIoCount;
ULONG MmSystemPageDirtyCount;
PFN_NUMBER MmSystemCachePages;
PFN_NUMBER MmSystemCachePeakPages;

/* ADDRESS SPACE LAYOUT ******************************************************/

PVOID MmHighestUserAddress = MI_HIGHEST_VAD_ADDRESS;
PVOID MmSystemRangeStart = MI_DEFAULT_SYSTEM_RANGE_START;
ULONG_PTR MmUserProbeAddress = (ULONG_PTR)MI_USER_PROBE_ADDRESS;
PVOID MmHyperSpaceEnd = (PVOID)MI_HYPER_SPACE_END;

PVOID MmPagedPoolStart = (PVOID)MI_PAGED_POOL_START;
PVOID MmPagedPoolEnd;
PVOID MmNonPagedPoolStart;
PVOID MmNonPagedPoolEnd;
PVOID MmNonPagedPoolExpansionStart;
PVOID MmNonPagedSystemStart = (PVOID)MI_SYSTEM_PTE_START;
PVOID MmSystemCacheStart;
PVOID MmSystemCacheEnd;
PVOID MiSystemViewStart;
SIZE_T MmSystemViewSize;
PVOID MiDynamicVaStart = (PVOID)MI_DYNAMIC_VA_START;
PVOID MiDynamicVaEnd = (PVOID)MI_DYNAMIC_VA_END;
PVOID MiSpecialPoolStart;
PVOID MiSpecialPoolEnd;

PMMPTE MmSystemPtesStart[MaximumPtePoolTypes];
PMMPTE MmSystemPtesEnd[MaximumPtePoolTypes];
PMMPTE MiSystemPteBase;
ULONG MiSystemPteInUse[MaximumPtePoolTypes];
ULONG MmNumberOfSystemPtes;

ULONG_PTR MmSubsectionBase;

/* POOL **********************************************************************/

SIZE_T MmSizeOfNonPagedPoolInBytes;
SIZE_T MmMaximumNonPagedPoolInBytes;
PFN_NUMBER MmMaximumNonPagedPoolInPages;
SIZE_T MmSizeOfPagedPoolInBytes;
SIZE_T MmAllocatedNonPagedPool;
PFN_NUMBER MmAllocatedPagedPoolPages;
PFN_NUMBER MmAllocatedNonPagedPoolPages;
PFN_NUMBER MmPagedPoolMaximumDesired;
MM_PAGED_POOL_INFO MmPagedPoolInfo;
KGUARDED_MUTEX MmPagedPoolMutex;
LIST_ENTRY MmNonPagedPoolFreeListHead[MI_MAX_FREE_LIST_HEADS];

SIZE_T MmMinimumNonPagedPoolSize = 256 * _1KB;
ULONG MmMinAdditionNonPagedPoolPerMb = 32 * _1KB;
SIZE_T MmDefaultMaximumNonPagedPool = 1 * _1MB;
ULONG MmMaxAdditionNonPagedPoolPerMb = 400 * _1KB;
ULONG MmMaximumNonPagedPoolPercent;

/* WORKING SETS **************************************************************/

MMSUPPORT MmSystemCacheWs;
PMMWSL MmWorkingSetList = (PMMWSL)MI_WORKING_SET_LIST;
PMMWSLE MmWsle;
PMMWSL MmSystemCacheWorkingSetList;
PMMWSLE MmSystemCacheWsle;
LIST_ENTRY MmWorkingSetExpansionHead;
KSPIN_LOCK MmExpansionLock;
ULONG MmWorkingSetReductionMin = 2;
ULONG MmWorkingSetReductionMax = 60;
ULONG MiWorkingSetTrimAge = MI_WSLE_MAXIMUM_AGE;

/* PAGING FILES AND WRITERS **************************************************/

PMMPAGING_FILE MmPagingFile[MI_MAXIMUM_PAGING_FILES];
ULONG MmNumberOfPagingFiles;
PFN_NUMBER MmPagingFileUsedPages;
PFN_NUMBER MmPagingFileTotalPages;
KSPIN_LOCK MiPageFileLock;
KGUARDED_MUTEX MmPageFileCreationLock;
BOOLEAN MiModifiedWriterActive;

/* SYSTEM VIEWS **************************************************************/

MMSESSION MmSession;

/* SESSIONS ******************************************************************/

PMM_SESSION_SPACE MmSessionSpace;
PVOID MmSessionBase;
SIZE_T MmSessionSize;
PVOID MiSessionSpaceEnd;
PVOID MiSessionImageStart;
PVOID MiSessionImageEnd;
PVOID MiSessionViewStart;
PVOID MiSessionPoolStart;
PVOID MiSessionPoolEnd;
PVOID MiSessionSpaceWs;
SIZE_T MmSessionViewSize;
SIZE_T MmSessionPoolSize;
SIZE_T MmSessionImageSize;
PMMPTE MiSessionBasePte;
PMMPTE MiSessionLastPte;
PMMPTE MiSessionImagePteStart;
PMMPTE MiSessionImagePteEnd;
LIST_ENTRY MiSessionWsList;
LIST_ENTRY MmSessionGlobalList;
KGUARDED_MUTEX MiSessionIdMutex;

/* SECTIONS ******************************************************************/

KGUARDED_MUTEX MmSectionCommitMutex;
KGUARDED_MUTEX MmSectionBasedMutex;
LIST_ENTRY MmUnusedSegmentList;
ULONG MmUnusedSegmentCount;
ULONG MmUnusedSegmentTrimLevel = 1000;
KEVENT MmUnusedSegmentCleanup;
LIST_ENTRY MmDereferenceSegmentHeader;
KSEMAPHORE MmDereferenceSegmentSemaphore;
PCONTROL_AREA MiPhysicalMemoryControlArea;
PSECTION MiPhysicalMemorySection;
ERESOURCE MmSectionExtendResource;
ERESOURCE MmSectionExtendSetResource;

/* LOADED IMAGES *************************************************************/

LIST_ENTRY MmLoadedUserImageList;
KMUTANT MmSystemLoadLock;
KSPIN_LOCK MiLoadedModuleListLock;
PLDR_DATA_TABLE_ENTRY MiKernelLdrEntry;
PLDR_DATA_TABLE_ENTRY MiHalLdrEntry;
BOOLEAN MiBootDriversRelocated;
PVOID MmUnloadedDrivers;
PVOID MmLastUnloadedDrivers;
PVOID MmTriageActionTaken;
PVOID KernelVerifier;
ULONG MmSpecialPoolTag;
MM_DRIVER_VERIFIER_DATA MmVerifierData;

/* KERNEL STACKS *************************************************************/

PFN_NUMBER MiKernelStackPages;
ULONG MmMaximumDeadKernelStacks = 5;
SLIST_HEADER MmDeadStackSListHead;

/* PTE TEMPLATES *************************************************************/

MMPTE ValidKernelPde;
MMPTE ValidKernelPte;
MMPTE DemandZeroPde = {{MM_READWRITE << MM_PTE_PROTECTION_SHIFT}};
MMPTE DemandZeroPte = {{MM_READWRITE << MM_PTE_PROTECTION_SHIFT}};
MMPTE MmDecommittedPte = {{MM_DECOMMIT << MM_PTE_PROTECTION_SHIFT}};
MMPTE MiNoAccessPte = {{MM_NOACCESS << MM_PTE_PROTECTION_SHIFT}};

/* MISCELLANEOUS *************************************************************/

PLOADER_PARAMETER_BLOCK MiLoaderBlock;
PMMPTE MiDebugPte;
PVOID MiDebugMapping;
PFN_NUMBER MiZeroPageFrame;
PFN_NUMBER MmSystemProcessPageDirectory;
BOOLEAN MmLargePagesSupported;
BOOLEAN MiNoExecuteSupported;
ULONG MmLargePageMinimum;
ULONG MmSystemSize;
BOOLEAN MiInitializationComplete;
ULONG MiPhase;

/* REGISTRY TUNABLES *********************************************************/

ULONG MmLargeSystemCache;
ULONG MmLargeStackSize;
SIZE_T MmMinimumStackCommitInBytes;
ULONG MmDisablePagingExecutive = 1;
ULONG MmProtectFreedNonPagedPool;
ULONG MmTrackLockedPages;
ULONG MmTrackPtes;
ULONG MmEnforceWriteProtection = TRUE;
ULONG MmZeroPageFile;
ULONG MmDynamicPfn;
ULONG MmMirroring;
ULONG MmMakeLowMemory;
ULONG MmAllocationFragment;
ULONG MmConsumedPoolPercentage;
ULONG MmCritsectTimeoutSeconds = 150;
SIZE_T MmLowMemoryThreshold;
SIZE_T MmHighMemoryThreshold;
WCHAR MmVerifyDriverBuffer[512];
ULONG MmVerifyDriverBufferType;
ULONG MmVerifyDriverBufferLength = sizeof(MmVerifyDriverBuffer);
ULONG MmVerifyDriverLevel = (ULONG)-1;
ULONG MmProductType;
ULONG MmReadClusterSize = 7;
SIZE_T MmHeapSegmentReserve = 1 * _1MB;
SIZE_T MmHeapSegmentCommit = 2 * PAGE_SIZE;
SIZE_T MmHeapDeCommitTotalFreeThreshold = 64 * _1KB;
SIZE_T MmHeapDeCommitFreeBlockThreshold = PAGE_SIZE;

/* EOF */
