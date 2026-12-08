/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 machine dependent initialization and PFN database build
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "../mi.h"

/* GLOBALS *******************************************************************/

//
// Largest free descriptor, consumed from the top by the early allocator
// until the PFN database exists. The original extent is kept so the pages
// we took can be accounted for once the database is built.
//
PMEMORY_ALLOCATION_DESCRIPTOR MxFreeDescriptor;
MEMORY_ALLOCATION_DESCRIPTOR MxOldFreeDescriptor;
static BOOLEAN MiEarlyAllocatorRetired;

PULONG MiNonPagedPoolVaBitMapBuffer;

//
// Kernel PML4 slots that are private to an address space and must never be
// pre-populated with shared page directory pointer pages
//
#define MI_PXE_SELFMAP_INDEX                ((ULONG)((PTE_BASE >> PXI_SHIFT) & 0x1FF))
#define MI_PXE_HYPERSPACE_INDEX             ((ULONG)((MI_HYPER_SPACE_START >> PXI_SHIFT) & 0x1FF))
#define MI_PXE_SESSION_INDEX                ((ULONG)((MI_SESSION_SPACE_START >> PXI_SHIFT) & 0x1FF))

/* EARLY PAGE ALLOCATION *****************************************************/

CODE_SEG("INIT")
PFN_NUMBER
NTAPI
MiEarlyAllocPages(
    _In_ PFN_NUMBER NumberOfPages)
{
    PFN_NUMBER PageFrameIndex;

    ASSERT(!MiEarlyAllocatorRetired);

    if (MxFreeDescriptor->PageCount < NumberOfPages)
    {
        KeBugCheckEx(INSTALL_MORE_MEMORY,
                     MmNumberOfPhysicalPages,
                     MxFreeDescriptor->PageCount,
                     MxOldFreeDescriptor.PageCount,
                     NumberOfPages);
    }

    //
    // Take from the top so low memory stays available for devices that can
    // only address the first 16 MB or 4 GB
    //
    MxFreeDescriptor->PageCount -= NumberOfPages;
    PageFrameIndex = MxFreeDescriptor->BasePage + MxFreeDescriptor->PageCount;
    return PageFrameIndex;
}

CODE_SEG("INIT")
static
VOID
MiEarlyMakeTableValid(
    _In_ PMMPTE PointerPte)
{
    MMPTE TempPte;
    PFN_NUMBER PageFrameIndex;

    if (PointerPte->u.Long & MM_PTE_VALID_MASK) return;

    PageFrameIndex = MiEarlyAllocPages(1);
    MI_MAKE_VALID_PDE(&TempPte, PageFrameIndex, FALSE);
    MI_WRITE_VALID_PTE(PointerPte, TempPte);

    //
    // A not-present entry is never cached by the TB, the page is reachable
    // through the self map right away
    //
    RtlZeroMemory(MiGetVirtualAddressMappedByPte(PointerPte), PAGE_SIZE);
}

CODE_SEG("INIT")
static
VOID
MiEarlyMakeDataPageValid(
    _In_ PMMPTE PointerPte)
{
    MMPTE TempPte;
    PFN_NUMBER PageFrameIndex;

    if (PointerPte->u.Long & MM_PTE_VALID_MASK) return;

    PageFrameIndex = MiEarlyAllocPages(1);
    MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex, MM_READWRITE);
    MI_WRITE_VALID_PTE(PointerPte, TempPte);
    RtlZeroMemory(MiGetVirtualAddressMappedByPte(PointerPte), PAGE_SIZE);
}

