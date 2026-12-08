/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory Manager initialization
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/* GLOBALS *******************************************************************/

//
// Pages of free memory reported by the loader, before Mm used any of it
//
static PFN_NUMBER MiNumberOfFreeLoaderPages;
static BOOLEAN MiReclaimLoaderMemory = FALSE;

//
// "WinNt" as read into a ULONG by the configuration manager
//
#define MI_PRODUCT_TYPE_WINNT               0x00690057

/* MEMORY DESCRIPTORS ********************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiScanMemoryDescriptors(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PLIST_ENTRY NextEntry;
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    PFN_NUMBER LargestFree = 0;

    MmNumberOfPhysicalPages = 0;
    MmLowestPhysicalPage = (PFN_NUMBER)-1;
    MmHighestPhysicalPage = 0;
    MiNumberOfFreeLoaderPages = 0;
    MxFreeDescriptor = NULL;

    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);

        DPRINT("Descriptor %3u: %010I64x - %010I64x\n",
               Descriptor->MemoryType,
               (ULONG64)Descriptor->BasePage,
               (ULONG64)(Descriptor->BasePage + Descriptor->PageCount));

        if (MiIsMemoryTypeInvisible(Descriptor->MemoryType)) continue;
        if (Descriptor->PageCount == 0) continue;

        //
        // Bad pages are RAM too: they get a PFN entry so they can be kept
        // off the free lists
        //
        if (Descriptor->MemoryType != LoaderBad)
        {
            MmNumberOfPhysicalPages += Descriptor->PageCount;
        }

        if (Descriptor->BasePage < MmLowestPhysicalPage)
        {
            MmLowestPhysicalPage = Descriptor->BasePage;
        }

        if ((Descriptor->BasePage + Descriptor->PageCount - 1) > MmHighestPhysicalPage)
        {
            MmHighestPhysicalPage = Descriptor->BasePage + Descriptor->PageCount - 1;
        }

        if (MiIsMemoryTypeFree(Descriptor->MemoryType))
        {
            MiNumberOfFreeLoaderPages += Descriptor->PageCount;

            //
            // The early allocator takes from the largest free run. Loaded
            // program and firmware temporary memory still holds data the
            // kernel may look at during phase 0, only true free runs qualify.
            //
            if ((Descriptor->MemoryType == LoaderFree) &&
                (Descriptor->PageCount > LargestFree))
            {
                LargestFree = Descriptor->PageCount;
                MxFreeDescriptor = Descriptor;
            }
        }
    }

    if (!MxFreeDescriptor)
    {
        KeBugCheckEx(INSTALL_MORE_MEMORY,
                     MmNumberOfPhysicalPages,
                     MmLowestPhysicalPage,
                     MmHighestPhysicalPage,
                     0);
    }

    DPRINT1("Mm: %Iu MB RAM, PFN %Ix - %Ix, largest free run %Iu pages\n",
            (MmNumberOfPhysicalPages << PAGE_SHIFT) / _1MB,
            MmLowestPhysicalPage,
            MmHighestPhysicalPage,
            LargestFree);
}

/* PAGE COLORS ***************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiComputeColorInformation(VOID)
{
    PKIPCR Pcr = (PKIPCR)KeGetPcr();
    ULONG CacheSize, Associativity, Colors;

    //
    // The registry value is the L2 size in KB; without it use what the CPU
    // reported
    //
    if (MmSecondaryColors)
    {
        CacheSize = MmSecondaryColors * (ULONG)_1KB;
    }
    else
    {
        CacheSize = Pcr->SecondLevelCacheSize;
    }

    Associativity = Pcr->SecondLevelCacheAssociativity;
    if ((Associativity == 0) || (Associativity == 0xFF)) Associativity = 1;

    if (CacheSize)
    {
        Colors = CacheSize / (Associativity * PAGE_SIZE);
    }
    else
    {
        Colors = MI_SECONDARY_COLORS_DEFAULT;
    }

    //
    // Power of two within the supported range
    //
    if (Colors < MI_SECONDARY_COLORS_MIN) Colors = MI_SECONDARY_COLORS_MIN;
    if (Colors > MI_SECONDARY_COLORS_MAX) Colors = MI_SECONDARY_COLORS_MAX;
    while (Colors & (Colors - 1)) Colors &= Colors - 1;

    MmSecondaryColors = Colors;
    MmSecondaryColorMask = Colors - 1;
    MiSecondaryColorSeed = (ULONG)__rdtsc();
    MiSystemPageColor = 0;

    DPRINT("Mm: %lu page colors (L2 %lu bytes, %lu-way)\n", Colors, CacheSize, Associativity);
}

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeColorTables(VOID)
{
    ULONG i;
    PMMCOLOR_TABLES ColorTable;

    for (i = 0; i < MmSecondaryColors; i++)
    {
        ColorTable = &MmFreePagesByColor[ZeroedPageList][i];
        ColorTable->Flink = MM_EMPTY_LIST;
        ColorTable->Blink = MM_EMPTY_LIST;
        ColorTable->Count = 0;

        ColorTable = &MmFreePagesByColor[FreePageList][i];
        ColorTable->Flink = MM_EMPTY_LIST;
        ColorTable->Blink = MM_EMPTY_LIST;
        ColorTable->Count = 0;
    }

    for (i = 0; i < MI_STANDBY_PRIORITIES; i++)
    {
        MmStandbyPageListByPriority[i].Total = 0;
        MmStandbyPageListByPriority[i].ListName = StandbyPageList;
        MmStandbyPageListByPriority[i].Flink = MM_EMPTY_LIST;
        MmStandbyPageListByPriority[i].Blink = MM_EMPTY_LIST;
        MmStandbyPageListByPriority[i].Lock = 0;
    }
}

/* THRESHOLDS ****************************************************************/

