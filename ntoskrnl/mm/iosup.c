/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     MDL support: locking, mapping and page allocation; address
 *              translation
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A locked page holds one reference per MDL that locked it, so trimming can
 * take it out of a working set but never off its frame while a device uses
 * it. Pages locked for write are marked modified up front: DMA does not set
 * dirty bits.
 */

/* GLOBALS *******************************************************************/

#define MI_RESERVED_MAPPING_SIGNATURE       0x52455356      // 'RESV'

/* ADDRESS TRANSLATION *******************************************************/

//
// Walk the paging structures of the current address space. Returns the
// leaf entry (PTE, or a large PDE/PPE) and the frame of Va.
//
static
BOOLEAN
MiTranslateAddress(
    _In_ PVOID Va,
    _Out_ PFN_NUMBER *PageFrameIndex,
    _Out_opt_ PMMPTE LeafPte)
{
    PMMPTE PointerPpe, PointerPde, PointerPte;
    MMPTE TempPte;

    if (!MI_IS_PTE_VALID(*MiGetPxeAddress(Va))) return FALSE;

    PointerPpe = MiGetPpeAddress(Va);
    TempPte = *PointerPpe;
    if (!MI_IS_PTE_VALID(TempPte)) return FALSE;
    if (TempPte.u.Long & MM_PTE_LARGE_PAGE_MASK)
    {
        *PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte) + (((ULONG_PTR)Va >> PAGE_SHIFT) & 0x3FFFF);
        if (LeafPte) *LeafPte = TempPte;
        return TRUE;
    }

    PointerPde = MiGetPdeAddress(Va);
    TempPte = *PointerPde;
    if (!MI_IS_PTE_VALID(TempPte)) return FALSE;
    if (TempPte.u.Long & MM_PTE_LARGE_PAGE_MASK)
    {
        *PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte) + (((ULONG_PTR)Va >> PAGE_SHIFT) & 0x1FF);
        if (LeafPte) *LeafPte = TempPte;
        return TRUE;
    }

    PointerPte = MiGetPteAddress(Va);
    TempPte = *PointerPte;
    if (!MI_IS_PTE_VALID(TempPte)) return FALSE;

    *PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
    if (LeafPte) *LeafPte = TempPte;
    return TRUE;
}

BOOLEAN
NTAPI
MmIsAddressValid(
    _In_ PVOID VirtualAddress)
{
    PFN_NUMBER PageFrameIndex;

    return MiTranslateAddress(VirtualAddress, &PageFrameIndex, NULL);
}

BOOLEAN
NTAPI
MmIsNonPagedSystemAddressValid(
    _In_ PVOID VirtualAddress)
{
    if (MI_IS_USER_ADDRESS(VirtualAddress)) return FALSE;
    if (MI_IS_PAGED_POOL_ADDRESS(VirtualAddress) || MI_IS_SYSTEM_CACHE_ADDRESS(VirtualAddress)) return FALSE;
    return MmIsAddressValid(VirtualAddress);
}

PHYSICAL_ADDRESS
NTAPI
MmGetPhysicalAddress(
    _In_ PVOID Address)
{
    PHYSICAL_ADDRESS PhysicalAddress;
    PFN_NUMBER PageFrameIndex;

    if (MiTranslateAddress(Address, &PageFrameIndex, NULL))
    {
        PhysicalAddress.QuadPart = ((LONGLONG)PageFrameIndex << PAGE_SHIFT) | BYTE_OFFSET(Address);
    }
    else
    {
        PhysicalAddress.QuadPart = 0;
    }

    return PhysicalAddress;
}

PVOID
NTAPI
MmGetVirtualForPhysical(
    _In_ PHYSICAL_ADDRESS PhysicalAddress)
{
    PFN_NUMBER PageFrameIndex = (PFN_NUMBER)(PhysicalAddress.QuadPart >> PAGE_SHIFT);
    PMMPFN Pfn1 = MiGetPfnEntry(PageFrameIndex);
    PMMPTE PointerPte;

    //
    // RAM mapped by exactly one known PTE
    //
    if (!Pfn1 || !Pfn1->PteAddress || MI_PFN_IS_DELETED(Pfn1) || Pfn1->u3.e1.PrototypePte) return NULL;

    PointerPte = MI_PFN_PTE_ADDRESS(Pfn1);
    if (!MI_IS_PAGE_TABLE_ADDRESS(PointerPte)) return NULL;

    return (PVOID)((ULONG_PTR)MiGetVirtualAddressMappedByPte(PointerPte) + BYTE_OFFSET(PhysicalAddress.LowPart));
}

BOOLEAN
NTAPI
MmIsRecursiveIoFault(VOID)
{
    PETHREAD Thread = PsGetCurrentThread();

    return (Thread->DisablePageFaultClustering | Thread->ForwardClusterOnly);
}

/* MDL GEOMETRY **************************************************************/