CODE_SEG("INIT")
VOID
NTAPI
MiEarlyMapRange(
    _In_ PVOID StartingAddress,
    _In_ PVOID EndingAddress,
    _In_ BOOLEAN MapLeafPtes)
{
    ULONG_PTR Va, LastVa;

    Va = (ULONG_PTR)PAGE_ALIGN(StartingAddress);
    LastVa = (ULONG_PTR)PAGE_ALIGN(EndingAddress);

    for (;;)
    {
        MiEarlyMakeTableValid(MiGetPxeAddress((PVOID)Va));
        MiEarlyMakeTableValid(MiGetPpeAddress((PVOID)Va));
        MiEarlyMakeTableValid(MiGetPdeAddress((PVOID)Va));

        if (MapLeafPtes)
        {
            MiEarlyMakeDataPageValid(MiGetPteAddress((PVOID)Va));
            if (Va >= LastVa) break;
            Va += PAGE_SIZE;
        }
        else
        {
            //
            // Only the page tables are wanted, step a whole PDE at a time
            //
            if ((Va | (PDE_MAPPED_VA - 1)) >= LastVa) break;
            Va = (Va | (PDE_MAPPED_VA - 1)) + 1;
        }
    }
}

/* ADDRESS SPACE PREPARATION *************************************************/

CODE_SEG("INIT")
static
VOID
MiRemoveLoaderIdentityMappings(VOID)
{
    PMMPTE PointerPxe;
    ULONG i;

    //
    // The loader identity-maps everything it allocated. Those mappings live in
    // the user half of the boot address space and must be gone before the
    // first user VAD can be created. The page table pages themselves were
    // allocated as LoaderMemoryData and are simply abandoned.
    //
    PointerPxe = MiGetPxeAddress(NULL);
    for (i = 0; i < PXE_PER_PAGE / 2; i++)
    {
        PointerPxe[i].u.Long = 0;
    }

    KeFlushCurrentTb();
}

CODE_SEG("INIT")
static
VOID
MiCreateSharedSystemPageDirectoryParents(VOID)
{
    PMMPTE PointerPxe;
    ULONG Index;

    //
    // Every PML4 slot of the shared system address space gets its page
    // directory pointer page now. New address spaces copy these slots once
    // and never have to be synchronized again.
    //
    PointerPxe = MiGetPxeAddress((PVOID)MI_PAGE_TABLE_BASE);
    for (Index = MI_PXE_SELFMAP_INDEX; Index < PXE_PER_PAGE; Index++)
    {
        if ((Index == MI_PXE_SELFMAP_INDEX) ||
            (Index == MI_PXE_HYPERSPACE_INDEX) ||
            (Index == MI_PXE_SESSION_INDEX))
        {
            continue;
        }

        MiEarlyMakeTableValid(&PointerPxe[Index - MI_PXE_SELFMAP_INDEX]);
    }
}

CODE_SEG("INIT")
static
VOID
MiInitializeBootHyperSpace(VOID)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PMMPTE PointerPte;

    //
    // Hyperspace PPE, the page table holding the per-processor mapping slots
    // and the first page of the working set list
    //
    MiEarlyMapRange((PVOID)MI_MAPPING_RANGE_START, (PVOID)(MI_MAPPING_RANGE_END - 1), FALSE);
    MiEarlyMapRange((PVOID)MI_WORKING_SET_LIST, (PVOID)MI_WORKING_SET_LIST, TRUE);

    PointerPte = MiGetPteAddress((PVOID)MI_WORKING_SET_LIST);
    Process->WorkingSetPage = MI_GET_PAGE_FRAME_FROM_PTE(PointerPte);

    Process->Pcb.DirectoryTableBase[0] = __readcr3() & MM_PTE_FRAME_MASK;
    Process->Pcb.DirectoryTableBase[1] =
        MI_GET_PAGE_FRAME_FROM_PTE(MiGetPxeAddress((PVOID)MI_HYPER_SPACE_START)) << PAGE_SHIFT;

    MmSystemProcessPageDirectory = (PFN_NUMBER)(Process->Pcb.DirectoryTableBase[0] >> PAGE_SHIFT);
}

/* PFN DATABASE CONSTRUCTION *************************************************/

