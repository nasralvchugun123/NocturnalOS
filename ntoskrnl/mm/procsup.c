/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel stacks, process address spaces, PEB and TEB
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A new address space starts with six pages: the top level table, the
 * hyperspace page directory pointer table and page directory, the page
 * table with the per-processor mapping slots, the page table of the working
 * set list and the first working set list page. Kernel PML4 entries are
 * copied from the current address space; their lower tables are shared.
 */

/* GLOBALS *******************************************************************/

#define MI_PROCESS_CREATION_PAGES           6
#define MI_PXE_SELFMAP_INDEX                ((ULONG)((PTE_BASE >> PXI_SHIFT) & 0x1FF))
#define MI_PXE_HYPERSPACE_INDEX             ((ULONG)((MI_HYPER_SPACE_START >> PXI_SHIFT) & 0x1FF))
#define MI_PDE_WSL_INDEX                    ((ULONG)((MI_WORKING_SET_LIST >> PDI_SHIFT) & 0x1FF))
#define MI_SHARED_USER_DATA_VA              ((PVOID)(ULONG_PTR)0x7FFE0000)

static ULONG MiProcessColorSeed = 0x1F3A;
static LONG MiDeadStackCount;
static ULONG MiRotatingUniprocessorNumber;

/* KERNEL STACKS *************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeKernelStacks(VOID)
{
    InitializeSListHead(&MmDeadStackSListHead);
    MiDeadStackCount = 0;

    //
    // Larger machines keep more stacks around for thread churn
    //
    if (MmNumberOfPhysicalPages >= ((512 * _1MB) >> PAGE_SHIFT)) MmMaximumDeadKernelStacks = 32;
    else if (MmNumberOfPhysicalPages >= ((128 * _1MB) >> PAGE_SHIFT)) MmMaximumDeadKernelStacks = 8;
    else MmMaximumDeadKernelStacks = 2;
}

//
// Back count PTEs below StackTopPte with zeroed pages. Large stacks are
// committed in full so they never have to grow under pressure.
//
static
BOOLEAN
MiCommitStackPages(
    _In_ PMMPTE FirstPte,
    _In_ PFN_NUMBER Count)
{
    PFN_NUMBER i, PageFrameIndex;
    MMPTE TempPte;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        while (MiEnsureAvailablePageOrWait(NULL, OldIrql))
        {
            NOTHING;
        }

        MI_WRITE_INVALID_PTE(&FirstPte[i], DemandZeroPte);
        PageFrameIndex = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
        MiInitializePfn(PageFrameIndex, &FirstPte[i], TRUE);
        MI_PFN_ELEMENT(PageFrameIndex)->u4.Usage = MiPfnUsageKernelStack;

        MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex, MM_READWRITE);
        MI_WRITE_VALID_PTE(&FirstPte[i], TempPte);
    }
    MiReleasePfnLock(OldIrql);

    return TRUE;
}

PVOID
NTAPI
MmCreateKernelStack(
    _In_ BOOLEAN LargeStack,
    _In_ UCHAR Node)
{
    PSLIST_ENTRY Entry;
    PMMPTE PointerPte;
    PFN_NUMBER StackPages;
    ULONG StackPtes;

    UNREFERENCED_PARAMETER(Node);

    if (!LargeStack)
    {
        Entry = InterlockedPopEntrySList(&MmDeadStackSListHead);
        if (Entry)
        {
            InterlockedDecrement(&MiDeadStackCount);
            return (PVOID)((ULONG_PTR)Entry + sizeof(SLIST_ENTRY));
        }
    }

    StackPages = LargeStack ? MI_LARGE_STACK_PAGES : MI_KERNEL_STACK_PAGES;
    StackPtes = (ULONG)StackPages + 1;

    if (!MiChargeResidentAvailable(StackPages, FALSE)) return NULL;
    if (!MiChargeCommitmentCantExpand(StackPages, FALSE))
    {
        MiReturnResidentAvailable(StackPages);
        return NULL;
    }

    PointerPte = MiReserveSystemPtes(StackPtes, SystemPteSpace);
    if (!PointerPte)
    {
        MiReturnCommitment(StackPages);
        MiReturnResidentAvailable(StackPages);
        return NULL;
    }

    //
    // The lowest PTE stays empty as the overflow guard
    //
    MI_ERASE_PTE(PointerPte);
    MiCommitStackPages(PointerPte + 1, StackPages);

    MiTrackCommit(MmCommitKernelStack, (SSIZE_T)StackPages);
    InterlockedExchangeAddSizeT(&MiKernelStackPages, StackPages);

    return MiGetVirtualAddressMappedByPte(PointerPte + StackPtes);
}

VOID
NTAPI
MmDeleteKernelStack(
    _In_ PVOID StackBase,
    _In_ BOOLEAN LargeStack)
{
    PFN_NUMBER Frames[MI_LARGE_STACK_PAGES];
    PFN_NUMBER StackPages, i, Count = 0;
    PMMPTE PointerPte, TopPte;
    PMMPFN Pfn1;
    MMPTE TempPte;
    KIRQL OldIrql;

    ASSERT(BYTE_OFFSET(StackBase) == 0);

    //
    // Keep a few small stacks for the next threads
    //
    if (!LargeStack && (MiDeadStackCount < (LONG)MmMaximumDeadKernelStacks))
    {
        InterlockedIncrement(&MiDeadStackCount);
        InterlockedPushEntrySList(&MmDeadStackSListHead,
                                  (PSLIST_ENTRY)((ULONG_PTR)StackBase - sizeof(SLIST_ENTRY)));
        return;
    }

    StackPages = LargeStack ? MI_LARGE_STACK_PAGES : MI_KERNEL_STACK_PAGES;
    TopPte = MiGetPteAddress(StackBase);
    PointerPte = TopPte - StackPages;

    //
    // Unmap first, flush, then hand the frames back
    //
    for (i = 0; i < StackPages; i++)
    {
        TempPte = PointerPte[i];
        if (!MI_IS_PTE_VALID(TempPte)) continue;
        Frames[Count++] = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
        MI_ERASE_PTE(&PointerPte[i]);
    }

    MiFlushTbRange(MiGetVirtualAddressMappedByPte(PointerPte), StackPages, FALSE);

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        Pfn1 = MI_PFN_ELEMENT(Frames[i]);
        MiReleaseFrame(Pfn1, Frames[i]);
    }
    MiReleasePfnLock(OldIrql);

    MiReleaseSystemPtes(PointerPte - 1, (ULONG)StackPages + 1, SystemPteSpace);

    MiTrackCommit(MmCommitKernelStack, -(SSIZE_T)StackPages);
    InterlockedExchangeAddSizeT(&MiKernelStackPages, (SIZE_T)(-(SSIZE_T)StackPages));
    MiReturnCommitment(StackPages);
    MiReturnResidentAvailable(StackPages);
}

NTSTATUS
NTAPI
MmGrowKernelStackEx(
    _In_ PVOID CurrentStack,
    _In_ ULONG GrowSize)
{
    PKTHREAD Thread = KeGetCurrentThread();
    ULONG_PTR NewLimit, Lowest;

    //
    // Large stacks are fully committed: growing only moves the limit
    //
    if (!Thread->LargeStack) return STATUS_STACK_OVERFLOW;

    Lowest = (ULONG_PTR)Thread->StackBase - KERNEL_LARGE_STACK_SIZE;
    if ((ULONG_PTR)CurrentStack < GrowSize) return STATUS_STACK_OVERFLOW;

    NewLimit = ALIGN_DOWN_BY((ULONG_PTR)CurrentStack - GrowSize, PAGE_SIZE);
    if (NewLimit < Lowest) return STATUS_STACK_OVERFLOW;

    if (NewLimit < Thread->StackLimit) Thread->StackLimit = NewLimit;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmGrowKernelStack(
    _In_ PVOID CurrentStack)
{
    return MmGrowKernelStackEx(CurrentStack, KERNEL_LARGE_STACK_COMMIT);
}

/* PROCESS ADDRESS SPACE CREATION ********************************************/