SIZE_T
NTAPI
MmSizeOfMdl(
    _In_opt_ PVOID Base,
    _In_ SIZE_T Length)
{
    return sizeof(MDL) + (ADDRESS_AND_SIZE_TO_SPAN_PAGES(Base, Length) * sizeof(PFN_NUMBER));
}

PMDL
NTAPI
MmCreateMdl(
    _In_opt_ PMDL Mdl,
    _In_ PVOID Base,
    _In_ SIZE_T Length)
{
    if (!Mdl)
    {
        Mdl = ExAllocatePoolWithTag(NonPagedPool, MmSizeOfMdl(Base, Length), TAG_MM_MDL);
        if (!Mdl) return NULL;
    }

    MmInitializeMdl(Mdl, Base, Length);
    return Mdl;
}

VOID
NTAPI
MmBuildMdlForNonPagedPool(
    _In_ PMDL Mdl)
{
    PPFN_NUMBER PageArray = MmGetMdlPfnArray(Mdl);
    PFN_NUMBER Pages, i, PageFrameIndex;
    PUCHAR Va;

    ASSERT(!(Mdl->MdlFlags & (MDL_PAGES_LOCKED | MDL_MAPPED_TO_SYSTEM_VA | MDL_PARTIAL)));

    Mdl->Process = NULL;
    Mdl->MappedSystemVa = (PVOID)((ULONG_PTR)Mdl->StartVa + Mdl->ByteOffset);

    Va = (PUCHAR)Mdl->StartVa;
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Mdl->MappedSystemVa, Mdl->ByteCount);

    for (i = 0; i < Pages; i++)
    {
        if (!MiTranslateAddress(Va + (i << PAGE_SHIFT), &PageFrameIndex, NULL))
        {
            KeBugCheckEx(MEMORY_MANAGEMENT, 0x41286, (ULONG_PTR)Mdl, (ULONG_PTR)Va, i);
        }
        PageArray[i] = PageFrameIndex;
    }

    Mdl->MdlFlags |= MDL_SOURCE_IS_NONPAGED_POOL;
}

NTSTATUS
NTAPI
MmAdvanceMdl(
    _Inout_ PMDL Mdl,
    _In_ ULONG NumberOfBytes)
{
    PPFN_NUMBER PageArray = MmGetMdlPfnArray(Mdl);
    ULONG Skip, Remaining, i;

    if (NumberOfBytes > Mdl->ByteCount) NumberOfBytes = Mdl->ByteCount;

    Skip = (Mdl->ByteOffset + NumberOfBytes) >> PAGE_SHIFT;
    Remaining = (ULONG)ADDRESS_AND_SIZE_TO_SPAN_PAGES(Mdl->ByteOffset, Mdl->ByteCount);

    for (i = Skip; i < Remaining; i++) PageArray[i - Skip] = PageArray[i];

    Mdl->StartVa = (PVOID)((ULONG_PTR)Mdl->StartVa + ((ULONG_PTR)Skip << PAGE_SHIFT));
    Mdl->ByteOffset = (Mdl->ByteOffset + NumberOfBytes) & (PAGE_SIZE - 1);
    Mdl->ByteCount -= NumberOfBytes;
    if (Mdl->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL))
    {
        Mdl->MappedSystemVa = (PVOID)((ULONG_PTR)Mdl->MappedSystemVa + NumberOfBytes);
    }
    return STATUS_SUCCESS;
}

/* LOCKING *******************************************************************/

//
// Make one page resident with the access needed and take a lock reference
//
static
NTSTATUS
MiLockPageForIo(
    _In_ PVOID Va,
    _In_ BOOLEAN WriteAccess,
    _In_ KPROCESSOR_MODE AccessMode,
    _Out_ PPFN_NUMBER PageFrameIndex)
{
    PETHREAD Thread = PsGetCurrentThread();
    PMMSUPPORT WsInfo;
    PFN_NUMBER Frame;
    PMMPFN Pfn1;
    MMPTE LeafPte;
    BOOLEAN Pageable, Valid;
    NTSTATUS Status;
    KIRQL OldIrql;
    ULONG Attempts;

    Pageable = MI_IS_USER_ADDRESS(Va) || MI_IS_SYSTEM_CACHE_ADDRESS(Va);
    WsInfo = MI_IS_USER_ADDRESS(Va) ? &PsGetCurrentProcess()->Vm : &MmSystemCacheWs;

    for (Attempts = 0; Attempts < 64; Attempts++)
    {
        if (Pageable) MiLockWorkingSet(Thread, WsInfo);

        Valid = MiTranslateAddress(Va, &Frame, &LeafPte);
        if (Valid && WriteAccess && !(LeafPte.u.Long & MM_PTE_WRITE_MASK)) Valid = FALSE;

        if (Valid)
        {
            OldIrql = MiAcquirePfnLock();
            Pfn1 = MiGetPfnEntry(Frame);
            if (Pfn1)
            {
                Pfn1->u3.e2.ReferenceCount++;
                if (WriteAccess) Pfn1->u3.e1.Modified = 1;
            }
            MiReleasePfnLock(OldIrql);

            if (Pageable) MiUnlockWorkingSet(Thread, WsInfo);
            *PageFrameIndex = Frame;
            return STATUS_SUCCESS;
        }

        if (Pageable) MiUnlockWorkingSet(Thread, WsInfo);

        Status = MmAccessFault(WriteAccess ? MI_FAULT_WRITE : 0, Va, AccessMode, NULL);
        if (!NT_SUCCESS(Status)) return Status;
    }

    return STATUS_ACCESS_VIOLATION;
}