CODE_SEG("INIT")
static
VOID
MiComputePfnDatabaseLayout(
    _Out_ PULONG_PTR MetadataEnd)
{
    ULONG_PTR Address;
    SIZE_T PfnDatabaseSize, BitmapBytes;

    MmPfnDatabase = (PVOID)MI_PFN_DATABASE_START;
    MiPfnDatabase = (PMMPFN)MmPfnDatabase;

    PfnDatabaseSize = (MmHighestPhysicalPage + 1) * sizeof(MMPFN);
    Address = ALIGN_UP_BY(MI_PFN_DATABASE_START + PfnDatabaseSize, PAGE_SIZE);

    //
    // Color tables: one array per list (zeroed, free)
    //
    MmFreePagesByColor[ZeroedPageList] = (PMMCOLOR_TABLES)Address;
    MmFreePagesByColor[FreePageList] = &MmFreePagesByColor[ZeroedPageList][MmSecondaryColors];
    Address += 2 * MmSecondaryColors * sizeof(MMCOLOR_TABLES);
    Address = ALIGN_UP_BY(Address, 64);

    //
    // Bitmap of frames that have an entry (RAM)
    //
    BitmapBytes = ALIGN_UP_BY(MmHighestPhysicalPage + 1, 32) / 8;
    MiPfnBitMap.Buffer = NULL;
    MiPfnBitMap.SizeOfBitMap = (ULONG)(MmHighestPhysicalPage + 1);
    Address += BitmapBytes;
    Address = ALIGN_UP_BY(Address, 64);

    //
    // Nonpaged pool virtual allocation bitmap
    //
    BitmapBytes = ALIGN_UP_BY(MmMaximumNonPagedPoolInPages, 32) / 8;
    Address += BitmapBytes;

    *MetadataEnd = ALIGN_UP_BY(Address, PAGE_SIZE);
}

CODE_SEG("INIT")
static
VOID
MiMapPfnDatabase(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG_PTR MetadataEnd)
{
    PLIST_ENTRY NextEntry;
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    PFN_NUMBER BasePage, PageCount;
    ULONG_PTR MetadataStart;

    //
    // The database is sparse: only frames that are RAM get backing pages
    //
    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (MiIsMemoryTypeInvisible(Descriptor->MemoryType)) continue;

        if (Descriptor == MxFreeDescriptor)
        {
            BasePage = MxOldFreeDescriptor.BasePage;
            PageCount = MxOldFreeDescriptor.PageCount;
        }
        else
        {
            BasePage = Descriptor->BasePage;
            PageCount = Descriptor->PageCount;
        }

        if (PageCount == 0) continue;

        MiEarlyMapRange(&MiPfnDatabase[BasePage],
                        (PUCHAR)&MiPfnDatabase[BasePage + PageCount] - 1,
                        TRUE);
    }

    //
    // Color tables and bitmaps directly follow the database
    //
    MetadataStart = (ULONG_PTR)MmFreePagesByColor[ZeroedPageList];
    MiEarlyMapRange((PVOID)MetadataStart, (PVOID)(MetadataEnd - 1), TRUE);

    MiPfnBitMap.Buffer = (PULONG)((ULONG_PTR)MmFreePagesByColor[ZeroedPageList] +
                                  ALIGN_UP_BY(2 * MmSecondaryColors * sizeof(MMCOLOR_TABLES), 64));

    MiNonPagedPoolVaBitMapBuffer =
        (PULONG)ALIGN_UP_BY((ULONG_PTR)MiPfnBitMap.Buffer +
                            ALIGN_UP_BY(MmHighestPhysicalPage + 1, 32) / 8, 64);
}

CODE_SEG("INIT")
static
VOID
MiInitializeFreePfn(
    _In_ PFN_NUMBER PageFrameIndex)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    Pfn1->u3.e1.CacheAttribute = MiNotMapped;
    MiInsertPageInFreeList(PageFrameIndex);
}