CODE_SEG("INIT")
static
VOID
MiComputeSystemSize(VOID)
{
    PFN_NUMBER Pages = MmNumberOfPhysicalPages;

    if (Pages < ((256 * _1MB) >> PAGE_SHIFT))
    {
        MmSystemSize = MmSmallSystem;
    }
    else if (Pages < ((1 * _1GB) >> PAGE_SHIFT))
    {
        MmSystemSize = MmMediumSystem;
    }
    else
    {
        MmSystemSize = MmLargeSystem;
    }
}

CODE_SEG("INIT")
VOID
NTAPI
MiComputeMemoryThresholds(VOID)
{
    PFN_NUMBER Pages = MmNumberOfPhysicalPages;
    PFN_NUMBER LowPages, HighPages;

    //
    // Free page reserve: what the system keeps back for itself so that the
    // writers and the fault path can always make progress
    //
    MmMinimumFreePages = min(32 + Pages / 4096, 256);
    MmPlentyFreePages = min(max(400, Pages / 64), 16384);

    //
    // Modified list: write behind once it reaches the maximum, write down to
    // the minimum
    //
    MmModifiedPageMaximum = max(Pages / 16, 800);
    MmModifiedPageMaximum = min(MmModifiedPageMaximum, (512 * _1MB) >> PAGE_SHIFT);
    MmModifiedPageMinimum = MmModifiedPageMaximum / 4;

    //
    // Cache manager throttling
    //
    if (MmSystemSize == MmSmallSystem)
    {
        MmThrottleTop = 250;
        MmThrottleBottom = 30;
    }
    else
    {
        MmThrottleTop = 450;
        MmThrottleBottom = 127;
    }

    //
    // Low/high memory notification thresholds. The registry gives MB.
    //
    if (MmLowMemoryThreshold)
    {
        LowPages = (MmLowMemoryThreshold * _1MB) >> PAGE_SHIFT;
    }
    else if (Pages >= ((1 * _1GB) >> PAGE_SHIFT))
    {
        LowPages = (32 * _1MB) >> PAGE_SHIFT;
    }
    else
    {
        LowPages = max(Pages / 32, MmPlentyFreePages);
    }

    if (MmHighMemoryThreshold)
    {
        HighPages = (MmHighMemoryThreshold * _1MB) >> PAGE_SHIFT;
    }
    else
    {
        HighPages = 3 * LowPages;
    }

    if (HighPages <= LowPages) HighPages = LowPages + 1;
    if (HighPages > Pages / 2) HighPages = Pages / 2;
    if (LowPages >= HighPages) LowPages = HighPages / 2;

    MmLowMemoryThresholdPages = LowPages;
    MmHighMemoryThresholdPages = HighPages;

    //
    // The zero page thread keeps a pool of zeroed pages ready
    //
    MiZeroedPagesTarget = MmPlentyFreePages;

    //
    // Nonpaged pool must always be able to grow by a little
    //
    MiNonPagedPoolPagesReserve = MmMinimumFreePages;

    DPRINT("Mm: MinFree %Iu, PlentyFree %Iu, ModMax %Iu, Low %Iu, High %Iu\n",
           MmMinimumFreePages, MmPlentyFreePages, MmModifiedPageMaximum,
           MmLowMemoryThresholdPages, MmHighMemoryThresholdPages);
}