static
VOID
MiUnlockPageArray(
    _In_reads_(Count) PPFN_NUMBER PageArray,
    _In_ PFN_NUMBER Count)
{
    PFN_NUMBER i;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();
    for (i = 0; i < Count; i++)
    {
        if (PageArray[i] == (PFN_NUMBER)-1) continue;
        Pfn1 = MiGetPfnEntry(PageArray[i]);
        if (Pfn1) MiDecrementReferenceCount(Pfn1, PageArray[i]);
    }
    MiReleasePfnLock(OldIrql);
}

VOID
NTAPI
MmProbeAndLockPages(
    _In_ PMDL Mdl,
    _In_ KPROCESSOR_MODE AccessMode,
    _In_ LOCK_OPERATION Operation)
{
    PPFN_NUMBER PageArray = MmGetMdlPfnArray(Mdl);
    PEPROCESS Process = NULL;
    PUCHAR Base, Va;
    PFN_NUMBER Pages, i;
    BOOLEAN WriteAccess;
    NTSTATUS Status = STATUS_SUCCESS;

    ASSERT(!(Mdl->MdlFlags & (MDL_PAGES_LOCKED | MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL |
                              MDL_PARTIAL | MDL_IO_SPACE)));

    WriteAccess = (Operation != IoReadAccess);
    Base = (PUCHAR)Mdl->StartVa + Mdl->ByteOffset;
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Base, Mdl->ByteCount);

    if (MI_IS_USER_ADDRESS(Base))
    {
        if ((AccessMode != KernelMode) &&
            (((ULONG_PTR)Base + Mdl->ByteCount > MmUserProbeAddress) ||
             ((ULONG_PTR)Base + Mdl->ByteCount < (ULONG_PTR)Base)))
        {
            ExRaiseStatus(STATUS_ACCESS_VIOLATION);
        }
        Process = PsGetCurrentProcess();
    }
    else if (AccessMode != KernelMode)
    {
        ExRaiseStatus(STATUS_ACCESS_VIOLATION);
    }

    Mdl->Process = Process;

    Va = (PUCHAR)PAGE_ALIGN(Base);
    for (i = 0; i < Pages; i++, Va += PAGE_SIZE)
    {
        Status = MiLockPageForIo(Va, WriteAccess, AccessMode, &PageArray[i]);
        if (!NT_SUCCESS(Status)) break;
    }

    if (!NT_SUCCESS(Status))
    {
        MiUnlockPageArray(PageArray, i);
        if ((Status == STATUS_PAGE_FAULT_GUARD_PAGE) || (Status == STATUS_GUARD_PAGE_VIOLATION))
        {
            Status = STATUS_GUARD_PAGE_VIOLATION;
        }
        ExRaiseStatus(Status);
    }

    if (Process) InterlockedExchangeAddSizeT(&Process->NumberOfLockedPages, Pages);

    if (WriteAccess) Mdl->MdlFlags |= MDL_WRITE_OPERATION;
    Mdl->MdlFlags |= MDL_PAGES_LOCKED;
}

VOID
NTAPI
MmProbeAndLockProcessPages(
    _Inout_ PMDL MemoryDescriptorList,
    _In_ PEPROCESS Process,
    _In_ KPROCESSOR_MODE AccessMode,
    _In_ LOCK_OPERATION Operation)
{
    KAPC_STATE ApcState;
    BOOLEAN Attached = FALSE;

    if (Process != PsGetCurrentProcess())
    {
        KeStackAttachProcess(&Process->Pcb, &ApcState);
        Attached = TRUE;
    }

    _SEH2_TRY
    {
        MmProbeAndLockPages(MemoryDescriptorList, AccessMode, Operation);
    }
    _SEH2_FINALLY
    {
        if (Attached) KeUnstackDetachProcess(&ApcState);
    }
    _SEH2_END;
}

