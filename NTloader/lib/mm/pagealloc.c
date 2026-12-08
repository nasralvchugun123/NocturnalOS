/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Page allocator with loader memory type tracking
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(MEMORY);

/* GLOBALS ********************************************************************/

/*
 * Firmware only knows EfiLoaderData. What the kernel must see (images, the
 * hive, the loader block...) is recorded here with its NT memory type, the
 * OS loader overlays this list on the final firmware memory map.
 */
static PBL_MEMORY_ALLOCATION BlpAllocations;
static ULONG BlpAllocationCount;
static ULONG BlpAllocationCapacity;
static BOOLEAN BlpAllocationsFrozen;

/* FUNCTIONS ******************************************************************/

BOOLEAN
BlMmIsKernelVisibleType(
    _In_ TYPE_OF_MEMORY MemoryType)
{
    return (MemoryType != LoaderFirmwareTemporary) &&
           (MemoryType != LoaderFree);
}

NTSTATUS
BlpMmInitialize(VOID)
{
    BlpAllocationCapacity = 256;
    BlpAllocations = BlFwAllocatePool(BlpAllocationCapacity * sizeof(BL_MEMORY_ALLOCATION));
    if (!BlpAllocations)
        return STATUS_NO_MEMORY;

    BlpAllocationCount = 0;
    BlpAllocationsFrozen = FALSE;
    return STATUS_SUCCESS;
}

static
NTSTATUS
BlpMmTrack(
    _In_ ULONGLONG PhysicalAddress,
    _In_ PFN_NUMBER PageCount,
    _In_ TYPE_OF_MEMORY MemoryType)
{
    PBL_MEMORY_ALLOCATION NewTable;

    if (BlpAllocationCount == BlpAllocationCapacity)
    {
        NewTable = BlFwAllocatePool(2 * BlpAllocationCapacity * sizeof(BL_MEMORY_ALLOCATION));
        if (!NewTable)
            return STATUS_NO_MEMORY;

        RtlCopyMemory(NewTable, BlpAllocations, BlpAllocationCount * sizeof(BL_MEMORY_ALLOCATION));
        BlFwFreePool(BlpAllocations);
        BlpAllocations = NewTable;
        BlpAllocationCapacity *= 2;
    }

    BlpAllocations[BlpAllocationCount].BasePage = (PFN_NUMBER)(PhysicalAddress >> EFI_PAGE_SHIFT);
    BlpAllocations[BlpAllocationCount].PageCount = PageCount;
    BlpAllocations[BlpAllocationCount].MemoryType = MemoryType;
    BlpAllocationCount++;
    return STATUS_SUCCESS;
}

static
NTSTATUS
BlpMmAllocate(
    _In_ EFI_ALLOCATE_TYPE AllocateType,
    _In_ TYPE_OF_MEMORY MemoryType,
    _In_ PFN_NUMBER PageCount,
    _Inout_ PULONGLONG PhysicalAddress)
{
    EFI_PHYSICAL_ADDRESS Address = *PhysicalAddress;
    BOOLEAN Visible = BlMmIsKernelVisibleType(MemoryType);
    EFI_STATUS EfiStatus;
    NTSTATUS Status;

    if (PageCount == 0 || BlpBootServicesExited)
        return STATUS_INVALID_PARAMETER;

    if (Visible && BlpAllocationsFrozen)
    {
        ERR("Kernel visible allocation after the address space was built\n");
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (Visible && AllocateType == AllocateAnyPages)
    {
        AllocateType = AllocateMaxAddress;
        Address = BL_KERNEL_VISIBLE_LIMIT - 1;
    }

    if (Visible && AllocateType == AllocateAddress &&
        Address + ((ULONGLONG)PageCount << EFI_PAGE_SHIFT) > BL_KERNEL_VISIBLE_LIMIT)
    {
        return STATUS_CONFLICTING_ADDRESSES;
    }

    /*
     * Firmware with memory protection maps loader data no-execute. Code the
     * loader runs before the kernel's page tables are live must be code.
     */
    EfiStatus = BlpBootServices->AllocatePages(AllocateType,
                                               (MemoryType == LoaderSystemCode ||
                                                MemoryType == LoaderHalCode ||
                                                MemoryType == LoaderBootDriver) ? EfiLoaderCode : EfiLoaderData,
                                               PageCount,
                                               &Address);
    if (EFI_ERROR(EfiStatus))
    {
        if (AllocateType != AllocateAddress)
            WARN("AllocatePages(%Iu pages, type %d) failed: 0x%Ix\n", PageCount, MemoryType, EfiStatus);
        return EfiStatusToNtStatus(EfiStatus);
    }

    /* Everything is tracked so it can be freed by address alone */
    Status = BlpMmTrack(Address, PageCount, MemoryType);
    if (!NT_SUCCESS(Status))
    {
        BlpBootServices->FreePages(Address, PageCount);
        return Status;
    }

    *PhysicalAddress = Address;
    return STATUS_SUCCESS;
}

NTSTATUS
BlMmAllocatePages(
    _In_ TYPE_OF_MEMORY MemoryType,
    _In_ PFN_NUMBER PageCount,
    _Out_ PULONGLONG PhysicalAddress)
{
    *PhysicalAddress = 0;
    return BlpMmAllocate(AllocateAnyPages, MemoryType, PageCount, PhysicalAddress);
}

NTSTATUS
BlMmAllocatePagesAt(
    _In_ TYPE_OF_MEMORY MemoryType,
    _In_ PFN_NUMBER PageCount,
    _In_ ULONGLONG PhysicalAddress)
{
    if (PhysicalAddress & (EFI_PAGE_SIZE - 1))
        return STATUS_DATATYPE_MISALIGNMENT;

    return BlpMmAllocate(AllocateAddress, MemoryType, PageCount, &PhysicalAddress);
}

NTSTATUS
BlMmFreePages(
    _In_ ULONGLONG PhysicalAddress)
{
    PFN_NUMBER BasePage = (PFN_NUMBER)(PhysicalAddress >> EFI_PAGE_SHIFT);
    ULONG Index;

    if (BlpBootServicesExited)
        return STATUS_INVALID_DEVICE_STATE;

    for (Index = 0; Index < BlpAllocationCount; Index++)
    {
        if (BlpAllocations[Index].BasePage != BasePage)
            continue;

        BlpBootServices->FreePages(PhysicalAddress, BlpAllocations[Index].PageCount);
        BlpAllocations[Index] = BlpAllocations[--BlpAllocationCount];
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_FOUND;
}

PVOID
BlMmAllocateMemory(
    _In_ SIZE_T Size,
    _In_ TYPE_OF_MEMORY MemoryType)
{
    ULONGLONG Address;

    if (!NT_SUCCESS(BlMmAllocatePages(MemoryType, BL_PAGES(Size), &Address)))
        return NULL;

    return (PVOID)(ULONG_PTR)Address;
}

VOID
BlMmFreeMemory(
    _In_opt_ PVOID Buffer)
{
    if (Buffer && BlMmFreePages((ULONG_PTR)Buffer) == STATUS_NOT_FOUND)
        WARN("Freeing unknown memory %p\n", Buffer);
}

const BL_MEMORY_ALLOCATION *
BlMmGetAllocations(
    _Out_ PULONG Count)
{
    *Count = BlpAllocationCount;
    return BlpAllocations;
}

VOID
BlMmFreezeAllocations(VOID)
{
    BlpAllocationsFrozen = TRUE;
}

/* EOF */