CODE_SEG("INIT")
static
VOID
MiInitializeActivePfn(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ MI_PFN_USAGE Usage)
{
    PMMPFN Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);

    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e1.CacheAttribute = MiCached;
    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount = 0;
    Pfn1->PteAddress = NULL;
    Pfn1->u4.Usage = Usage;
    MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, MM_EXECUTE_READWRITE);
}

CODE_SEG("INIT")
static
VOID
MiAddDescriptorToDatabase(
    _In_ PFN_NUMBER BasePage,
    _In_ PFN_NUMBER PageCount,
    _In_ TYPE_OF_MEMORY MemoryType)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;

    if (MiIsMemoryTypeFree(MemoryType))
    {
        //
        // Ascending insertion at the list head leaves the highest frames
        // to be handed out first
        //
        for (PageFrameIndex = BasePage; PageFrameIndex < BasePage + PageCount; PageFrameIndex++)
        {
            //
            // Frame 0 is the "no page" value of the list code and holds
            // real mode data on PCs: keep it out of circulation
            //
            if (PageFrameIndex == 0)
            {
                MiInitializeActivePfn(0, MiPfnUsageUnknown);
                continue;
            }

            MiInitializeFreePfn(PageFrameIndex);
        }
    }
    else if (MemoryType == LoaderBad)
    {
        for (PageFrameIndex = BasePage; PageFrameIndex < BasePage + PageCount; PageFrameIndex++)
        {
            Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
            Pfn1->u3.e1.CacheAttribute = MiNotMapped;
            MiInsertPageInList(&MmBadPageListHead, PageFrameIndex);
        }
    }
    else if (MemoryType == LoaderXIPRom)
    {
        for (PageFrameIndex = BasePage; PageFrameIndex < BasePage + PageCount; PageFrameIndex++)
        {
            Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
            Pfn1->u3.e1.PageLocation = ActiveAndValid;
            Pfn1->u3.e1.Rom = 1;
            Pfn1->u3.e1.PrototypePte = 1;
            Pfn1->u3.e1.CacheAttribute = MiCached;
        }
    }
    else
    {
        for (PageFrameIndex = BasePage; PageFrameIndex < BasePage + PageCount; PageFrameIndex++)
        {
            MiInitializeActivePfn(PageFrameIndex, MiPfnUsageLoader);
        }
    }
}

CODE_SEG("INIT")
static
VOID
MiSetupPfnForMappedFrame(
    _In_ PFN_NUMBER PageFrameIndex,
    _In_ PMMPTE PointerPte,
    _In_ MI_PFN_USAGE Usage,
    _In_ BOOLEAN ChargeParent)
{
    PMMPFN Pfn1, ParentPfn;

    Pfn1 = MiGetPfnEntry(PageFrameIndex);
    if (!Pfn1) return;

    //
    // The page table holding this entry is referenced once per valid entry
    // that points at a RAM frame
    //
    if (ChargeParent)
    {
        ParentPfn = MiGetPfnEntry(MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte)));
        if (ParentPfn) ParentPfn->u2.ShareCount++;
    }

    //
    // Frames mapped more than once (rare: the loader maps some ranges twice)
    // keep their first PTE as the owning one
    //
    if (Pfn1->u2.ShareCount == 0)
    {
        Pfn1->PteAddress = PointerPte;
        Pfn1->u4.PteFrame = MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress(PointerPte));
    }

    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount++;
    if (Pfn1->u4.Usage == MiPfnUsageUnknown || Pfn1->u4.Usage == MiPfnUsageLoader)
    {
        Pfn1->u4.Usage = Usage;
    }
}

CODE_SEG("INIT")
static
ULONG
MiCountValidEntries(
    _In_ PMMPTE FirstEntry)
{
    ULONG i, Count = 0;

    for (i = 0; i < PTE_PER_PAGE; i++)
    {
        if (FirstEntry[i].u.Long != 0) Count++;
    }

    return Count;
}