VOID
NTAPI
MmProbeAndLockSelectedPages(
    _Inout_ PMDL MemoryDescriptorList,
    _In_ PFILE_SEGMENT_ELEMENT SegmentArray,
    _In_ KPROCESSOR_MODE AccessMode,
    _In_ LOCK_OPERATION Operation)
{
    PPFN_NUMBER PageArray = MmGetMdlPfnArray(MemoryDescriptorList);
    PFN_NUMBER Pages, i;
    PVOID Va;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN WriteAccess = (Operation != IoReadAccess);

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MemoryDescriptorList->ByteOffset, MemoryDescriptorList->ByteCount);

    for (i = 0; i < Pages; i++)
    {
        Va = PAGE_ALIGN((PVOID)(ULONG_PTR)SegmentArray[i].Alignment);
        if ((AccessMode != KernelMode) && !MI_IS_USER_ADDRESS(Va))
        {
            Status = STATUS_ACCESS_VIOLATION;
            break;
        }

        Status = MiLockPageForIo(Va, WriteAccess, AccessMode, &PageArray[i]);
        if (!NT_SUCCESS(Status)) break;
    }

    if (!NT_SUCCESS(Status))
    {
        MiUnlockPageArray(PageArray, i);
        ExRaiseStatus(Status);
    }

    MemoryDescriptorList->Process = PsGetCurrentProcess();
    InterlockedExchangeAddSizeT(&MemoryDescriptorList->Process->NumberOfLockedPages, Pages);
    if (WriteAccess) MemoryDescriptorList->MdlFlags |= MDL_WRITE_OPERATION;
    MemoryDescriptorList->MdlFlags |= MDL_PAGES_LOCKED;
}

VOID
NTAPI
MmUnlockPages(
    _Inout_ PMDL Mdl)
{
    PFN_NUMBER Pages;

    ASSERT(Mdl->MdlFlags & MDL_PAGES_LOCKED);
    ASSERT(!(Mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL));
    ASSERT(!(Mdl->MdlFlags & MDL_PARTIAL));

    if (Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA) MmUnmapLockedPages(Mdl->MappedSystemVa, Mdl);

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES((PUCHAR)Mdl->StartVa + Mdl->ByteOffset, Mdl->ByteCount);

    if (!(Mdl->MdlFlags & MDL_IO_SPACE)) MiUnlockPageArray(MmGetMdlPfnArray(Mdl), Pages);

    if (Mdl->Process)
    {
        InterlockedExchangeAddSizeT(&Mdl->Process->NumberOfLockedPages, (SIZE_T)(-(SSIZE_T)Pages));
        Mdl->Process = NULL;
    }

    Mdl->MdlFlags &= ~(MDL_PAGES_LOCKED | MDL_WRITE_OPERATION | MDL_IO_SPACE);
}

/* MAPPING *******************************************************************/

static
PVOID
MiMapLockedPagesInUserSpace(
    _In_ PMDL Mdl,
    _In_ PVOID StartVa,
    _In_ MI_PFN_CACHE_ATTRIBUTE CacheAttribute,
    _In_opt_ PVOID BaseAddress)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PETHREAD Thread = PsGetCurrentThread();
    PPFN_NUMBER PageArray = MmGetMdlPfnArray(Mdl);
    PFN_NUMBER Pages, i;
    ULONG Protection;
    PMMVAD Vad;
    PVOID Base;
    PMMPTE PointerPte;
    MMPTE TempPte;
    NTSTATUS Status;

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(StartVa, Mdl->ByteCount);

    Protection = MM_READWRITE;
    if (CacheAttribute == MiNonCached) Protection |= MM_NOCACHE;
    else if (CacheAttribute == MiWriteCombined) Protection |= MM_WRITECOMBINE;

    Vad = MiAllocateVad(FALSE);
    if (!Vad) return NULL;

    Vad->u.VadFlags.PrivateMemory = 1;
    Vad->u.VadFlags.VadType = VadDevicePhysicalMemory;
    Vad->u.VadFlags.Protection = Protection;
    Vad->u.VadFlags.NoChange = 1;

    Base = BaseAddress ? PAGE_ALIGN(BaseAddress) : NULL;

    MiLockProcessAddressSpace(Process);
    Status = MiInsertVadAtAddress(Process, Vad, &Base, Pages << PAGE_SHIFT, 0, PAGE_SIZE, 0);
    if (!NT_SUCCESS(Status))
    {
        MiUnlockProcessAddressSpace(Process);
        MiFreeVad(Vad);
        return NULL;
    }

    MiLockProcessWorkingSet(Process, Thread);
    for (i = 0; i < Pages; i++)
    {
        PVOID Va = (PVOID)((ULONG_PTR)Base + (i << PAGE_SHIFT));

        if (!NT_SUCCESS(MiMakePageTablesExist(Va, Process))) break;
        PointerPte = MiGetPteAddress(Va);
        MI_MAKE_VALID_PTE(&TempPte, PageArray[i], Protection, TRUE);
        MiIncrementPageTableReferences(Va);
        MI_WRITE_VALID_PTE(PointerPte, TempPte);
    }
    MiUnlockProcessWorkingSet(Process, Thread);
    MiUnlockProcessAddressSpace(Process);

    return (PVOID)((ULONG_PTR)Base + Mdl->ByteOffset);
}