static
VOID
MiWriteForeignTableEntry(
    _In_ PFN_NUMBER TablePage,
    _In_ ULONG Index,
    _In_ MMPTE Value)
{
    PMMPTE Table;
    KIRQL OldIrql;

    Table = MiMapPageInHyperSpace(PsGetCurrentProcess(), TablePage, &OldIrql);
    Table[Index] = Value;
    MiUnmapPageInHyperSpace(PsGetCurrentProcess(), Table, OldIrql);
}

BOOLEAN
NTAPI
MmCreateProcessAddressSpace(
    _In_ ULONG MinimumWorkingSetSize,
    _In_ PEPROCESS Process,
    _Out_ PULONG_PTR DirectoryTableBase)
{
    PFN_NUMBER Pages[MI_PROCESS_CREATION_PAGES];
    PFN_NUMBER Pml4Page, PdptPage, PdPage, MapPtPage, WslPtPage, WslPage;
    PMMPTE CurrentPxe, NewPml4;
    PMMPFN Pfn1;
    MMPTE TempPte;
    ULONG i;
    KIRQL OldIrql;

    ASSERT(Process->Pcb.DirectoryTableBase[0] == 0);

    if (!MiChargeResidentAvailable(MI_PROCESS_CREATION_PAGES, FALSE)) return FALSE;
    if (!MiChargeCommitment(MI_PROCESS_CREATION_PAGES, NULL))
    {
        MiReturnResidentAvailable(MI_PROCESS_CREATION_PAGES);
        return FALSE;
    }
    MiTrackCommit(MmCommitProcessCreation, MI_PROCESS_CREATION_PAGES);

    Process->NextPageColor = (USHORT)(InterlockedIncrement((PLONG)&MiProcessColorSeed) * 0x9E37);

    KeInitializeGuardedMutex(&Process->AddressCreationLock);
    KeInitializeSpinLock(&Process->HyperSpaceLock);
    RtlZeroMemory(&Process->VadRoot, sizeof(Process->VadRoot));
    Process->VadRoot.BalancedRoot.u1.Parent = &Process->VadRoot.BalancedRoot;
    Process->Vm.WorkingSetExpansionLinks.Flink = NULL;
    Process->Vm.MinimumWorkingSetSize = max(MinimumWorkingSetSize, MI_MINIMUM_WORKING_SET);

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < MI_PROCESS_CREATION_PAGES; i++)
    {
        while (MiEnsureAvailablePageOrWait(NULL, OldIrql))
        {
            NOTHING;
        }
        Pages[i] = MiRemoveZeroPage(MI_GET_NEXT_PROCESS_COLOR(Process));
    }

    Pml4Page = Pages[0];
    PdptPage = Pages[1];
    PdPage = Pages[2];
    MapPtPage = Pages[3];
    WslPtPage = Pages[4];
    WslPage = Pages[5];

    //
    // Top level table: maps itself and is its own parent
    //
    Pfn1 = MI_PFN_ELEMENT(Pml4Page);
    Pfn1->PteAddress = MiGetPxeAddress((PVOID)PTE_BASE);
    MI_MAKE_DEMAND_ZERO_PTE(&Pfn1->OriginalPte, MM_READWRITE);
    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u2.ShareCount = 1;
    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e1.Modified = 1;
    Pfn1->u3.e1.CacheAttribute = MiCached;
    Pfn1->u4.PteFrame = Pml4Page;
    Pfn1->u4.Usage = MiPfnUsagePageTable;

    MiInitializePfnForOtherProcess(PdptPage, MiGetPxeAddress((PVOID)MI_HYPER_SPACE_START), Pml4Page);
    MiInitializePfnForOtherProcess(PdPage, MiGetPpeAddress((PVOID)MI_HYPER_SPACE_START), PdptPage);
    MiInitializePfnForOtherProcess(MapPtPage, MiGetPdeAddress((PVOID)MI_HYPER_SPACE_START), PdPage);
    MiInitializePfnForOtherProcess(WslPtPage, MiGetPdeAddress((PVOID)MI_WORKING_SET_LIST), PdPage);
    MiInitializePfnForOtherProcess(WslPage, MiGetPteAddress((PVOID)MI_WORKING_SET_LIST), WslPtPage);

    for (i = 1; i < MI_PROCESS_CREATION_PAGES; i++)
    {
        MI_PFN_ELEMENT(Pages[i])->u4.Usage = MiPfnUsagePageTable;
    }
    MI_PFN_ELEMENT(WslPage)->u4.Usage = MiPfnUsageWorkingSetList;
    MI_PFN_ELEMENT(PdPage)->UsedPageTableEntries = 2;
    MI_PFN_ELEMENT(PdptPage)->UsedPageTableEntries = 1;
    MI_PFN_ELEMENT(WslPtPage)->UsedPageTableEntries = 1;

    MiReleasePfnLock(OldIrql);

    //
    // Kernel half of the top level table is shared with every address space
    //
    CurrentPxe = MiGetPxeAddress(NULL);
    NewPml4 = MiMapPageInHyperSpace(PsGetCurrentProcess(), Pml4Page, &OldIrql);
    for (i = PXE_PER_PAGE / 2; i < PXE_PER_PAGE; i++)
    {
        NewPml4[i] = CurrentPxe[i];
    }

    MI_MAKE_VALID_PDE(&TempPte, Pml4Page, FALSE);
    TempPte.u.Long |= MiPteNoExecuteMask;
    NewPml4[MI_PXE_SELFMAP_INDEX] = TempPte;

    MI_MAKE_VALID_PDE(&TempPte, PdptPage, FALSE);
    NewPml4[MI_PXE_HYPERSPACE_INDEX] = TempPte;
    MiUnmapPageInHyperSpace(PsGetCurrentProcess(), NewPml4, OldIrql);

    MI_MAKE_VALID_PDE(&TempPte, PdPage, FALSE);
    MiWriteForeignTableEntry(PdptPage, 0, TempPte);

    MI_MAKE_VALID_PDE(&TempPte, MapPtPage, FALSE);
    MiWriteForeignTableEntry(PdPage, 0, TempPte);

    MI_MAKE_VALID_PDE(&TempPte, WslPtPage, FALSE);
    MiWriteForeignTableEntry(PdPage, MI_PDE_WSL_INDEX, TempPte);

    MI_MAKE_VALID_KERNEL_PTE(&TempPte, WslPage, MM_READWRITE);
    MiWriteForeignTableEntry(WslPtPage, 0, TempPte);

    //
    // A child process joins its creator's session
    //
    MiSessionAddProcess(Process);

    Process->WorkingSetPage = WslPage;
    DirectoryTableBase[0] = Pml4Page << PAGE_SHIFT;
    DirectoryTableBase[1] = PdptPage << PAGE_SHIFT;
    return TRUE;
}