/* REGISTRY TUNABLES *********************************************************/

VOID
NTAPI
MiReadRegistryTunables(VOID)
{
    //
    // The configuration manager writes raw registry data into the globals
    // before phase 0. Normalize everything here, once.
    //

    //
    // Product type: "WinNt" is a workstation, anything else a server
    //
    MmProductType = (MmProductType == MI_PRODUCT_TYPE_WINNT) ? 0 : 1;

    //
    // Large stack size: committed up front, kept within the reserve
    //
    if ((MmLargeStackSize == 0) || (MmLargeStackSize > KERNEL_LARGE_STACK_SIZE))
    {
        MmLargeStackSize = KERNEL_LARGE_STACK_SIZE;
    }
    MmLargeStackSize = (ULONG)ROUND_TO_PAGES(MmLargeStackSize);

    //
    // System PTEs: the registry value is a count; 0 or -1 means automatic
    //
    if ((MmNumberOfSystemPtes == 0) || (MmNumberOfSystemPtes == (ULONG)-1))
    {
        if (MmNumberOfPhysicalPages >= ((8 * _1GB) >> PAGE_SHIFT))
        {
            MmNumberOfSystemPtes = 4 * 1024 * 1024;
        }
        else if (MmNumberOfPhysicalPages >= ((1 * _1GB) >> PAGE_SHIFT))
        {
            MmNumberOfSystemPtes = 1024 * 1024;
        }
        else
        {
            MmNumberOfSystemPtes = 128 * 1024;
        }
    }

    MmNumberOfSystemPtes = max(MmNumberOfSystemPtes, 32 * 1024);
    MmNumberOfSystemPtes = (ULONG)min((ULONG64)MmNumberOfSystemPtes, MI_NUMBER_SYSTEM_PTES_MAX);
    MmNumberOfSystemPtes = ALIGN_UP_BY(MmNumberOfSystemPtes, PTE_PER_PAGE);

    //
    // Paged pool: 0 or -1 means automatic. Twice RAM, at least 256 MB, at
    // most the paged pool region.
    //
    if ((MmSizeOfPagedPoolInBytes == 0) || (MmSizeOfPagedPoolInBytes == (ULONG)-1))
    {
        MmSizeOfPagedPoolInBytes = max((MmNumberOfPhysicalPages << PAGE_SHIFT) * 2, 256 * _1MB);
    }
    MmSizeOfPagedPoolInBytes = max(MmSizeOfPagedPoolInBytes, MI_MIN_INIT_PAGED_POOLSIZE);
    MmSizeOfPagedPoolInBytes = min(MmSizeOfPagedPoolInBytes, MI_MAX_PAGED_POOL_SIZE);
    MmSizeOfPagedPoolInBytes = ALIGN_DOWN_BY(MmSizeOfPagedPoolInBytes, PDE_MAPPED_VA);

    //
    // Nonpaged pool: the registry value is a ceiling in bytes
    //
    if (MmSizeOfNonPagedPoolInBytes == (ULONG)-1) MmSizeOfNonPagedPoolInBytes = 0;
    MmMaximumNonPagedPoolInBytes = MmSizeOfNonPagedPoolInBytes;

    //
    // Pool usage percentage that triggers trimming (default 80)
    //
    if ((MmConsumedPoolPercentage == 0) || (MmConsumedPoolPercentage > 100))
    {
        MmConsumedPoolPercentage = 80;
    }

    //
    // Read cluster: at most the in-page block size
    //
    if ((MmReadClusterSize == 0) || (MmReadClusterSize >= MI_MAXIMUM_READ_CLUSTER))
    {
        MmReadClusterSize = 7;
    }

    if (MmMinimumStackCommitInBytes > KERNEL_LARGE_STACK_SIZE)
    {
        MmMinimumStackCommitInBytes = 0;
    }

    //
    // Thresholds above 4 GB in MB make no sense, they are typos
    //
    if (MmLowMemoryThreshold > 4096) MmLowMemoryThreshold = 0;
    if (MmHighMemoryThreshold > 4096) MmHighMemoryThreshold = 0;
}