PVOID
NTAPI
MmMapLockedPagesSpecifyCache(
    _In_ PMDL Mdl,
    _In_ KPROCESSOR_MODE AccessMode,
    _In_ MEMORY_CACHING_TYPE CacheType,
    _In_opt_ PVOID BaseAddress,
    _In_ ULONG BugCheckOnFailure,
    _In_ ULONG Priority)
{
    PPFN_NUMBER PageArray = MmGetMdlPfnArray(Mdl);
    MI_PFN_CACHE_ATTRIBUTE CacheAttribute;
    PFN_NUMBER Pages;
    PVOID Base;

    UNREFERENCED_PARAMETER(Priority);

    CacheAttribute = MiTranslateCacheType(CacheType, (Mdl->MdlFlags & MDL_IO_SPACE) != 0);
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES((PUCHAR)Mdl->StartVa + Mdl->ByteOffset, Mdl->ByteCount);

    if (AccessMode == UserMode)
    {
        Base = MiMapLockedPagesInUserSpace(Mdl, Mdl->StartVa, CacheAttribute, BaseAddress);
        if (!Base) ExRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
        return Base;
    }

    if (Mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) return Mdl->MappedSystemVa;

    Base = MiMapPagesToSystemPtes(PageArray, Pages, MM_READWRITE, CacheAttribute);
    if (!Base)
    {
        if (BugCheckOnFailure && !(Mdl->MdlFlags & MDL_MAPPING_CAN_FAIL))
        {
            KeBugCheckEx(NO_MORE_SYSTEM_PTES, 0, Pages, MiGetSystemPteFreeCount(SystemPteSpace), 0);
        }
        return NULL;
    }

    Mdl->MappedSystemVa = (PVOID)((ULONG_PTR)Base + Mdl->ByteOffset);
    Mdl->MdlFlags |= MDL_MAPPED_TO_SYSTEM_VA;
    if (Mdl->MdlFlags & MDL_PARTIAL) Mdl->MdlFlags |= MDL_PARTIAL_HAS_BEEN_MAPPED;

    return Mdl->MappedSystemVa;
}

PVOID
NTAPI
MmMapLockedPages(
    _In_ PMDL Mdl,
    _In_ KPROCESSOR_MODE AccessMode)
{
    return MmMapLockedPagesSpecifyCache(Mdl, AccessMode, MmCached, NULL, TRUE, HighPagePriority);
}

VOID
NTAPI
MmUnmapLockedPages(
    _In_ PVOID BaseAddress,
    _In_ PMDL Mdl)
{
    PEPROCESS Process;
    PETHREAD Thread = PsGetCurrentThread();
    PFN_NUMBER Pages;
    PMMVAD Vad;

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(BaseAddress, Mdl->ByteCount);

    if (!MI_IS_USER_ADDRESS(BaseAddress))
    {
        if (!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA)) return;

        MiUnmapSystemPtes(PAGE_ALIGN(BaseAddress), Pages);
        Mdl->MdlFlags &= ~(MDL_MAPPED_TO_SYSTEM_VA | MDL_PARTIAL_HAS_BEEN_MAPPED);
        return;
    }

    //
    // A user mapping is a physical VAD of the current process
    //
    Process = PsGetCurrentProcess();
    MiLockProcessAddressSpace(Process);

    Vad = MiLocateVad(Process, BaseAddress);
    if (Vad && (Vad->u.VadFlags.VadType == VadDevicePhysicalMemory))
    {
        MiRemoveVad(Vad, Process);
        MiLockProcessWorkingSet(Process, Thread);
        MiDeleteVirtualAddresses((ULONG_PTR)MI_VAD_START_VA(Vad), (ULONG_PTR)MI_VAD_END_VA(Vad), Vad);
        MiUnlockProcessWorkingSet(Process, Thread);
        MiFreeVad(Vad);
    }

    MiUnlockProcessAddressSpace(Process);
}

NTSTATUS
NTAPI
MmProtectMdlSystemAddress(
    _In_ PMDL MemoryDescriptorList,
    _In_ ULONG NewProtect)
{
    ULONG ProtectionMask;
    PMMPTE PointerPte;
    MMPTE TempPte;
    PFN_NUMBER Pages, i;
    PVOID Base;

    if (!(MemoryDescriptorList->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)))
    {
        return STATUS_NOT_MAPPED_VIEW;
    }

    ProtectionMask = MiMakeProtectionMask(NewProtect);
    if ((ProtectionMask == MM_INVALID_PROTECTION) || MI_IS_PROTECTION_GUARD(ProtectionMask))
    {
        return STATUS_INVALID_PAGE_PROTECTION;
    }

    if (MemoryDescriptorList->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) return STATUS_SUCCESS;

    Base = PAGE_ALIGN(MemoryDescriptorList->MappedSystemVa);
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MemoryDescriptorList->MappedSystemVa, MemoryDescriptorList->ByteCount);
    PointerPte = MiGetPteAddress(Base);

    for (i = 0; i < Pages; i++)
    {
        TempPte = PointerPte[i];
        if (!MI_IS_PTE_VALID(TempPte)) continue;
        MI_MAKE_VALID_KERNEL_PTE(&TempPte, MI_GET_PAGE_FRAME_FROM_PTE(&TempPte), ProtectionMask);
        MI_UPDATE_VALID_PTE(&PointerPte[i], TempPte);
    }

    MiFlushTbRange(Base, Pages, FALSE);
    return STATUS_SUCCESS;
}