CODE_SEG("INIT")
NTSTATUS
NTAPI
MmInitializeHandBuiltProcess(
    _In_ PEPROCESS Process,
    _Out_ PULONG_PTR DirectoryTableBase)
{
    PEPROCESS CurrentProcess = PsGetCurrentProcess();

    //
    // The boot process: shares everything the loader and phase 0 built
    //
    DirectoryTableBase[0] = CurrentProcess->Pcb.DirectoryTableBase[0];
    DirectoryTableBase[1] = CurrentProcess->Pcb.DirectoryTableBase[1];

    KeInitializeGuardedMutex(&Process->AddressCreationLock);
    KeInitializeSpinLock(&Process->HyperSpaceLock);
    Process->VadRoot.BalancedRoot.u1.Parent = &Process->VadRoot.BalancedRoot;

    Process->Vm = CurrentProcess->Vm;
    Process->Vm.WorkingSetExpansionLinks.Flink = NULL;
    Process->Vm.WorkingSetExpansionLinks.Blink = NULL;
    ExInitializePushLock(&Process->Vm.WorkingSetMutex);
    Process->WorkingSetPage = CurrentProcess->WorkingSetPage;
    Process->NextPageColor = CurrentProcess->NextPageColor;
    Process->HasAddressSpace = TRUE;

    return STATUS_SUCCESS;
}

CODE_SEG("INIT")
NTSTATUS
NTAPI
MmInitializeHandBuiltProcess2(
    _In_ PEPROCESS Process)
{
    UNREFERENCED_PARAMETER(Process);
    return STATUS_SUCCESS;
}