CODE_SEG("INIT")
static
VOID
MiBuildPfnDatabaseFromPageTables(VOID)
{
    PMMPTE PointerPxe, PointerPpe, PointerPde, PointerPte;
    PFN_NUMBER TopLevelPage, PageFrameIndex;
    PMMPFN Pfn1;
    ULONG i, j, k, l, m;

    //
    // The PML4 maps itself through the self-map slot
    //
    PointerPxe = MiGetPxeAddress(NULL);
    TopLevelPage = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPxe[MI_PXE_SELFMAP_INDEX]);
    Pfn1 = MiGetPfnEntry(TopLevelPage);
    ASSERT(Pfn1 != NULL);
    Pfn1->PteAddress = &PointerPxe[MI_PXE_SELFMAP_INDEX];
    Pfn1->u4.PteFrame = TopLevelPage;
    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount = 1;
    Pfn1->u4.Usage = MiPfnUsagePageTable;
    Pfn1->UsedPageTableEntries = MiCountValidEntries(PointerPxe);

    for (i = PXE_PER_PAGE / 2; i < PXE_PER_PAGE; i++)
    {
        if (i == MI_PXE_SELFMAP_INDEX) continue;
        if (!(PointerPxe[i].u.Long & MM_PTE_VALID_MASK)) continue;

        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPxe[i]);
        MiSetupPfnForMappedFrame(PageFrameIndex, &PointerPxe[i], MiPfnUsagePageTable, TRUE);

        PointerPpe = (PMMPTE)MiGetVirtualAddressMappedByPte(&PointerPxe[i]);
        Pfn1 = MiGetPfnEntry(PageFrameIndex);
        if (Pfn1) Pfn1->UsedPageTableEntries = MiCountValidEntries(PointerPpe);

        for (j = 0; j < PPE_PER_PAGE; j++)
        {
            if (!(PointerPpe[j].u.Long & MM_PTE_VALID_MASK)) continue;

            PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPpe[j]);
            if (PointerPpe[j].u.Long & MM_PTE_LARGE_PAGE_MASK)
            {
                //
                // 1 GB page, every frame is data
                //
                for (m = 0; m < PDE_PER_PAGE * PTE_PER_PAGE; m++)
                {
                    MiSetupPfnForMappedFrame(PageFrameIndex + m, &PointerPpe[j], MiPfnUsageLoader, (BOOLEAN)(m == 0));
                }
                continue;
            }

            MiSetupPfnForMappedFrame(PageFrameIndex, &PointerPpe[j], MiPfnUsagePageTable, TRUE);
            PointerPde = (PMMPTE)MiGetVirtualAddressMappedByPte(&PointerPpe[j]);
            Pfn1 = MiGetPfnEntry(PageFrameIndex);
            if (Pfn1) Pfn1->UsedPageTableEntries = MiCountValidEntries(PointerPde);

            for (k = 0; k < PDE_PER_PAGE; k++)
            {
                if (!(PointerPde[k].u.Long & MM_PTE_VALID_MASK)) continue;

                PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPde[k]);
                if (PointerPde[k].u.Long & MM_PTE_LARGE_PAGE_MASK)
                {
                    for (m = 0; m < PTE_PER_PAGE; m++)
                    {
                        MiSetupPfnForMappedFrame(PageFrameIndex + m, &PointerPde[k], MiPfnUsageLoader, (BOOLEAN)(m == 0));
                    }
                    continue;
                }

                MiSetupPfnForMappedFrame(PageFrameIndex, &PointerPde[k], MiPfnUsagePageTable, TRUE);
                PointerPte = (PMMPTE)MiGetVirtualAddressMappedByPte(&PointerPde[k]);
                Pfn1 = MiGetPfnEntry(PageFrameIndex);
                if (Pfn1) Pfn1->UsedPageTableEntries = MiCountValidEntries(PointerPte);

                for (l = 0; l < PTE_PER_PAGE; l++)
                {
                    if (!(PointerPte[l].u.Long & MM_PTE_VALID_MASK)) continue;

                    PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPte[l]);
                    MiSetupPfnForMappedFrame(PageFrameIndex, &PointerPte[l], MiPfnUsageLoader, TRUE);
                }
            }
        }
    }
}