/* PHYSICAL MEMORY BLOCK *****************************************************/

CODE_SEG("INIT")
static
PPHYSICAL_MEMORY_DESCRIPTOR
MiBuildPhysicalMemoryBlock(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ BOOLEAN (*IncludeType)(TYPE_OF_MEMORY))
{
    PLIST_ENTRY NextEntry;
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    PPHYSICAL_MEMORY_DESCRIPTOR Block;
    ULONG Runs = 0, Run;
    PFN_NUMBER NextPage = (PFN_NUMBER)-1, Pages = 0;

    //
    // Count the runs, merging adjacent descriptors
    //
    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (!IncludeType(Descriptor->MemoryType)) continue;
        if (Descriptor->PageCount == 0) continue;

        if (Descriptor->BasePage != NextPage) Runs++;
        NextPage = Descriptor->BasePage + Descriptor->PageCount;
    }

    Block = ExAllocatePoolWithTag(NonPagedPool,
                                  FIELD_OFFSET(PHYSICAL_MEMORY_DESCRIPTOR, Run) +
                                  max(Runs, 1) * sizeof(PHYSICAL_MEMORY_RUN),
                                  TAG_MM);
    if (!Block) return NULL;

    Run = (ULONG)-1;
    NextPage = (PFN_NUMBER)-1;
    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (!IncludeType(Descriptor->MemoryType)) continue;
        if (Descriptor->PageCount == 0) continue;

        if (Descriptor->BasePage != NextPage)
        {
            Run++;
            Block->Run[Run].BasePage = Descriptor->BasePage;
            Block->Run[Run].PageCount = 0;
        }

        Block->Run[Run].PageCount += Descriptor->PageCount;
        Pages += Descriptor->PageCount;
        NextPage = Descriptor->BasePage + Descriptor->PageCount;
    }

    Block->NumberOfRuns = Runs;
    Block->NumberOfPages = Pages;
    return Block;
}

CODE_SEG("INIT")
static
BOOLEAN
MiIsRamDescriptorType(
    _In_ TYPE_OF_MEMORY MemoryType)
{
    return !MiIsMemoryTypeInvisible(MemoryType) && (MemoryType != LoaderBad);
}

/* LOW AND HIGH MEMORY EVENTS ************************************************/

CODE_SEG("INIT")
static
NTSTATUS
MiCreateMemoryEvent(
    _In_ PCWSTR Name,
    _Out_ PKEVENT *Event)
{
    UNICODE_STRING EventName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE EventHandle;
    NTSTATUS Status;

    RtlInitUnicodeString(&EventName, Name);
    InitializeObjectAttributes(&ObjectAttributes,
                               &EventName,
                               OBJ_KERNEL_HANDLE | OBJ_PERMANENT | OBJ_OPENIF,
                               NULL,
                               NULL);

    Status = ZwCreateEvent(&EventHandle,
                           EVENT_ALL_ACCESS,
                           &ObjectAttributes,
                           NotificationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status)) return Status;

    Status = ObReferenceObjectByHandle(EventHandle,
                                       EVENT_MODIFY_STATE,
                                       ExEventObjectType,
                                       KernelMode,
                                       (PVOID *)Event,
                                       NULL);
    ZwClose(EventHandle);
    return Status;
}