//
// KUSER_SHARED_DATA is visible read-only at the same page in every process
//
static
NTSTATUS
MiMapSharedUserData(
    _In_ PEPROCESS Process)
{
    PMMVAD Vad;
    PMMPTE PointerPte;
    MMPTE TempPte;
    PFN_NUMBER PageFrameIndex;
    NTSTATUS Status;

    Vad = MiAllocateVad(FALSE);
    if (!Vad) return STATUS_INSUFFICIENT_RESOURCES;

    Vad->StartingVpn = (ULONG_PTR)MI_SHARED_USER_DATA_VA >> PAGE_SHIFT;
    Vad->EndingVpn = Vad->StartingVpn;
    Vad->u.VadFlags.PrivateMemory = 1;
    Vad->u.VadFlags.VadType = VadDevicePhysicalMemory;
    Vad->u.VadFlags.Protection = MM_READONLY;
    Vad->u.VadFlags.NoChange = 1;

    Status = MiInsertVad(Vad, Process);
    if (!NT_SUCCESS(Status))
    {
        MiFreeVad(Vad);
        return Status;
    }

    MiLockProcessWorkingSet(Process, PsGetCurrentThread());

    Status = MiMakePageTablesExist(MI_SHARED_USER_DATA_VA, Process);
    if (NT_SUCCESS(Status))
    {
        PointerPte = MiGetPteAddress(MI_SHARED_USER_DATA_VA);
        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(MiGetPteAddress((PVOID)KI_USER_SHARED_DATA));

        MI_MAKE_VALID_PTE(&TempPte, PageFrameIndex, MM_READONLY, TRUE);
        MiIncrementPageTableReferences(MI_SHARED_USER_DATA_VA);
        MI_WRITE_VALID_PTE(PointerPte, TempPte);
    }

    MiUnlockProcessWorkingSet(Process, PsGetCurrentThread());
    return Status;
}

NTSTATUS
NTAPI
MmInitializeProcessAddressSpace(
    _In_ PEPROCESS Process,
    _In_opt_ PEPROCESS ProcessClone,
    _In_opt_ PVOID Section,
    _Inout_ PULONG Flags,
    _In_opt_ POBJECT_NAME_INFORMATION *AuditName)
{
    PSECTION SectionObject = (PSECTION)Section;
    LARGE_INTEGER SectionOffset;
    PVOID ImageBase = NULL;
    SIZE_T ViewSize = 0;
    NTSTATUS Status = STATUS_SUCCESS;
    KAPC_STATE ApcState;

    UNREFERENCED_PARAMETER(Flags);

    if (ProcessClone) return STATUS_NOT_IMPLEMENTED;

    KeStackAttachProcess(&Process->Pcb, &ApcState);

    MiInitializeWorkingSetList(Process);
    Process->AddressSpaceInitialized = 2;

    MiLockProcessAddressSpace(Process);
    Status = MiMapSharedUserData(Process);
    MiUnlockProcessAddressSpace(Process);
    if (!NT_SUCCESS(Status)) goto Exit;

    if (SectionObject)
    {
        //
        // Map the executable at its preferred base when it is free
        //
        SectionOffset.QuadPart = 0;
        Status = MmMapViewOfSection(SectionObject,
                                    Process,
                                    &ImageBase,
                                    0,
                                    0,
                                    &SectionOffset,
                                    &ViewSize,
                                    ViewShare,
                                    0,
                                    PAGE_READWRITE);
        if (!NT_SUCCESS(Status) && (Status != STATUS_IMAGE_NOT_AT_BASE)) goto Exit;

        Process->SectionBaseAddress = ImageBase;
        Status = STATUS_SUCCESS;

        {
            PFILE_OBJECT FileObject = MmGetFileObjectForSection(SectionObject);

            //
            // The short image name is the last path component of the file
            //
            if (FileObject && FileObject->FileName.Buffer)
            {
                PWCHAR Start = FileObject->FileName.Buffer;
                PWCHAR End = Start + FileObject->FileName.Length / sizeof(WCHAR);
                PWCHAR Name = End;
                ULONG i;

                while ((Name > Start) && (Name[-1] != OBJ_NAME_PATH_SEPARATOR)) Name--;
                for (i = 0; (i < sizeof(Process->ImageFileName) - 1) && (Name < End); i++, Name++)
                {
                    Process->ImageFileName[i] = (UCHAR)*Name;
                }
                Process->ImageFileName[i] = ANSI_NULL;
            }

            if (FileObject && AuditName)
            {
                Status = SeInitializeProcessAuditName(FileObject, TRUE, AuditName);
                if (!NT_SUCCESS(Status)) Status = STATUS_SUCCESS;
            }
        }
    }

Exit:
    KeUnstackDetachProcess(&ApcState);
    return Status;
}

/* PEB AND TEB ***************************************************************/