CODE_SEG("INIT")
VOID
NTAPI
MiBuildPfnDatabase(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PLIST_ENTRY NextEntry;
    PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;
    PFN_NUMBER UsedBase, UsedCount;
    KIRQL OldIrql;

    MiInitializeColorTables();

    //
    // Mark every RAM frame in the bitmap first: list insertion below goes
    // through MiGetPfnEntry
    //
    RtlClearAllBits(&MiPfnBitMap);
    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (MiIsMemoryTypeInvisible(Descriptor->MemoryType)) continue;

        if (Descriptor == MxFreeDescriptor)
        {
            RtlSetBits(&MiPfnBitMap, (ULONG)MxOldFreeDescriptor.BasePage, (ULONG)MxOldFreeDescriptor.PageCount);
        }
        else if (Descriptor->PageCount)
        {
            RtlSetBits(&MiPfnBitMap, (ULONG)Descriptor->BasePage, (ULONG)Descriptor->PageCount);
        }
    }

    //
    // The allocator is done; what is left of the free descriptor is free,
    // what was carved from its top is in use
    //
    MiEarlyAllocatorRetired = TRUE;
    UsedBase = MxFreeDescriptor->BasePage + MxFreeDescriptor->PageCount;
    UsedCount = MxOldFreeDescriptor.PageCount - MxFreeDescriptor->PageCount;

    OldIrql = MiAcquirePfnLock();

    for (NextEntry = LoaderBlock->MemoryDescriptorListHead.Flink;
         NextEntry != &LoaderBlock->MemoryDescriptorListHead;
         NextEntry = NextEntry->Flink)
    {
        Descriptor = CONTAINING_RECORD(NextEntry, MEMORY_ALLOCATION_DESCRIPTOR, ListEntry);
        if (MiIsMemoryTypeInvisible(Descriptor->MemoryType)) continue;
        if (Descriptor == MxFreeDescriptor) continue;
        if (Descriptor->PageCount == 0) continue;

        MiAddDescriptorToDatabase(Descriptor->BasePage, Descriptor->PageCount, Descriptor->MemoryType);
    }

    MiAddDescriptorToDatabase(UsedBase, UsedCount, LoaderMemoryData);
    MiAddDescriptorToDatabase(MxFreeDescriptor->BasePage, MxFreeDescriptor->PageCount, LoaderFree);

    //
    // Give the loader its descriptor back so the physical memory block and
    // MmFreeLoaderBlock see the real layout; the carved pages stay in use
    // through their PFN entries.
    //
    *MxFreeDescriptor = MxOldFreeDescriptor;

    MiBuildPfnDatabaseFromPageTables();

    MiReleasePfnLock(OldIrql);
}

/* MACHINE DEPENDENT INITIALIZATION ******************************************/