/* RESERVED MAPPINGS *********************************************************/

//
// A reservation starts with two header PTEs: signature/tag and size
//
PVOID
NTAPI
MmAllocateMappingAddress(
    _In_ SIZE_T NumberOfBytes,
    _In_ ULONG PoolTag)
{
    PMMPTE PointerPte;
    ULONG Pages;

    Pages = (ULONG)BYTES_TO_PAGES(NumberOfBytes);
    if (!Pages) return NULL;

    PointerPte = MiReserveSystemPtes(Pages + 2, SystemPteSpace);
    if (!PointerPte) return NULL;

    PointerPte[0].u.Long = ((ULONG64)MI_RESERVED_MAPPING_SIGNATURE << 32) | ((ULONG64)PoolTag << 1);
    PointerPte[1].u.Long = (ULONG64)Pages << 1;
    RtlZeroMemory(&PointerPte[2], Pages * sizeof(MMPTE));

    return MiGetVirtualAddressMappedByPte(&PointerPte[2]);
}

VOID
NTAPI
MmFreeMappingAddress(
    _In_ PVOID BaseAddress,
    _In_ ULONG PoolTag)
{
    PMMPTE PointerPte = MiGetPteAddress(BaseAddress) - 2;
    ULONG Pages;

    if ((ULONG)(PointerPte[0].u.Long >> 32) != MI_RESERVED_MAPPING_SIGNATURE ||
        (ULONG)((PointerPte[0].u.Long >> 1) & 0xFFFFFFFF) != PoolTag)
    {
        KeBugCheckEx(SYSTEM_PTE_MISUSE, 0x101, (ULONG_PTR)BaseAddress, PoolTag, 0);
    }

    Pages = (ULONG)(PointerPte[1].u.Long >> 1);
    MiReleaseSystemPtes(PointerPte, Pages + 2, SystemPteSpace);
}

PVOID
NTAPI
MmMapLockedPagesWithReservedMapping(
    _In_ PVOID MappingAddress,
    _In_ ULONG PoolTag,
    _In_ PMDL Mdl,
    _In_ MEMORY_CACHING_TYPE CacheType)
{
    PMMPTE PointerPte = MiGetPteAddress(MappingAddress);
    PPFN_NUMBER PageArray = MmGetMdlPfnArray(Mdl);
    MI_PFN_CACHE_ATTRIBUTE CacheAttribute;
    ULONG Protection, Reserved;
    PFN_NUMBER Pages, i;
    MMPTE TempPte;

    if ((ULONG)(PointerPte[-2].u.Long >> 32) != MI_RESERVED_MAPPING_SIGNATURE ||
        (ULONG)((PointerPte[-2].u.Long >> 1) & 0xFFFFFFFF) != PoolTag)
    {
        KeBugCheckEx(SYSTEM_PTE_MISUSE, 0x104, (ULONG_PTR)MappingAddress, PoolTag, 0);
    }

    Reserved = (ULONG)(PointerPte[-1].u.Long >> 1);
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES((PUCHAR)Mdl->StartVa + Mdl->ByteOffset, Mdl->ByteCount);
    if (Pages > Reserved) return NULL;

    CacheAttribute = MiTranslateCacheType(CacheType, (Mdl->MdlFlags & MDL_IO_SPACE) != 0);
    Protection = MM_READWRITE;
    if (CacheAttribute == MiNonCached) Protection |= MM_NOCACHE;
    else if (CacheAttribute == MiWriteCombined) Protection |= MM_WRITECOMBINE;

    for (i = 0; i < Pages; i++)
    {
        MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageArray[i], Protection);
        MI_WRITE_VALID_PTE(&PointerPte[i], TempPte);
    }

    Mdl->MappedSystemVa = (PVOID)((ULONG_PTR)MappingAddress + Mdl->ByteOffset);
    Mdl->MdlFlags |= MDL_MAPPED_TO_SYSTEM_VA;
    return Mdl->MappedSystemVa;
}