CODE_SEG("INIT")
static
BOOLEAN
MiInitializeMemoryEvents(VOID)
{
    NTSTATUS Status;

    Status = MiCreateMemoryEvent(L"\\KernelObjects\\LowMemoryCondition", &MiLowMemoryEvent);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Mm: low memory event failed: %lx\n", Status);
        return FALSE;
    }

    Status = MiCreateMemoryEvent(L"\\KernelObjects\\HighMemoryCondition", &MiHighMemoryEvent);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Mm: high memory event failed: %lx\n", Status);
        return FALSE;
    }

    MiSignalAvailablePages();
    return TRUE;
}

/* COMMIT LIMIT **************************************************************/

static
VOID
MiComputeCommitLimit(VOID)
{
    SIZE_T Limit;

    //
    // Every page that is not permanently consumed can back commitment. What
    // has been charged so far is already part of the total.
    //
    Limit = MmAvailablePages + MmTotalCommittedPages;
    if (Limit > MmSystemCommitReserve) Limit -= MmSystemCommitReserve;
    Limit += MmPagingFileTotalPages;

    MmTotalCommitLimit = Limit;
    MmtotalCommitLimitMaximum = Limit;
}

/* SYSTEM THREADS ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeSystemThreads(VOID)
{
    HANDLE ThreadHandle;
    OBJECT_ATTRIBUTES ObjectAttributes;
    NTSTATUS Status;

    //
    // Modified and mapped page writers
    //
    MiInitializeModifiedWriter();

    //
    // Segment dereference thread: deletes segments outside of the caller's
    // locks and trims unused segments under pressure
    //
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = PsCreateSystemThread(&ThreadHandle,
                                  THREAD_ALL_ACCESS,
                                  &ObjectAttributes,
                                  NULL,
                                  NULL,
                                  MiDereferenceSegmentThread,
                                  NULL);
    if (!NT_SUCCESS(Status))
    {
        KeBugCheckEx(MEMORY1_INITIALIZATION_FAILED, Status, 2, 0, 0);
    }
    ZwClose(ThreadHandle);

    //
    // The balance set manager calls MmWorkingSetManager
    //
    MiInitializeWorkingSetManager();
}

/* MEMORY MANAGER INITIALIZATION *********************************************/

CODE_SEG("INIT")
static
VOID
MiInitializeSynchronization(VOID)
{
    KeInitializeEvent(&MmAvailablePagesEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&MmZeroingPageEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&MmModifiedPageWriterEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&MmWorkingSetManagerEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&MiMappedPageWriterEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&MmUnusedSegmentCleanup, NotificationEvent, FALSE);

    KeInitializeGuardedMutex(&MmPagedPoolMutex);
    KeInitializeGuardedMutex(&MmSectionCommitMutex);
    KeInitializeGuardedMutex(&MmSectionBasedMutex);
    KeInitializeGuardedMutex(&MmPageFileCreationLock);
    KeInitializeGuardedMutex(&MiSessionIdMutex);

    KeInitializeSpinLock(&MmExpansionLock);
    KeInitializeSpinLock(&MiPageFileLock);
    KeInitializeSpinLock(&MiLoadedModuleListLock);

    KeInitializeMutant(&MmSystemLoadLock, FALSE);
    KeInitializeSemaphore(&MmDereferenceSegmentSemaphore, 0, MAXLONG);

    InitializeListHead(&MmWorkingSetExpansionHead);
    InitializeListHead(&MmUnusedSegmentList);
    InitializeListHead(&MmDereferenceSegmentHeader);
    InitializeListHead(&MmLoadedUserImageList);
    InitializeListHead(&MiSessionWsList);
    InitializeListHead(&MmSessionGlobalList);

    InitializeSListHead(&MmDeadStackSListHead);

    ExInitializeResourceLite(&MmSectionExtendResource);
    ExInitializeResourceLite(&MmSectionExtendSetResource);
}