CODE_SEG("INIT")
static
VOID
MiComputeNonPagedPoolLayout(
    _In_ ULONG_PTR MetadataEnd)
{
    SIZE_T MaximumSize;

    //
    // Nonpaged pool may grow to three quarters of RAM, bounded by its virtual
    // region. The registry can lower (never raise past RAM) the maximum.
    //
    MaximumSize = (MmNumberOfPhysicalPages * 3 / 4) << PAGE_SHIFT;
    if (MmMaximumNonPagedPoolInBytes && (MmMaximumNonPagedPoolInBytes < MaximumSize))
    {
        MaximumSize = MmMaximumNonPagedPoolInBytes;
    }

    MaximumSize = max(MaximumSize, 64 * _1MB);
    MaximumSize = min(MaximumSize, MI_MAX_NONPAGED_POOL_SIZE);
    MaximumSize &= ~(SIZE_T)(PDE_MAPPED_VA - 1);

    MmMaximumNonPagedPoolInBytes = MaximumSize;
    MmMaximumNonPagedPoolInPages = MaximumSize >> PAGE_SHIFT;
    MmSizeOfNonPagedPoolInBytes = MaximumSize;

    //
    // The metadata end is only known after the bitmap size is known, so this
    // is evaluated twice: once to size, once to place
    //
    if (MetadataEnd)
    {
        MmNonPagedPoolStart = (PVOID)ALIGN_UP_BY(MetadataEnd, PDE_MAPPED_VA);
        MmNonPagedPoolExpansionStart = MmNonPagedPoolStart;
        MmNonPagedPoolEnd = (PVOID)((ULONG_PTR)MmNonPagedPoolStart + MaximumSize - 1);
        ASSERT((ULONG_PTR)MmNonPagedPoolEnd < MI_HAL_VA_START);
    }
}

CODE_SEG("INIT")
NTSTATUS
NTAPI
MiInitMachineDependent(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    ULONG_PTR MetadataEnd;
    PMMPTE PointerPte;
    MMPTE TempPte;

    ASSERT(MxFreeDescriptor != NULL);
    MxOldFreeDescriptor = *MxFreeDescriptor;

    //
    // PTE templates
    //
    MI_MAKE_VALID_PDE(&ValidKernelPde, 0, FALSE);
    MI_MAKE_VALID_KERNEL_PTE(&ValidKernelPte, 0, MM_READWRITE);

    MiNoExecuteSupported = TRUE;
    MmLargePagesSupported = (KeFeatureBits & KF_LARGE_PAGE) ? TRUE : FALSE;
    MmLargePageMinimum = MmLargePagesSupported ? (ULONG)MI_LARGE_PAGE_SIZE : 0;

    MiRemoveLoaderIdentityMappings();

    MiCreateSharedSystemPageDirectoryParents();

    MiInitializeBootHyperSpace();

    //
    // Lay out and map the PFN database with its color tables and bitmaps
    //
    MiComputeNonPagedPoolLayout(0);
    MiComputePfnDatabaseLayout(&MetadataEnd);
    MiComputeNonPagedPoolLayout(MetadataEnd);
    MiMapPfnDatabase(LoaderBlock, MetadataEnd);

    //
    // Page tables for the debugger's physical mapping PTE: one page in
    // system PTE space is reserved later, it only needs its table now
    //
    MiBuildPfnDatabase(LoaderBlock);

    //
    // Resident pages are charged from now on (pool, system PTE bitmaps);
    // phase 0 recomputes the final value once the thresholds are known
    //
    MmResidentAvailablePages = MmAvailablePages;

    //
    // From here on pages come from the PFN lists
    //
    MiInitializeHyperSpace();

    MiInitializeNonPagedPool();

    MiInitializeSystemPtes((PMMPTE)MiGetPteAddress((PVOID)MI_SYSTEM_PTE_START),
                           MmNumberOfSystemPtes,
                           SystemPteSpace);

    //
    // The shared user data page is mapped read-only into every process
    //
    PointerPte = MiGetPteAddress((PVOID)KI_USER_SHARED_DATA);
    ASSERT(PointerPte->u.Long & MM_PTE_VALID_MASK);
    TempPte = *PointerPte;
    TempPte.u.Long |= MM_PTE_NO_EXECUTE_MASK | MM_PTE_ACCESS_MASK | MM_PTE_DIRTY_MASK;
    MI_UPDATE_VALID_PTE(PointerPte, TempPte);

    ASSERT(MmNonPagedPoolStart != NULL);
    ASSERT(MmNumberOfSystemPtes != 0);

    return STATUS_SUCCESS;
}

/* EOF */