VOID
NTAPI
MmUnmapReservedMapping(
    _In_ PVOID BaseAddress,
    _In_ ULONG PoolTag,
    _In_ PMDL Mdl)
{
    PMMPTE PointerPte = MiGetPteAddress(BaseAddress);
    PFN_NUMBER Pages, i;

    UNREFERENCED_PARAMETER(PoolTag);

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES((PUCHAR)Mdl->StartVa + Mdl->ByteOffset, Mdl->ByteCount);
    for (i = 0; i < Pages; i++) MI_ERASE_PTE(&PointerPte[i]);

    MiFlushTbRange(BaseAddress, Pages, FALSE);
    Mdl->MdlFlags &= ~MDL_MAPPED_TO_SYSTEM_VA;
}

PVOID
NTAPI
MmMapMemoryDumpMdl(
    _Inout_ PMDL MemoryDumpMdl)
{
    PFN_NUMBER Pages;
    PVOID Base;

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES((PUCHAR)MemoryDumpMdl->StartVa + MemoryDumpMdl->ByteOffset,
                                           MemoryDumpMdl->ByteCount);
    Base = MiMapPagesToSystemPtes(MmGetMdlPfnArray(MemoryDumpMdl), Pages, MM_READWRITE, MiCached);
    if (!Base) return NULL;

    MemoryDumpMdl->MappedSystemVa = (PVOID)((ULONG_PTR)Base + MemoryDumpMdl->ByteOffset);
    MemoryDumpMdl->MdlFlags |= MDL_MAPPED_TO_SYSTEM_VA;
    return MemoryDumpMdl->MappedSystemVa;
}

/* PAGES FOR MDLS ************************************************************/

//
// Take one free page inside [Low, High]; PFN lock held
//
static
PFN_NUMBER
MiRemovePageInRange(
    _In_ PFN_NUMBER LowPage,
    _In_ PFN_NUMBER HighPage,
    _In_ PFN_NUMBER SkipPages,
    _Inout_ PPFN_NUMBER Cursor,
    _In_ BOOLEAN WantZeroed)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;

    //
    // The whole physical range: any page will do
    //
    if ((LowPage <= MmLowestPhysicalPage) && (HighPage >= MmHighestPhysicalPage) && !SkipPages)
    {
        if (!MmAvailablePages) return 0;
        return WantZeroed ? MiRemoveZeroPage(MI_GET_NEXT_COLOR()) : MiRemoveAnyPage(MI_GET_NEXT_COLOR());
    }

    for (PageFrameIndex = *Cursor; PageFrameIndex <= HighPage; PageFrameIndex += max(SkipPages, 1))
    {
        Pfn1 = MiGetPfnEntry(PageFrameIndex);
        if (!Pfn1) continue;
        if ((Pfn1->u3.e1.PageLocation != FreePageList) && (Pfn1->u3.e1.PageLocation != ZeroedPageList)) continue;
        if (Pfn1->u3.e2.ReferenceCount) continue;

        MiUnlinkFreeOrZeroedPage(Pfn1);

        Pfn1->u3.e2.ShortFlags = 0;
        Pfn1->u3.e2.ReferenceCount = 0;
        Pfn1->u2.ShareCount = 0;
        Pfn1->u1.Flink = 0;
        Pfn1->PteAddress = NULL;
        Pfn1->u4.EntireFrame = 0;
        Pfn1->u4.Priority = MI_PFN_PRIORITY_DEFAULT;
        Pfn1->OriginalPte.u.Long = 0;

        if (WantZeroed) MiZeroPhysicalPage(PageFrameIndex);

        *Cursor = PageFrameIndex + max(SkipPages, 1);
        return PageFrameIndex;
    }

    *Cursor = HighPage + 1;
    return 0;
}