CODE_SEG("INIT")
static
BOOLEAN
MiInitSystemPhase0(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    NTSTATUS Status;
    PEPROCESS Process = PsGetCurrentProcess();

    MiLoaderBlock = LoaderBlock;
    MiPhase = 0;

    MiInitializeSynchronization();

    //
    // Physical memory layout and the sizes that depend on it
    //
    MiScanMemoryDescriptors(LoaderBlock);
    MiComputeSystemSize();
    MiReadRegistryTunables();
    MiComputeColorInformation();

    MmPagedPoolEnd = (PVOID)((ULONG_PTR)MmPagedPoolStart + MmSizeOfPagedPoolInBytes - 1);

    //
    // Page tables, PFN database, hyperspace, nonpaged pool, system PTEs
    //
    Status = MiInitMachineDependent(LoaderBlock);
    if (!NT_SUCCESS(Status)) return FALSE;

    MiComputeMemoryThresholds();

    //
    // Keep enough resident pages back so that locking pages down can never
    // starve the pager
    //
    MmResidentAvailablePages = MmAvailablePages;
    if (MmResidentAvailablePages > MI_MINIMUM_RESIDENT_AVAILABLE + MmMinimumFreePages)
    {
        MmResidentAvailablePages -= MI_MINIMUM_RESIDENT_AVAILABLE + MmMinimumFreePages;
    }

    //
    // Pool
    //
    InitializePool(NonPagedPool, 0);
    MiInitializePagedPool();
    InitializePool(PagedPool, 0);

    //
    // The boot process working set list lives in its hyperspace
    //
    MiInitializeWorkingSetList(Process);

    MmPhysicalMemoryBlock = MiBuildPhysicalMemoryBlock(LoaderBlock, MiIsRamDescriptorType);
    if (!MmPhysicalMemoryBlock) return FALSE;
    MiLowestPageForContiguous = MmLowestPhysicalPage;

    //
    // System space views and the system cache working set
    //
    if (!MiInitializeSystemSpaceMap(NULL)) return FALSE;
    MiInitializeSystemCacheWorkingSet();

    MiInitializeSessionSpaceLayout();
    MiInitializeKernelStacks();
    MiInitializeSectionSupport();
    MiInitializeInPageSupport();
    MiInitializeIoSpaceTracking();
    MiInitializeLargePageSupport();
    MiInitializeDebuggerMapping();

    //
    // Loaded module list: must be copied out of loader memory before
    // MmFreeLoaderBlock runs
    //
    if (!MiInitializeLoadedModuleList(LoaderBlock)) return FALSE;

    MiInitializeDriverVerifier();
    MiInitializeSpecialPool();

    MiComputeCommitLimit();

    DPRINT1("Mm: phase 0 done, %Iu pages available, commit limit %Iu\n",
            MmAvailablePages, MmTotalCommitLimit);
    return TRUE;
}

CODE_SEG("INIT")
static
BOOLEAN
MiInitSystemPhase1(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    UNREFERENCED_PARAMETER(LoaderBlock);

    MiPhase = 1;

    //
    // Object types exist now
    //
    if (!MmInitSectionImplementation()) return FALSE;

    MiInitializeSessionIds();

    if (!MiInitializeMemoryEvents()) return FALSE;

    MiInitializePagingFiles();

    MiInitializeSystemThreads();

    MiComputeCommitLimit();
    return TRUE;
}

