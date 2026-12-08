/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Leaving boot services and the kernel's memory descriptor list
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>

DBG_DEFAULT_CHANNEL(MEMORY);

/* GLOBALS ********************************************************************/

/* Physical page the HAL maps for its cache flushes (halacpi.c) */
#define OSL_HAL_FLUSH_PAGE      0x100

static PMEMORY_ALLOCATION_DESCRIPTOR OslpDescriptors;
static ULONG OslpDescriptorCapacity;
static ULONG OslpDescriptorCount;

static PUCHAR OslpEfiMap;
static UINTN OslpEfiMapCapacity;
static UINTN OslpEfiMapSize;
static UINTN OslpEfiDescriptorSize;

/* FUNCTIONS ******************************************************************/

/*
 * Everything is sized now, while allocations are still possible: after
 * ExitBootServices the descriptor list is built by computation alone.
 */
VOID
OslPrepareMemoryDescriptors(VOID)
{
    UINTN Size = 0, Key, DescriptorSize = 0;
    UINT32 Version;
    ULONG Tracked;
    EFI_STATUS Status;

    Status = BlpBootServices->GetMemoryMap(&Size, NULL, &Key, &DescriptorSize, &Version);
    if (Status != EFI_BUFFER_TOO_SMALL || DescriptorSize < sizeof(EFI_MEMORY_DESCRIPTOR))
        OslFatalError("The firmware does not report its memory map (0x%Ix).", Status);

    /* The map grows with every allocation made until the very end */
    OslpEfiMapCapacity = Size * 2 + 128 * DescriptorSize;
    OslpEfiMap = BlMmAllocateMemory(OslpEfiMapCapacity, LoaderFirmwareTemporary);

    BlMmGetAllocations(&Tracked);
    OslpDescriptorCapacity = (ULONG)(OslpEfiMapCapacity / DescriptorSize) + 2 * (Tracked + 96) + 64;
    OslpDescriptors = BlMmAllocateMemory(OslpDescriptorCapacity * sizeof(MEMORY_ALLOCATION_DESCRIPTOR),
                                         LoaderMemoryData);

    if (!OslpEfiMap || !OslpDescriptors)
        OslFatalError("Out of memory for the memory map.");
}

VOID
OslExitBootServices(VOID)
{
    UINTN Key, Size;
    UINT32 Version;
    EFI_STATUS Status = EFI_SUCCESS;
    ULONG Try;

    /*
     * Some firmware changes the map while handling ExitBootServices itself
     * (USB, timers) and refuses the first key: fetch the map again and retry.
     */
    for (Try = 0; Try < 8; Try++)
    {
        Size = OslpEfiMapCapacity;
        Status = BlpBootServices->GetMemoryMap(&Size, (EFI_MEMORY_DESCRIPTOR *)OslpEfiMap,
                                               &Key, &OslpEfiDescriptorSize, &Version);
        if (EFI_ERROR(Status))
            continue;

        Status = BlpBootServices->ExitBootServices(BlpImageHandle, Key);
        if (!EFI_ERROR(Status))
            break;
    }

    if (EFI_ERROR(Status))
        OslFatalError("The firmware did not let go of the machine (0x%Ix).", Status);

    BlpBootServicesExited = TRUE;
    OslpEfiMapSize = Size;
}

static
TYPE_OF_MEMORY
OslpConvertEfiType(
    _In_ UINT32 Type,
    _Out_ PBOOLEAN Include)
{
    *Include = TRUE;

    switch (Type)
    {
        case EfiConventionalMemory:
            return LoaderFree;

        /* Loader and boot services memory: free once the kernel runs */
        case EfiLoaderCode:
        case EfiLoaderData:
        case EfiBootServicesCode:
        case EfiBootServicesData:
            return LoaderFirmwareTemporary;

        case EfiRuntimeServicesCode:
        case EfiRuntimeServicesData:
            return LoaderFirmwarePermanent;

        case EfiACPIReclaimMemory:
        case EfiACPIMemoryNVS:
        case EfiPalCode:
            return LoaderSpecialMemory;

        case EfiUnusableMemory:
            return LoaderBad;

        /* Not RAM the kernel manages: MMIO, reserved, persistent memory */
        default:
            *Include = FALSE;
            return LoaderSpecialMemory;
    }
}

static
VOID
OslpInsertDescriptor(
    _In_ ULONG Index,
    _In_ PFN_NUMBER BasePage,
    _In_ PFN_NUMBER PageCount,
    _In_ TYPE_OF_MEMORY Type)
{
    if (PageCount == 0)
        return;

    if (OslpDescriptorCount >= OslpDescriptorCapacity)
        OslFatalError("Too many memory descriptors.");

    RtlMoveMemory(&OslpDescriptors[Index + 1], &OslpDescriptors[Index],
                  (OslpDescriptorCount - Index) * sizeof(MEMORY_ALLOCATION_DESCRIPTOR));
    OslpDescriptors[Index].BasePage = BasePage;
    OslpDescriptors[Index].PageCount = PageCount;
    OslpDescriptors[Index].MemoryType = Type;
    OslpDescriptorCount++;
}