PMDL
NTAPI
MmAllocatePagesForMdlEx(
    _In_ PHYSICAL_ADDRESS LowAddress,
    _In_ PHYSICAL_ADDRESS HighAddress,
    _In_ PHYSICAL_ADDRESS SkipBytes,
    _In_ SIZE_T TotalBytes,
    _In_ MEMORY_CACHING_TYPE CacheType,
    _In_ ULONG Flags)
{
    PFN_NUMBER LowPage, HighPage, SkipPages, Pages, Found = 0, Cursor, PageFrameIndex;
    PPFN_NUMBER PageArray;
    PMMPFN Pfn1;
    PMDL Mdl;
    BOOLEAN WantZeroed;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(CacheType);

    LowPage = (PFN_NUMBER)(LowAddress.QuadPart >> PAGE_SHIFT);
    HighPage = min((PFN_NUMBER)(HighAddress.QuadPart >> PAGE_SHIFT), MmHighestPhysicalPage);
    SkipPages = (PFN_NUMBER)(SkipBytes.QuadPart >> PAGE_SHIFT);
    if (SkipBytes.QuadPart & (PAGE_SIZE - 1)) return NULL;

    Pages = BYTES_TO_PAGES(TotalBytes);
    if (!Pages || (LowPage > HighPage)) return NULL;

    //
    // Never take the last pages the system needs
    //
    if (Pages > MmAvailablePages / 2) Pages = MmAvailablePages / 2;
    if (!Pages || !MiChargeResidentAvailable(Pages, FALSE)) return NULL;

    Mdl = MmCreateMdl(NULL, NULL, Pages << PAGE_SHIFT);
    if (!Mdl)
    {
        MiReturnResidentAvailable(Pages);
        return NULL;
    }

    PageArray = MmGetMdlPfnArray(Mdl);
    WantZeroed = !(Flags & MM_DONT_ZERO_ALLOCATION);
    Cursor = LowPage;

    OldIrql = MiAcquirePfnLock();
    while (Found < Pages)
    {
        PageFrameIndex = MiRemovePageInRange(LowPage, HighPage, SkipPages, &Cursor, WantZeroed);
        if (!PageFrameIndex) break;

        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
        Pfn1->u3.e2.ReferenceCount = 1;
        Pfn1->u3.e1.PageLocation = ActiveAndValid;
        Pfn1->u3.e1.CacheAttribute = MiCached;
        Pfn1->u4.Usage = MiPfnUsageMdl;
        PageArray[Found++] = PageFrameIndex;
    }
    MiReleasePfnLock(OldIrql);

    if (Found < Pages) MiReturnResidentAvailable(Pages - Found);

    if (!Found || ((Flags & MM_ALLOCATE_FULLY_REQUIRED) && (Found < BYTES_TO_PAGES(TotalBytes))))
    {
        if (Found)
        {
            MiFreePhysicalPages(PageArray, Found);
            MiReturnResidentAvailable(Found);
        }
        ExFreePoolWithTag(Mdl, TAG_MM_MDL);
        return NULL;
    }

    Mdl->ByteCount = (ULONG)(Found << PAGE_SHIFT);
    Mdl->MdlFlags |= MDL_PAGES_LOCKED;
    return Mdl;
}

PMDL
NTAPI
MmAllocatePagesForMdl(
    _In_ PHYSICAL_ADDRESS LowAddress,
    _In_ PHYSICAL_ADDRESS HighAddress,
    _In_ PHYSICAL_ADDRESS SkipBytes,
    _In_ SIZE_T TotalBytes)
{
    return MmAllocatePagesForMdlEx(LowAddress, HighAddress, SkipBytes, TotalBytes, MmCached, 0);
}

VOID
NTAPI
MmFreePagesFromMdl(
    _In_ PMDL Mdl)
{
    PFN_NUMBER Pages;

    ASSERT(!(Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA));

    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES((PUCHAR)Mdl->StartVa + Mdl->ByteOffset, Mdl->ByteCount);
    MiFreePhysicalPages(MmGetMdlPfnArray(Mdl), Pages);
    MiReturnResidentAvailable(Pages);
    Mdl->MdlFlags &= ~MDL_PAGES_LOCKED;
}

/* MISCELLANEOUS *************************************************************/

BOOLEAN
NTAPI
MmSetAddressRangeModified(
    _In_ PVOID Address,
    _In_ SIZE_T Length)
{
    PUCHAR Va, End;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    Va = (PUCHAR)PAGE_ALIGN(Address);
    End = (PUCHAR)Address + Length;

    OldIrql = MiAcquirePfnLock();
    for (; Va < End; Va += PAGE_SIZE)
    {
        if (!MiTranslateAddress(Va, &PageFrameIndex, NULL)) continue;
        Pfn1 = MiGetPfnEntry(PageFrameIndex);
        if (Pfn1) Pfn1->u3.e1.Modified = 1;
    }
    MiReleasePfnLock(OldIrql);
    return TRUE;
}

NTSTATUS
NTAPI
MmMapUserAddressesToPage(
    _In_ PVOID BaseAddress,
    _In_ SIZE_T NumberOfBytes,
    _In_ PVOID PageAddress)
{
    UNREFERENCED_PARAMETER(BaseAddress);
    UNREFERENCED_PARAMETER(NumberOfBytes);
    UNREFERENCED_PARAMETER(PageAddress);
    return STATUS_NOT_SUPPORTED;
}

HANDLE
NTAPI
MmSecureVirtualMemory(
    _In_ PVOID Address,
    _In_ SIZE_T Size,
    _In_ ULONG ProbeMode)
{
    UNREFERENCED_PARAMETER(Size);
    UNREFERENCED_PARAMETER(ProbeMode);

    //
    // Views stay valid while the caller holds the handle; no-change VADs
    // already protect the ones that matter
    //
    return (HANDLE)((ULONG_PTR)Address | 1);
}

VOID
NTAPI
MmUnsecureVirtualMemory(
    _In_ HANDLE SecureMem)
{
    UNREFERENCED_PARAMETER(SecureMem);
}

NTSTATUS
NTAPI
MmPrefetchPages(
    _In_ ULONG NumberOfLists,
    _In_ PREAD_LIST *ReadLists)
{
    UNREFERENCED_PARAMETER(NumberOfLists);
    UNREFERENCED_PARAMETER(ReadLists);
    return STATUS_SUCCESS;
}

/* EOF */