NTSTATUS
NTAPI
MiCreatePebOrTeb(
    _In_ PEPROCESS Process,
    _In_ ULONG Size,
    _Out_ PULONG_PTR BaseAddress)
{
    PMMVAD Vad;
    PVOID Base = NULL;
    SIZE_T Pages;
    NTSTATUS Status;

    Size = (ULONG)ROUND_TO_PAGES(Size);
    Pages = Size >> PAGE_SHIFT;

    Vad = MiAllocateVad(FALSE);
    if (!Vad) return STATUS_NO_MEMORY;

    Vad->u.VadFlags.PrivateMemory = 1;
    Vad->u.VadFlags.MemCommit = 1;
    Vad->u.VadFlags.Protection = MM_READWRITE;
    Vad->u.VadFlags.CommitCharge = Pages;

    Status = MiChargeProcessCommitment(Process, Pages, MmCommitTeb);
    if (!NT_SUCCESS(Status))
    {
        MiFreeVad(Vad);
        return Status;
    }

    MiLockProcessAddressSpace(Process);
    Status = MiInsertVadAtAddress(Process, Vad, &Base, Size, 0, PAGE_SIZE, MEM_TOP_DOWN);
    MiUnlockProcessAddressSpace(Process);

    if (!NT_SUCCESS(Status))
    {
        MiReturnProcessCommitment(Process, Pages, MmCommitTeb);
        MiFreeVad(Vad);
        return Status;
    }

    *BaseAddress = (ULONG_PTR)Base;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmCreatePeb(
    _In_ PEPROCESS Process,
    _In_ PINITIAL_PEB InitialPeb,
    _Out_ PPEB *BasePeb)
{
    PPEB Peb = NULL;
    LARGE_INTEGER SectionOffset;
    SIZE_T ViewSize = 0;
    PVOID TableBase = NULL;
    PIMAGE_NT_HEADERS NtHeaders;
    PIMAGE_LOAD_CONFIG_DIRECTORY ImageConfigData;
    ULONG ConfigSize;
    USHORT Characteristics;
    NTSTATUS Status;
    KAPC_STATE ApcState;

    *BasePeb = NULL;
    KeStackAttachProcess(&Process->Pcb, &ApcState);

    SectionOffset.QuadPart = 0;
    Status = MmMapViewOfSection(ExpNlsSectionPointer,
                                Process,
                                &TableBase,
                                0,
                                0,
                                &SectionOffset,
                                &ViewSize,
                                ViewShare,
                                MEM_TOP_DOWN,
                                PAGE_READONLY);
    if (!NT_SUCCESS(Status)) goto Exit;

    Status = MiCreatePebOrTeb(Process, sizeof(PEB), (PULONG_PTR)&Peb);
    if (!NT_SUCCESS(Status)) goto Exit;

    _SEH2_TRY
    {
        RtlZeroMemory(Peb, sizeof(PEB));

        Peb->ImageBaseAddress = Process->SectionBaseAddress;
        Peb->InheritedAddressSpace = InitialPeb->InheritedAddressSpace;
        Peb->Mutant = InitialPeb->Mutant;
        Peb->ImageUsesLargePages = InitialPeb->ImageUsesLargePages;

        Peb->AnsiCodePageData = (PCHAR)TableBase + ExpAnsiCodePageDataOffset;
        Peb->OemCodePageData = (PCHAR)TableBase + ExpOemCodePageDataOffset;
        Peb->UnicodeCaseTableData = (PCHAR)TableBase + ExpUnicodeCaseTableDataOffset;

        Peb->OSMajorVersion = NtMajorVersion;
        Peb->OSMinorVersion = NtMinorVersion;
        Peb->OSBuildNumber = (USHORT)(NtBuildNumber & 0x3FFF);
        Peb->OSPlatformId = VER_PLATFORM_WIN32_NT;
        Peb->OSCSDVersion = (USHORT)CmNtCSDVersion;

        Peb->NumberOfProcessors = KeNumberProcessors;
        Peb->ImageProcessAffinityMask = KeActiveProcessors;
        Peb->BeingDebugged = (BOOLEAN)(Process->DebugPort != NULL);
        Peb->NtGlobalFlag = NtGlobalFlag;
        Peb->HeapSegmentReserve = MmHeapSegmentReserve;
        Peb->HeapSegmentCommit = MmHeapSegmentCommit;
        Peb->HeapDeCommitTotalFreeThreshold = MmHeapDeCommitTotalFreeThreshold;
        Peb->HeapDeCommitFreeBlockThreshold = MmHeapDeCommitFreeBlockThreshold;
        Peb->CriticalSectionTimeout.QuadPart = Int32x32To64(MmCritsectTimeoutSeconds, -10000000);
        Peb->MinimumStackCommit = MmMinimumStackCommitInBytes;
        Peb->MaximumNumberOfHeaps = (PAGE_SIZE - sizeof(PEB)) / sizeof(PVOID);
        Peb->ProcessHeaps = (PVOID *)(Peb + 1);

        if (Process->Session) Peb->SessionId = MmGetSessionId(Process);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status)) goto Exit;

    _SEH2_TRY
    {
        NtHeaders = RtlImageNtHeader(Peb->ImageBaseAddress);
        if (NtHeaders)
        {
            Characteristics = NtHeaders->FileHeader.Characteristics;

            ImageConfigData = RtlImageDirectoryEntryToData(Peb->ImageBaseAddress,
                                                           TRUE,
                                                           IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG,
                                                           &ConfigSize);
            if (ImageConfigData)
            {
                ProbeForRead(ImageConfigData, sizeof(IMAGE_LOAD_CONFIG_DIRECTORY), sizeof(ULONG));
            }

            Peb->ImageSubsystem = NtHeaders->OptionalHeader.Subsystem;
            Peb->ImageSubsystemMajorVersion = NtHeaders->OptionalHeader.MajorSubsystemVersion;
            Peb->ImageSubsystemMinorVersion = NtHeaders->OptionalHeader.MinorSubsystemVersion;

            if (NtHeaders->OptionalHeader.Win32VersionValue)
            {
                Peb->OSMajorVersion = NtHeaders->OptionalHeader.Win32VersionValue & 0xFF;
                Peb->OSMinorVersion = (NtHeaders->OptionalHeader.Win32VersionValue >> 8) & 0xFF;
                Peb->OSBuildNumber = (NtHeaders->OptionalHeader.Win32VersionValue >> 16) & 0x3FFF;
                Peb->OSPlatformId = (NtHeaders->OptionalHeader.Win32VersionValue >> 30) ^ 2;

                if (ImageConfigData && ImageConfigData->CSDVersion)
                {
                    Peb->OSCSDVersion = ImageConfigData->CSDVersion;
                }
            }

            if (ImageConfigData && ImageConfigData->ProcessAffinityMask)
            {
                Peb->ImageProcessAffinityMask = ImageConfigData->ProcessAffinityMask;
            }

            if (Characteristics & IMAGE_FILE_UP_SYSTEM_ONLY)
            {
                Peb->ImageProcessAffinityMask = AFFINITY_MASK(MiRotatingUniprocessorNumber);
                MiRotatingUniprocessorNumber = (MiRotatingUniprocessorNumber + 1) % KeNumberProcessors;
            }
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = STATUS_INVALID_IMAGE_PROTECT;
    }
    _SEH2_END;

    if (NT_SUCCESS(Status)) *BasePeb = Peb;

Exit:
    KeUnstackDetachProcess(&ApcState);
    return Status;
}

NTSTATUS
NTAPI
MmCreateTeb(
    _In_ PEPROCESS Process,
    _In_ PCLIENT_ID ClientId,
    _In_ PINITIAL_TEB InitialTeb,
    _Out_ PTEB *BaseTeb)
{
    PTEB Teb = NULL;
    NTSTATUS Status;
    KAPC_STATE ApcState;

    *BaseTeb = NULL;
    KeStackAttachProcess(&Process->Pcb, &ApcState);

    Status = MiCreatePebOrTeb(Process, sizeof(TEB), (PULONG_PTR)&Teb);
    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            RtlZeroMemory(Teb, sizeof(TEB));

            Teb->NtTib.ExceptionList = NULL;
            Teb->NtTib.Self = (PNT_TIB)Teb;
            Teb->NtTib.Version = 30 << 8;

            Teb->ClientId = *ClientId;
            Teb->RealClientId = *ClientId;
            Teb->ProcessEnvironmentBlock = Process->Peb;
            Teb->CurrentLocale = PsDefaultThreadLocaleId;

            if (!InitialTeb->PreviousStackBase && !InitialTeb->PreviousStackLimit)
            {
                Teb->NtTib.StackBase = InitialTeb->StackBase;
                Teb->NtTib.StackLimit = InitialTeb->StackLimit;
                Teb->DeallocationStack = InitialTeb->AllocatedStackBase;
            }
            else
            {
                Teb->NtTib.StackBase = InitialTeb->PreviousStackBase;
                Teb->NtTib.StackLimit = InitialTeb->PreviousStackLimit;
            }

            Teb->StaticUnicodeString.MaximumLength = sizeof(Teb->StaticUnicodeBuffer);
            Teb->StaticUnicodeString.Buffer = Teb->StaticUnicodeBuffer;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;

        if (NT_SUCCESS(Status)) *BaseTeb = Teb;
    }

    KeUnstackDetachProcess(&ApcState);
    return Status;
}