CODE_SEG("INIT")
static
BOOLEAN
MiInitSystemPhase2(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    UNREFERENCED_PARAMETER(LoaderBlock);

    MiPhase = 2;
    MiInitializationComplete = TRUE;
    return TRUE;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
MmInitSystem(
    _In_ ULONG Phase,
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    switch (Phase)
    {
        case 0:
            return MiInitSystemPhase0(LoaderBlock);

        case 1:
            return MiInitSystemPhase1(LoaderBlock);

        case 2:
            return MiInitSystemPhase2(LoaderBlock);

        default:
            KeBugCheck(UNEXPECTED_INITIALIZATION_CALL);
    }
}

/* LOADER BLOCK RELEASE ******************************************************/

static
BOOLEAN
MiIsReclaimableLoaderType(
    _In_ TYPE_OF_MEMORY MemoryType)
{
    return ((MemoryType == LoaderOsloaderHeap) ||
            (MemoryType == LoaderRegistryData) ||
            (MemoryType == LoaderNlsData));
}

static
VOID
MiFreeLoaderFrame(
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1, ParentPfn;
    PMMPTE PointerPte;

    Pfn1 = MiGetPfnEntry(PageFrameIndex);
    if (!Pfn1) return;
    if (Pfn1->u3.e1.PageLocation != ActiveAndValid) return;

    //
    // The loader maps its allocations through KSEG0. Drop that mapping and
    // the reference it holds on its page table.
    //
    PointerPte = MiGetPteAddress((PVOID)(MI_KSEG0_START + (PageFrameIndex << PAGE_SHIFT)));
    if (MiIsPdeForAddressValid((PVOID)(MI_KSEG0_START + (PageFrameIndex << PAGE_SHIFT))) &&
        (PointerPte->u.Long & MM_PTE_VALID_MASK) &&
        (MI_GET_PAGE_FRAME_FROM_PTE(PointerPte) == PageFrameIndex))
    {
        MI_ERASE_PTE(PointerPte);

        ParentPfn = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte)));
        if (ParentPfn)
        {
            ASSERT(ParentPfn->u2.ShareCount > 1);
            ParentPfn->u2.ShareCount--;
            ParentPfn->UsedPageTableEntries--;
        }

        if (Pfn1->u2.ShareCount) Pfn1->u2.ShareCount--;
    }

    //
    // Still mapped somewhere else: leave it alone
    //
    if (Pfn1->u2.ShareCount != 0) return;

    Pfn1->u3.e2.ReferenceCount = 0;
    Pfn1->PteAddress = NULL;
    Pfn1->u4.PteFrame = 0;
    Pfn1->u4.Usage = MiPfnUsageUnknown;
    Pfn1->u3.e1.CacheAttribute = MiNotMapped;
    MiInsertPageInFreeList(PageFrameIndex);
}

VOID
NTAPI
MmFreeLoaderBlock(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PLIST_ENTRY NextEntry;
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    PPHYSICAL_MEMORY_RUN Runs;
    ULONG Count = 0, i;
    PFN_NUMBER PageFrameIndex, Freed = 0;
    KIRQL OldIrql;

    //
    // Executive components still point into loader memory (boot driver
    // entries, names, hive and NLS data). Until each of them copies what it
    // keeps, loader memory stays resident.
    //
    if (!MiReclaimLoaderMemory) return;

    //
    // The descriptors live in loader heap memory, which is about to go.
    // Capture the runs first.
    //
    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (MiIsReclaimableLoaderType(Descriptor->MemoryType) && Descriptor->PageCount) Count++;
    }

    if (Count == 0) return;

    Runs = ExAllocatePoolWithTag(NonPagedPool, Count * sizeof(PHYSICAL_MEMORY_RUN), TAG_MM);
    if (!Runs) return;

    Count = 0;
    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (!MiIsReclaimableLoaderType(Descriptor->MemoryType) || !Descriptor->PageCount) continue;

        Runs[Count].BasePage = Descriptor->BasePage;
        Runs[Count].PageCount = Descriptor->PageCount;
        Count++;
    }

    //
    // Nothing may touch the loader block from here on
    //
    MiLoaderBlock = NULL;

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        for (PageFrameIndex = Runs[i].BasePage;
             PageFrameIndex < Runs[i].BasePage + Runs[i].PageCount;
             PageFrameIndex++)
        {
            MiFreeLoaderFrame(PageFrameIndex);
            Freed++;
        }
    }
    MiReleasePfnLock(OldIrql);

    //
    // KSEG0 entries were erased on every processor's behalf
    //
    MiFlushEntireTb();

    ExFreePoolWithTag(Runs, TAG_MM);

    MiSignalAvailablePages();
    MiComputeCommitLimit();

    DPRINT1("Mm: released %Iu loader pages\n", Freed);
}

/* SYSTEM SIZE QUERIES *******************************************************/

MM_SYSTEMSIZE
NTAPI
MmQuerySystemSize(VOID)
{
    return (MM_SYSTEMSIZE)MmSystemSize;
}

BOOLEAN
NTAPI
MmIsThisAnNtAsSystem(VOID)
{
    return (MmProductType != 0);
}

/* EOF */