/* Gives [BasePage, BasePage + PageCount) the type Type, splitting what it overlaps */
static
VOID
OslpPaint(
    _In_ PFN_NUMBER BasePage,
    _In_ PFN_NUMBER PageCount,
    _In_ TYPE_OF_MEMORY Type)
{
    PFN_NUMBER End = BasePage + PageCount;
    ULONG Index;

    for (Index = 0; Index < OslpDescriptorCount; Index++)
    {
        PMEMORY_ALLOCATION_DESCRIPTOR Descriptor = &OslpDescriptors[Index];
        PFN_NUMBER DescriptorEnd = Descriptor->BasePage + Descriptor->PageCount;
        PFN_NUMBER OverlapStart, OverlapEnd;
        TYPE_OF_MEMORY OldType;

        if (DescriptorEnd <= BasePage || Descriptor->BasePage >= End)
            continue;

        OverlapStart = max(BasePage, Descriptor->BasePage);
        OverlapEnd = min(End, DescriptorEnd);
        OldType = Descriptor->MemoryType;

        if (OldType == Type)
            continue;

        /* Left part keeps the old type */
        if (OverlapStart > Descriptor->BasePage)
        {
            Descriptor->PageCount = OverlapStart - Descriptor->BasePage;
            OslpInsertDescriptor(++Index, OverlapStart, OverlapEnd - OverlapStart, Type);
        }
        else
        {
            Descriptor->PageCount = OverlapEnd - OverlapStart;
            Descriptor->MemoryType = Type;
        }

        /* Right part as well */
        if (DescriptorEnd > OverlapEnd)
            OslpInsertDescriptor(++Index, OverlapEnd, DescriptorEnd - OverlapEnd, OldType);
    }
}

/*
 * The firmware's final map, with the loader's allocations stamped on it in
 * their real types, sorted and merged. Runs after ExitBootServices: no
 * firmware calls, no allocations, no output.
 */
VOID
OslBuildMemoryDescriptors(VOID)
{
    PLIST_ENTRY Head = &OslLoaderBlock->LoaderBlock.MemoryDescriptorListHead;
    const BL_MEMORY_ALLOCATION *Allocations;
    ULONG AllocationCount, Index, Sorted, Merged;
    UINTN Offset;

    OslpDescriptorCount = 0;

    for (Offset = 0; Offset + OslpEfiDescriptorSize <= OslpEfiMapSize; Offset += OslpEfiDescriptorSize)
    {
        EFI_MEMORY_DESCRIPTOR *Efi = (EFI_MEMORY_DESCRIPTOR *)(OslpEfiMap + Offset);
        BOOLEAN Include;
        TYPE_OF_MEMORY Type = OslpConvertEfiType(Efi->Type, &Include);

        if (!Include || Efi->NumberOfPages == 0)
            continue;

        OslpInsertDescriptor(OslpDescriptorCount,
                             (PFN_NUMBER)(Efi->PhysicalStart >> EFI_PAGE_SHIFT),
                             (PFN_NUMBER)Efi->NumberOfPages,
                             Type);
    }

    /* Insertion sort: firmware maps are nearly sorted already */
    for (Sorted = 1; Sorted < OslpDescriptorCount; Sorted++)
    {
        MEMORY_ALLOCATION_DESCRIPTOR Current = OslpDescriptors[Sorted];
        ULONG Position = Sorted;

        while (Position > 0 && OslpDescriptors[Position - 1].BasePage > Current.BasePage)
        {
            OslpDescriptors[Position] = OslpDescriptors[Position - 1];
            Position--;
        }
        OslpDescriptors[Position] = Current;
    }

    /* The loader's allocations in the types the kernel must know them by */
    Allocations = BlMmGetAllocations(&AllocationCount);
    for (Index = 0; Index < AllocationCount; Index++)
    {
        if (Allocations[Index].MemoryType != LoaderFirmwareTemporary)
            OslpPaint(Allocations[Index].BasePage, Allocations[Index].PageCount, Allocations[Index].MemoryType);
    }

    /* NT keeps page 0 for itself, whatever the firmware says about it */
    OslpPaint(0, 1, LoaderFirmwarePermanent);

    /*
     * The HAL maps the page at 1 MB for cache flushes without allocating
     * it. Free, it would be in the kernel's free lists and mapped at once.
     */
    OslpPaint(OSL_HAL_FLUSH_PAGE, 1, LoaderFirmwarePermanent);

    /* Merge neighbours of the same type */
    for (Index = 1, Merged = 0; Index < OslpDescriptorCount; Index++)
    {
        PMEMORY_ALLOCATION_DESCRIPTOR Last = &OslpDescriptors[Merged];
        PMEMORY_ALLOCATION_DESCRIPTOR Current = &OslpDescriptors[Index];

        if (Current->MemoryType == Last->MemoryType &&
            Current->BasePage == Last->BasePage + Last->PageCount)
        {
            Last->PageCount += Current->PageCount;
        }
        else
        {
            OslpDescriptors[++Merged] = *Current;
        }
    }
    if (OslpDescriptorCount)
        OslpDescriptorCount = Merged + 1;


    /* Link them for the kernel, through KSEG0 */
    if (OslpDescriptorCount == 0)
    {
        Head->Flink = Head->Blink = OslPaToVa(Head);
        return;
    }

    for (Index = 0; Index < OslpDescriptorCount; Index++)
    {
        PLIST_ENTRY Entry = &OslpDescriptors[Index].ListEntry;

        Entry->Flink = OslPaToVa(Index + 1 < OslpDescriptorCount ? &OslpDescriptors[Index + 1].ListEntry : Head);
        Entry->Blink = OslPaToVa(Index > 0 ? &OslpDescriptors[Index - 1].ListEntry : Head);
    }

    Head->Flink = OslPaToVa(&OslpDescriptors[0].ListEntry);
    Head->Blink = OslPaToVa(&OslpDescriptors[OslpDescriptorCount - 1].ListEntry);
}

/* EOF */