static
VOID
MiDeletePrivateVad(
    _In_ PEPROCESS Process,
    _In_ PMMVAD Vad)
{
    PETHREAD Thread = PsGetCurrentThread();
    SIZE_T CommitCharge;

    MiRemoveVad(Vad, Process);

    MiLockProcessWorkingSet(Process, Thread);
    MiDeleteVirtualAddresses((ULONG_PTR)MI_VAD_START_VA(Vad), (ULONG_PTR)MI_VAD_END_VA(Vad), Vad);
    MiUnlockProcessWorkingSet(Process, Thread);

    CommitCharge = Vad->u.VadFlags.CommitCharge;
    if (CommitCharge) MiReturnProcessCommitment(Process, CommitCharge, MmCommitPrivate);

    MiFreeVad(Vad);
}

VOID
NTAPI
MmDeleteTeb(
    _In_ PEPROCESS Process,
    _In_ PTEB Teb)
{
    PMMVAD Vad;
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;

    if (Process != PsGetCurrentProcess())
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Attached = TRUE;
    }

    MiLockProcessAddressSpace(Process);

    Vad = MiLocateVad(Process, Teb);
    if (Vad && !Process->VmDeleted &&
        (Vad->StartingVpn == ((ULONG_PTR)Teb >> PAGE_SHIFT)) &&
        Vad->u.VadFlags.PrivateMemory)
    {
        //
        // The TEB VAD charged its pages as TEB commitment
        //
        Vad->u.VadFlags.CommitCharge = 0;
        MiReturnProcessCommitment(Process, MI_VAD_SIZE_IN_PAGES(Vad), MmCommitTeb);
        MiDeletePrivateVad(Process, Vad);
    }

    MiUnlockProcessAddressSpace(Process);

    if (Attached) KeUnstackDetachProcess(&ApcState);
}

/* ADDRESS SPACE TEARDOWN ****************************************************/

//
// Free every page and table of hyperspace beyond the six creation pages.
// Runs in the process at exit, when the working set list is no longer used.
//
static
VOID
MiDeleteHyperSpaceExtras(VOID)
{
    PMMPTE PointerPpe, PointerPde, PointerPte;
    ULONG_PTR Va, PpeVa, PdeVa;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    KIRQL OldIrql;
    ULONG i, j, k;

    PointerPpe = MiGetPpeAddress((PVOID)MI_HYPER_SPACE_START);

    for (i = 0; i < PPE_PER_PAGE; i++)
    {
        if (!MI_IS_PTE_VALID(PointerPpe[i])) continue;
        PpeVa = MI_HYPER_SPACE_START + ((ULONG_PTR)i << PPI_SHIFT);
        PointerPde = MiGetPdeAddress((PVOID)PpeVa);

        for (j = 0; j < PDE_PER_PAGE; j++)
        {
            if (!MI_IS_PTE_VALID(PointerPde[j])) continue;
            PdeVa = PpeVa + ((ULONG_PTR)j << PDI_SHIFT);
            PointerPte = MiGetPteAddress((PVOID)PdeVa);

            //
            // Mapping slots are never PFN references
            //
            if (PdeVa == MI_HYPER_SPACE_START) continue;

            for (k = 0; k < PTE_PER_PAGE; k++)
            {
                Va = PdeVa + ((ULONG_PTR)k << PAGE_SHIFT);
                if (Va == MI_WORKING_SET_LIST) continue;
                if (!MI_IS_PTE_VALID(PointerPte[k])) continue;

                PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPte[k]);
                MI_ERASE_PTE(&PointerPte[k]);
                MiFlushTbEntryLocal((PVOID)Va);

                OldIrql = MiAcquirePfnLock();
                Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
                MiReleaseFrame(Pfn1, PageFrameIndex);
                MiReleasePfnLock(OldIrql);
            }

            //
            // Page tables other than the working set list's own
            //
            if (PdeVa == ALIGN_DOWN_BY(MI_WORKING_SET_LIST, PDE_MAPPED_VA)) continue;

            PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPde[j]);
            MI_ERASE_PTE(&PointerPde[j]);
            MiFlushProcessTb();

            OldIrql = MiAcquirePfnLock();
            MiReleaseFrame(MI_PFN_ELEMENT(PageFrameIndex), PageFrameIndex);
            MiReleasePfnLock(OldIrql);
        }

        if (i == 0) continue;

        PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&PointerPpe[i]);
        MI_ERASE_PTE(&PointerPpe[i]);
        MiFlushProcessTb();

        OldIrql = MiAcquirePfnLock();
        MiReleaseFrame(MI_PFN_ELEMENT(PageFrameIndex), PageFrameIndex);
        MiReleasePfnLock(OldIrql);
    }
}

VOID
NTAPI
MiDeleteAddressSpacePages(
    _In_ PEPROCESS Process)
{
    PETHREAD Thread = PsGetCurrentThread();

    ASSERT(Process == PsGetCurrentProcess());

    //
    // Anything still mapped in user space (accounting leftovers) goes too
    //
    MiLockProcessWorkingSet(Process, Thread);
    MiDeleteVirtualAddresses((ULONG_PTR)MI_LOWEST_USER_ADDRESS,
                             (ULONG_PTR)MmHighestUserAddress,
                             NULL);
    MiUnlockProcessWorkingSet(Process, Thread);

    MiDeleteHyperSpaceExtras();
}

VOID
NTAPI
MmCleanProcessAddressSpace(
    _In_ PEPROCESS Process)
{
    PMMVAD Vad;

    if (Process->VmDeleted || !Process->HasAddressSpace) return;
    if (Process->Pcb.DirectoryTableBase[0] == (MmSystemProcessPageDirectory << PAGE_SHIFT)) return;
    if (!Process->Vm.VmWorkingSetList) return;

    ASSERT(Process == PsGetCurrentProcess());

    MiRemoveWorkingSetFromExpansionList(&Process->Vm);

    MiLockProcessAddressSpace(Process);

    while ((Vad = (PMMVAD)MiGetFirstNode(&Process->VadRoot)))
    {
        if (!Vad->u.VadFlags.PrivateMemory && Vad->ControlArea)
        {
            MiRemoveMappedView(Process, Vad);
        }
        else
        {
            MiDeletePrivateVad(Process, Vad);
        }
    }

    //
    // No new VADs, no more faults
    //
    Process->VmDeleted = 1;

    MiDeleteAddressSpacePages(Process);

    MiUnlockProcessAddressSpace(Process);

    MiSessionRemoveProcess();
}

VOID
NTAPI
MmDeleteProcessAddressSpace(
    _In_ PEPROCESS Process)
{
    PFN_NUMBER Pml4Page, PdptPage, PdPage, MapPtPage, WslPtPage, WslPage;
    PMMPTE Table;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    Pml4Page = (PFN_NUMBER)(Process->Pcb.DirectoryTableBase[0] >> PAGE_SHIFT);
    PdptPage = (PFN_NUMBER)(Process->Pcb.DirectoryTableBase[1] >> PAGE_SHIFT);
    WslPage = Process->WorkingSetPage;

    //
    // Hand-built processes share the boot address space
    //
    if (!Pml4Page || (Pml4Page == MmSystemProcessPageDirectory) || !WslPage) return;

    if (!Process->VmDeleted && Process->Vm.WorkingSetExpansionLinks.Flink)
    {
        MiRemoveWorkingSetFromExpansionList(&Process->Vm);
    }

    Table = MiMapPageInHyperSpace(PsGetCurrentProcess(), PdptPage, &OldIrql);
    PdPage = MI_GET_PAGE_FRAME_FROM_PTE(&Table[0]);
    MiUnmapPageInHyperSpace(PsGetCurrentProcess(), Table, OldIrql);

    Table = MiMapPageInHyperSpace(PsGetCurrentProcess(), PdPage, &OldIrql);
    MapPtPage = MI_GET_PAGE_FRAME_FROM_PTE(&Table[0]);
    WslPtPage = MI_GET_PAGE_FRAME_FROM_PTE(&Table[MI_PDE_WSL_INDEX]);
    MiUnmapPageInHyperSpace(PsGetCurrentProcess(), Table, OldIrql);

    //
    // Children before parents: each release drops the parent's share
    //
    OldIrql = MiAcquirePfnLock();

    Pfn1 = MI_PFN_ELEMENT(WslPage);
    MiReleaseFrame(Pfn1, WslPage);
    MiReleaseFrame(MI_PFN_ELEMENT(WslPtPage), WslPtPage);
    MiReleaseFrame(MI_PFN_ELEMENT(MapPtPage), MapPtPage);
    MiReleaseFrame(MI_PFN_ELEMENT(PdPage), PdPage);
    MiReleaseFrame(MI_PFN_ELEMENT(PdptPage), PdptPage);
    MiReleaseFrame(MI_PFN_ELEMENT(Pml4Page), Pml4Page);

    MiReleasePfnLock(OldIrql);

    Process->WorkingSetPage = 0;
    Process->Pcb.DirectoryTableBase[0] = 0;
    Process->Pcb.DirectoryTableBase[1] = 0;

    MiTrackCommit(MmCommitProcessCreation, -(SSIZE_T)MI_PROCESS_CREATION_PAGES);
    MiReturnCommitment(MI_PROCESS_CREATION_PAGES);
    MiReturnResidentAvailable(MI_PROCESS_CREATION_PAGES);
}

/* PROCESS SETTINGS **********************************************************/

NTSTATUS
NTAPI
MmSetMemoryPriorityProcess(
    _In_ PEPROCESS Process,
    _In_ UCHAR MemoryPriority)
{
    if ((MmSystemSize == MmSmallSystem) &&
        (MmNumberOfPhysicalPages < ((15 * _1MB) >> PAGE_SHIFT)))
    {
        MemoryPriority = MEMORY_PRIORITY_BACKGROUND;
    }

    Process->Vm.Flags.MemoryPriority = MemoryPriority;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmGetExecuteOptions(
    _Out_ PULONG ExecuteOptions)
{
    PKPROCESS CurrentProcess = &PsGetCurrentProcess()->Pcb;

    *ExecuteOptions = 0;
    if (CurrentProcess->Flags.ExecuteDisable) *ExecuteOptions |= MEM_EXECUTE_OPTION_DISABLE;
    if (CurrentProcess->Flags.ExecuteEnable) *ExecuteOptions |= MEM_EXECUTE_OPTION_ENABLE;
    if (CurrentProcess->Flags.DisableThunkEmulation) *ExecuteOptions |= MEM_EXECUTE_OPTION_DISABLE_THUNK_EMULATION;
    if (CurrentProcess->Flags.Permanent) *ExecuteOptions |= MEM_EXECUTE_OPTION_PERMANENT;
    if (CurrentProcess->Flags.ExecuteDispatchEnable) *ExecuteOptions |= MEM_EXECUTE_OPTION_EXECUTE_DISPATCH_ENABLE;
    if (CurrentProcess->Flags.ImageDispatchEnable) *ExecuteOptions |= MEM_EXECUTE_OPTION_IMAGE_DISPATCH_ENABLE;

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmSetExecuteOptions(
    _In_ ULONG ExecuteOptions)
{
    PKPROCESS CurrentProcess = &PsGetCurrentProcess()->Pcb;
    KLOCK_QUEUE_HANDLE ProcessLock;
    NTSTATUS Status = STATUS_ACCESS_DENIED;

    if (ExecuteOptions & ~MEM_EXECUTE_OPTION_VALID_FLAGS) return STATUS_INVALID_PARAMETER;

    KiAcquireProcessLockRaiseToSynch(CurrentProcess, &ProcessLock);

    if (!CurrentProcess->Flags.Permanent)
    {
        CurrentProcess->Flags.ExecuteDisable = !!(ExecuteOptions & MEM_EXECUTE_OPTION_DISABLE);
        if (ExecuteOptions & MEM_EXECUTE_OPTION_ENABLE) CurrentProcess->Flags.ExecuteEnable = TRUE;
        if (ExecuteOptions & MEM_EXECUTE_OPTION_DISABLE_THUNK_EMULATION) CurrentProcess->Flags.DisableThunkEmulation = TRUE;
        if (ExecuteOptions & MEM_EXECUTE_OPTION_PERMANENT) CurrentProcess->Flags.Permanent = TRUE;
        if (ExecuteOptions & MEM_EXECUTE_OPTION_EXECUTE_DISPATCH_ENABLE) CurrentProcess->Flags.ExecuteDispatchEnable = TRUE;
        if (ExecuteOptions & MEM_EXECUTE_OPTION_IMAGE_DISPATCH_ENABLE) CurrentProcess->Flags.ImageDispatchEnable = TRUE;

        if (CurrentProcess->Flags.ExecuteEnable)
        {
            CurrentProcess->Flags.ExecuteDispatchEnable = TRUE;
            CurrentProcess->Flags.ImageDispatchEnable = TRUE;
        }

        Status = STATUS_SUCCESS;
    }

    KiReleaseProcessLock(&ProcessLock);
    return Status;
}

/* EOF */
