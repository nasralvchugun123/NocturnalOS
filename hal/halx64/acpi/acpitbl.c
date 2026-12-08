/*
 * PROJECT:     NocturnalOS HAL
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI table manager
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES *******************************************************************/

#include <hal.h>
#define NDEBUG
#include <debug.h>

/* DEFINITIONS ****************************************************************/

/* Directory size: real machines list 10 to 60 tables, servers a bit more */
#define HALP_ACPI_MAX_TABLES            128

/* No real table comes close, a bigger length means a corrupt header */
#define HALP_ACPI_MAX_TABLE_LENGTH      (16 * 1024 * 1024)

/* Phase 0 copies are carved out of chunks of this many pages */
#define HALP_ACPI_CHUNK_PAGES           16

/* Where the PC-AT firmware may put the RSDP */
#define HALP_BDA_EBDA_SEGMENT_OFFSET    0x40E
#define HALP_EBDA_SEARCH_LENGTH         0x400
#define HALP_BIOS_AREA_START            0xE0000
#define HALP_BIOS_AREA_LENGTH           0x20000
#define HALP_RSDP_V1_LENGTH             20
#define HALP_RSDP_V2_LENGTH             36

/* HALP_ACPI_TABLE.Flags */
#define HALP_ACPI_TABLE_ROOT            0x01    /* RSDT or XSDT */
#define HALP_ACPI_TABLE_NO_CHECKSUM     0x02    /* FACS has no checksum field */
#define HALP_ACPI_TABLE_BAD_CHECKSUM    0x04    /* Used anyway, like Windows does */
#define HALP_ACPI_TABLE_UNUSABLE        0x08    /* Changed under us or unmappable */

/* Where the root table came from */
typedef enum _HALP_ACPI_ROOT_SOURCE
{
    HalpAcpiRootNone,
    HalpAcpiRootLoader,
    HalpAcpiRootBiosScan
} HALP_ACPI_ROOT_SOURCE;

/* How much a root table can be trusted */
typedef enum _HALP_ACPI_ROOT_QUALITY
{
    HalpAcpiRootInvalid,
    HalpAcpiRootBadChecksum,
    HalpAcpiRootValid
} HALP_ACPI_ROOT_QUALITY;

typedef struct _HALP_ACPI_TABLE
{
    PHYSICAL_ADDRESS PhysicalAddress;
    ULONG Signature;
    ULONG Length;
    ULONG Flags;
    PDESCRIPTION_HEADER Copy;
} HALP_ACPI_TABLE, *PHALP_ACPI_TABLE;

/* GLOBALS ********************************************************************/

FAST_MUTEX HalpAcpiTableCacheLock;
ULONG HalpInvalidAcpiTable;

static BOOLEAN HalpAcpiTablesInitialized;
static NTSTATUS HalpAcpiInitStatus = STATUS_NOT_FOUND;

static HALP_ACPI_TABLE HalpAcpiTables[HALP_ACPI_MAX_TABLES];
static ULONG HalpAcpiTableCount;
static ULONG HalpAcpiDroppedTables;

static HALP_ACPI_ROOT_SOURCE HalpAcpiRootSource;
static PHYSICAL_ADDRESS HalpAcpiRsdpAddress;
static UCHAR HalpAcpiRsdpRevision;
static UCHAR HalpAcpiRsdpOemId[6];

/* Phase 0 bump allocator for table copies */
static PUCHAR HalpAcpiChunkCursor;
static ULONG HalpAcpiChunkLeft;

/* HELPERS ********************************************************************/

static
UCHAR
HalpAcpiChecksum(
    _In_reads_bytes_(Length) const VOID *Buffer,
    _In_ SIZE_T Length)
{
    const UCHAR *Byte = Buffer;
    UCHAR Sum = 0;

    while (Length--)
        Sum = (UCHAR)(Sum + *Byte++);

    return Sum;
}

/* Signatures are four printable characters, garbage memory rarely is */
static
BOOLEAN
HalpAcpiIsPrintableSignature(
    _In_ ULONG Signature)
{
    ULONG Index;
    UCHAR Char;

    for (Index = 0; Index < 4; Index++)
    {
        Char = (UCHAR)(Signature >> (Index * 8));
        if ((Char < 0x20) || (Char > 0x7E))
            return FALSE;
    }

    return TRUE;
}

/*
 * Maps physical memory, at any offset in a page and of any length.
 * Phase 0 (LoaderBlock given) uses the HAL heap, phase 1 uses Mm.
 */
static
PVOID
HalpAcpiMap(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PHYSICAL_ADDRESS PhysicalAddress,
    _In_ ULONG Length)
{
    PFN_COUNT PageCount;

    if (LoaderBlock)
    {
        PageCount = (PFN_COUNT)BYTES_TO_PAGES(BYTE_OFFSET(PhysicalAddress.LowPart) + Length);
        return HalpMapPhysicalMemory64(PhysicalAddress, PageCount);
    }

    return MmMapIoSpace(PhysicalAddress, Length, MmNonCached);
}

static
VOID
HalpAcpiUnmap(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PVOID VirtualAddress,
    _In_ PHYSICAL_ADDRESS PhysicalAddress,
    _In_ ULONG Length)
{
    PFN_COUNT PageCount;

    if (LoaderBlock)
    {
        PageCount = (PFN_COUNT)BYTES_TO_PAGES(BYTE_OFFSET(PhysicalAddress.LowPart) + Length);
        HalpUnmapVirtualAddress(VirtualAddress, PageCount);
    }
    else
    {
        MmUnmapIoSpace(VirtualAddress, Length);
    }
}

/* Copies a small piece of physical memory into a local buffer */
static
BOOLEAN
HalpAcpiReadPhysical(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PHYSICAL_ADDRESS PhysicalAddress,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    PVOID Mapping;

    Mapping = HalpAcpiMap(LoaderBlock, PhysicalAddress, Length);
    if (!Mapping)
        return FALSE;

    RtlCopyMemory(Buffer, Mapping, Length);
    HalpAcpiUnmap(LoaderBlock, Mapping, PhysicalAddress, Length);
    return TRUE;
}

/*
 * Memory for table copies. Phase 0 has no pool, so pages are taken from the
 * loader's free memory a chunk at a time and handed out in small pieces; this
 * keeps the number of loader memory descriptors we consume low.
 */
static
PVOID
HalpAcpiAllocate(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Size)
{
    PHYSICAL_ADDRESS PhysicalAddress;
    PFN_COUNT PageCount;
    PVOID Mapping;

    Size = ALIGN_UP_BY(Size, 16);

    if (!LoaderBlock)
        return ExAllocatePoolWithTag(NonPagedPool, Size, TAG_HAL);

    if (Size > HalpAcpiChunkLeft)
    {
        PageCount = (PFN_COUNT)max(BYTES_TO_PAGES(Size), HALP_ACPI_CHUNK_PAGES);

        /* Prefer low memory like NT does, take anything below 4 GB otherwise */
        PhysicalAddress.QuadPart = HalpAllocPhysicalMemory(LoaderBlock, 0x1000000, PageCount, FALSE);
        if (!PhysicalAddress.QuadPart)
            PhysicalAddress.QuadPart = HalpAllocPhysicalMemory(LoaderBlock, 0x100000000ULL, PageCount, FALSE);
        if (!PhysicalAddress.QuadPart)
            return NULL;

        Mapping = HalpMapPhysicalMemory64(PhysicalAddress, PageCount);
        if (!Mapping)
            return NULL;

        HalpAcpiChunkCursor = Mapping;
        HalpAcpiChunkLeft = PageCount << PAGE_SHIFT;
    }

    Mapping = HalpAcpiChunkCursor;
    HalpAcpiChunkCursor += Size;
    HalpAcpiChunkLeft -= Size;
    return Mapping;
}

/* TABLE DIRECTORY ************************************************************/

/**
 * @brief
 * Records a table in the directory after checking its header.
 *
 * @param[in] ExpectedSignature
 * Signature the table must have, 0 for any.
 *
 * @return
 * The directory entry, an existing one when the table is listed twice,
 * or NULL when the table is unusable.
 */
static
PHALP_ACPI_TABLE
HalpAcpiAddTable(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PHYSICAL_ADDRESS PhysicalAddress,
    _In_ ULONG ExpectedSignature,
    _In_ ULONG Flags)
{
    DESCRIPTION_HEADER Header;
    PHALP_ACPI_TABLE Table;
    ULONG Index, MinimumLength;

    if (PhysicalAddress.QuadPart == 0)
        return NULL;

    /* Some firmware lists the same table twice */
    for (Index = 0; Index < HalpAcpiTableCount; Index++)
    {
        if (HalpAcpiTables[Index].PhysicalAddress.QuadPart == PhysicalAddress.QuadPart)
            return &HalpAcpiTables[Index];
    }

    if (HalpAcpiTableCount >= RTL_NUMBER_OF(HalpAcpiTables))
    {
        HalpAcpiDroppedTables++;
        return NULL;
    }

    /* The FACS header is only a signature and a length */
    MinimumLength = (Flags & HALP_ACPI_TABLE_NO_CHECKSUM) ? 8 : sizeof(DESCRIPTION_HEADER);

    if (!HalpAcpiReadPhysical(LoaderBlock, PhysicalAddress, &Header, sizeof(Header)) ||
        !HalpAcpiIsPrintableSignature(Header.Signature) ||
        (ExpectedSignature && (Header.Signature != ExpectedSignature)) ||
        (Header.Length < MinimumLength) ||
        (Header.Length > HALP_ACPI_MAX_TABLE_LENGTH))
    {
        HalpAcpiDroppedTables++;
        return NULL;
    }

    Table = &HalpAcpiTables[HalpAcpiTableCount++];
    Table->PhysicalAddress = PhysicalAddress;
    Table->Signature = Header.Signature;
    Table->Length = Header.Length;
    Table->Flags = Flags;
    Table->Copy = NULL;
    return Table;
}

/**
 * @brief
 * Returns the HAL copy of a directory table, making it on first use.
 */
static
PDESCRIPTION_HEADER
HalpAcpiLoadTable(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _Inout_ PHALP_ACPI_TABLE Table)
{
    PDESCRIPTION_HEADER Mapping, Copy;

    if (Table->Copy)
        return Table->Copy;

    if (Table->Flags & HALP_ACPI_TABLE_UNUSABLE)
        return NULL;

    Mapping = HalpAcpiMap(LoaderBlock, Table->PhysicalAddress, Table->Length);
    if (!Mapping)
        return NULL;

    /* The header must still say what it said when we listed it */
    if ((Mapping->Signature != Table->Signature) || (Mapping->Length != Table->Length))
    {
        Table->Flags |= HALP_ACPI_TABLE_UNUSABLE;
        HalpAcpiUnmap(LoaderBlock, Mapping, Table->PhysicalAddress, Table->Length);
        return NULL;
    }

    /* Many BIOSes ship tables with a wrong checksum, Windows uses them anyway */
    if (!(Table->Flags & HALP_ACPI_TABLE_NO_CHECKSUM) &&
        (HalpAcpiChecksum(Mapping, Table->Length) != 0))
    {
        Table->Flags |= HALP_ACPI_TABLE_BAD_CHECKSUM;
        HalpInvalidAcpiTable = Table->Signature;
    }

    Copy = HalpAcpiAllocate(LoaderBlock, Table->Length);
    if (Copy)
        RtlCopyMemory(Copy, Mapping, Table->Length);

    HalpAcpiUnmap(LoaderBlock, Mapping, Table->PhysicalAddress, Table->Length);

    Table->Copy = Copy;
    return Copy;
}

static
PHALP_ACPI_TABLE
HalpAcpiFindTable(
    _In_ ULONG Signature,
    _In_ ULONG Instance)
{
    ULONG Index;

    for (Index = 0; Index < HalpAcpiTableCount; Index++)
    {
        if ((HalpAcpiTables[Index].Signature == Signature) &&
            !(HalpAcpiTables[Index].Flags & HALP_ACPI_TABLE_UNUSABLE))
        {
            if (Instance == 0)
                return &HalpAcpiTables[Index];
            Instance--;
        }
    }

    return NULL;
}

/* Whether the copied FADT is long enough to hold a field */
#define HALP_FADT_HAS(Fadt, Field) \
    ((Fadt)->Header.Length >= FIELD_OFFSET(FADT, Field) + RTL_FIELD_SIZE(FADT, Field))

/**
 * @brief
 * Records the DSDT and the FACS, which the FADT points to instead of the root.
 *
 * @remarks
 * The 64-bit pointers win for the DSDT, the 32-bit ones for the FACS, like
 * ACPICA does. If the preferred pointer leads nowhere the other one is tried.
 */
static
VOID
HalpAcpiAddFadtTables(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PFADT Fadt)
{
    PHYSICAL_ADDRESS Address64, Address32;

    Address32.QuadPart = Fadt->dsdt;
    Address64.QuadPart = HALP_FADT_HAS(Fadt, x_dsdt) ? Fadt->x_dsdt.QuadPart : 0;
    if (!HalpAcpiAddTable(LoaderBlock, Address64, DSDT_SIGNATURE, 0))
        HalpAcpiAddTable(LoaderBlock, Address32, DSDT_SIGNATURE, 0);

    Address32.QuadPart = Fadt->facs;
    Address64.QuadPart = HALP_FADT_HAS(Fadt, x_firmware_ctrl) ? Fadt->x_firmware_ctrl.QuadPart : 0;
    if (!HalpAcpiAddTable(LoaderBlock, Address32, FACS_SIGNATURE, HALP_ACPI_TABLE_NO_CHECKSUM))
        HalpAcpiAddTable(LoaderBlock, Address64, FACS_SIGNATURE, HALP_ACPI_TABLE_NO_CHECKSUM);
}

/**
 * @brief
 * Lists every table of the root table, then the tables of the FADT.
 */
static
NTSTATUS
HalpAcpiParseRoot(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PHYSICAL_ADDRESS RootAddress)
{
    PHALP_ACPI_TABLE Root, Fadt;
    PDESCRIPTION_HEADER RootCopy;
    PFADT FadtCopy;
    PHYSICAL_ADDRESS Address;
    ULONG EntrySize, EntryCount, Index;
    PUCHAR Entries;

    Root = HalpAcpiAddTable(LoaderBlock, RootAddress, 0, HALP_ACPI_TABLE_ROOT);
    if (!Root ||
        ((Root->Signature != RSDT_SIGNATURE) && (Root->Signature != XSDT_SIGNATURE)))
    {
        return STATUS_NOT_FOUND;
    }

    RootCopy = HalpAcpiLoadTable(LoaderBlock, Root);
    if (!RootCopy)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* XSDT entries are 64-bit, RSDT entries 32-bit, neither has to be aligned */
    EntrySize = (Root->Signature == XSDT_SIGNATURE) ? sizeof(ULONGLONG) : sizeof(ULONG);
    EntryCount = (Root->Length - sizeof(DESCRIPTION_HEADER)) / EntrySize;
    Entries = (PUCHAR)(RootCopy + 1);

    for (Index = 0; Index < EntryCount; Index++)
    {
        Address.QuadPart = 0;
        RtlCopyMemory(&Address.QuadPart, Entries + Index * EntrySize, EntrySize);
        HalpAcpiAddTable(LoaderBlock, Address, 0, 0);
    }

    /* The FADT leads to the DSDT and FACS */
    Fadt = HalpAcpiFindTable(FADT_SIGNATURE, 0);
    if (Fadt)
    {
        FadtCopy = (PFADT)HalpAcpiLoadTable(LoaderBlock, Fadt);
        if (FadtCopy)
            HalpAcpiAddFadtTables(LoaderBlock, FadtCopy);
    }

    return STATUS_SUCCESS;
}

/* ROOT DISCOVERY *************************************************************/

/**
 * @brief
 * Checks that a root table candidate is an RSDT or XSDT and that it adds up.
 */
static
HALP_ACPI_ROOT_QUALITY
HalpAcpiCheckRoot(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PHYSICAL_ADDRESS Address)
{
    DESCRIPTION_HEADER Header;
    HALP_ACPI_ROOT_QUALITY Quality;
    PVOID Mapping;

    if (Address.QuadPart == 0)
        return HalpAcpiRootInvalid;

    if (!HalpAcpiReadPhysical(LoaderBlock, Address, &Header, sizeof(Header)))
        return HalpAcpiRootInvalid;

    if (((Header.Signature != RSDT_SIGNATURE) && (Header.Signature != XSDT_SIGNATURE)) ||
        (Header.Length < sizeof(Header)) ||
        (Header.Length > HALP_ACPI_MAX_TABLE_LENGTH))
    {
        return HalpAcpiRootInvalid;
    }

    Mapping = HalpAcpiMap(LoaderBlock, Address, Header.Length);
    if (!Mapping)
        return HalpAcpiRootInvalid;

    Quality = (HalpAcpiChecksum(Mapping, Header.Length) == 0) ? HalpAcpiRootValid :
                                                                  HalpAcpiRootBadChecksum;
    HalpAcpiUnmap(LoaderBlock, Mapping, Address, Header.Length);
    return Quality;
}

/**
 * @brief
 * Gets the root table address the boot loader found.
 */
static
BOOLEAN
HalpAcpiGetLoaderRoot(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _Out_ PPHYSICAL_ADDRESS RootAddress)
{
    PCONFIGURATION_COMPONENT_DATA ComponentEntry, Next = NULL;
    PCM_PARTIAL_RESOURCE_LIST ResourceList;
    PACPI_BIOS_MULTI_NODE Node;

    RootAddress->QuadPart = 0;

    if (!LoaderBlock || !LoaderBlock->ConfigurationRoot)
        return FALSE;

    ComponentEntry = KeFindConfigurationNextEntry(LoaderBlock->ConfigurationRoot,
                                                  AdapterClass,
                                                  MultiFunctionAdapter,
                                                  NULL,
                                                  &Next);
    while (ComponentEntry)
    {
        if (ComponentEntry->ComponentEntry.Identifier &&
            !_stricmp(ComponentEntry->ComponentEntry.Identifier, "ACPI BIOS"))
        {
            break;
        }

        Next = ComponentEntry;
        ComponentEntry = KeFindConfigurationNextEntry(LoaderBlock->ConfigurationRoot,
                                                      AdapterClass,
                                                      MultiFunctionAdapter,
                                                      NULL,
                                                      &Next);
    }

    if (!ComponentEntry)
        return FALSE;

    /* The data is a resource list with one device specific descriptor, the node follows */
    ResourceList = ComponentEntry->ConfigurationData;
    if (!ResourceList ||
        (ComponentEntry->ComponentEntry.ConfigurationDataLength <
         FIELD_OFFSET(CM_PARTIAL_RESOURCE_LIST, PartialDescriptors[1]) +
         FIELD_OFFSET(ACPI_BIOS_MULTI_NODE, E820Entry)))
    {
        return FALSE;
    }

    Node = (PACPI_BIOS_MULTI_NODE)(ResourceList + 1);
    *RootAddress = Node->RsdtAddress;
    return (RootAddress->QuadPart != 0);
}

/**
 * @brief
 * Looks for a valid RSDP in a physical range, on 16 byte boundaries.
 */
static
BOOLEAN
HalpAcpiScanForRsdp(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Start,
    _In_ ULONG Length,
    _Out_ PRSDP Rsdp)
{
    PHYSICAL_ADDRESS Address;
    PUCHAR Mapping, Candidate;
    ULONG Offset;
    BOOLEAN Found = FALSE;

    Address.QuadPart = Start;
    Mapping = HalpAcpiMap(LoaderBlock, Address, Length);
    if (!Mapping)
        return FALSE;

    for (Offset = 0; Offset + HALP_RSDP_V1_LENGTH <= Length; Offset += 16)
    {
        Candidate = Mapping + Offset;

        if ((*(PULONGLONG)Candidate != RSDP_SIGNATURE) ||
            (HalpAcpiChecksum(Candidate, HALP_RSDP_V1_LENGTH) != 0))
        {
            continue;
        }

        RtlZeroMemory(Rsdp, sizeof(*Rsdp));
        RtlCopyMemory(Rsdp, Candidate, min(sizeof(*Rsdp), Length - Offset));

        /* The XSDT pointer is only trusted with an intact extended checksum */
        if ((Rsdp->Revision < 2) ||
            (Rsdp->Length < HALP_RSDP_V2_LENGTH) ||
            (Rsdp->Length > Length - Offset) ||
            (HalpAcpiChecksum(Candidate, Rsdp->Length) != 0))
        {
            Rsdp->XsdtAddress.QuadPart = 0;
        }

        HalpAcpiRsdpAddress.QuadPart = Start + Offset;
        Found = TRUE;
        break;
    }

    HalpAcpiUnmap(LoaderBlock, Mapping, Address, Length);
    return Found;
}

/**
 * @brief
 * Finds the RSDP the way the ACPI specification says for PC-AT firmware.
 */
static
BOOLEAN
HalpAcpiFindRsdpInBiosArea(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _Out_ PRSDP Rsdp)
{
    PHYSICAL_ADDRESS Address;
    USHORT EbdaSegment = 0;
    ULONG Ebda;

    /* The BIOS data area holds the real mode segment of the EBDA */
    Address.QuadPart = HALP_BDA_EBDA_SEGMENT_OFFSET;
    if (HalpAcpiReadPhysical(LoaderBlock, Address, &EbdaSegment, sizeof(EbdaSegment)))
    {
        Ebda = (ULONG)EbdaSegment << 4;
        if ((Ebda >= 0x400) && (Ebda + HALP_EBDA_SEARCH_LENGTH <= 0xA0000) &&
            HalpAcpiScanForRsdp(LoaderBlock, Ebda, HALP_EBDA_SEARCH_LENGTH, Rsdp))
        {
            return TRUE;
        }
    }

    return HalpAcpiScanForRsdp(LoaderBlock, HALP_BIOS_AREA_START, HALP_BIOS_AREA_LENGTH, Rsdp);
}

/**
 * @brief
 * Picks the root table: the loader's one if intact, otherwise the best one
 * the RSDP leads to, otherwise whatever is at least well formed.
 */
static
NTSTATUS
HalpAcpiLocateRoot(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _Out_ PPHYSICAL_ADDRESS RootAddress)
{
    PHYSICAL_ADDRESS Candidates[3], Fallback;
    HALP_ACPI_ROOT_SOURCE Sources[3], FallbackSource = HalpAcpiRootNone;
    HALP_ACPI_ROOT_QUALITY Quality;
    ULONG Count = 0, Index;
    RSDP Rsdp;

    Fallback.QuadPart = 0;

    if (HalpAcpiGetLoaderRoot(LoaderBlock, &Candidates[Count]))
        Sources[Count++] = HalpAcpiRootLoader;

    for (Index = 0; ; Index++)
    {
        /* Out of candidates: search the firmware ourselves, once */
        if ((Index == Count) && (Count < RTL_NUMBER_OF(Candidates)) &&
            HalpAcpiRsdpAddress.QuadPart == 0 &&
            HalpAcpiFindRsdpInBiosArea(LoaderBlock, &Rsdp))
        {
            HalpAcpiRsdpRevision = Rsdp.Revision;
            RtlCopyMemory(HalpAcpiRsdpOemId, Rsdp.OEMID, sizeof(HalpAcpiRsdpOemId));

            if (Rsdp.XsdtAddress.QuadPart)
            {
                Candidates[Count] = Rsdp.XsdtAddress;
                Sources[Count++] = HalpAcpiRootBiosScan;
            }
            if (Rsdp.RsdtAddress)
            {
                Candidates[Count].QuadPart = Rsdp.RsdtAddress;
                Sources[Count++] = HalpAcpiRootBiosScan;
            }
        }

        if (Index >= Count)
            break;

        Quality = HalpAcpiCheckRoot(LoaderBlock, Candidates[Index]);
        if (Quality == HalpAcpiRootValid)
        {
            *RootAddress = Candidates[Index];
            HalpAcpiRootSource = Sources[Index];
            return STATUS_SUCCESS;
        }

        if ((Quality == HalpAcpiRootBadChecksum) && !Fallback.QuadPart)
        {
            Fallback = Candidates[Index];
            FallbackSource = Sources[Index];
        }
    }

    if (Fallback.QuadPart)
    {
        *RootAddress = Fallback;
        HalpAcpiRootSource = FallbackSource;
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_FOUND;
}

/* PUBLIC FUNCTIONS ***********************************************************/

NTSTATUS
NTAPI
HalpAcpiTableCacheInit(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PHYSICAL_ADDRESS RootAddress;
    NTSTATUS Status;

    if (HalpAcpiTablesInitialized)
        return HalpAcpiInitStatus;

    HalpAcpiTablesInitialized = TRUE;
    ExInitializeFastMutex(&HalpAcpiTableCacheLock);

    Status = HalpAcpiLocateRoot(LoaderBlock, &RootAddress);
    if (NT_SUCCESS(Status))
        Status = HalpAcpiParseRoot(LoaderBlock, RootAddress);

    if (!NT_SUCCESS(Status))
        HalpAcpiTableCount = 0;

    HalpAcpiInitStatus = Status;
    return Status;
}

PVOID
NTAPI
HalpAcpiGetTableInstance(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Signature,
    _In_ ULONG Instance)
{
    PHALP_ACPI_TABLE Table;

    Table = HalpAcpiFindTable(Signature, Instance);
    if (!Table)
        return NULL;

    return HalpAcpiLoadTable(LoaderBlock, Table);
}

PVOID
NTAPI
HalpAcpiGetTable(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Signature)
{
    return HalpAcpiGetTableInstance(LoaderBlock, Signature, 0);
}

PVOID
NTAPI
HalAcpiGetTable(
    _In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Signature)
{
    PVOID Table;

    if (LoaderBlock || !HalpAcpiTablesInitialized)
    {
        /* Phase 0 runs on one processor, no lock yet */
        if (!NT_SUCCESS(HalpAcpiTableCacheInit(LoaderBlock)))
            return NULL;

        if (LoaderBlock)
            return HalpAcpiGetTable(LoaderBlock, Signature);
    }

    ExAcquireFastMutex(&HalpAcpiTableCacheLock);
    Table = HalpAcpiGetTable(NULL, Signature);
    ExReleaseFastMutex(&HalpAcpiTableCacheLock);
    return Table;
}

ULONG
NTAPI
HalpAcpiGetTableCount(
    _In_ ULONG Signature)
{
    ULONG Index, Count = 0;

    for (Index = 0; Index < HalpAcpiTableCount; Index++)
    {
        if ((HalpAcpiTables[Index].Signature == Signature) &&
            !(HalpAcpiTables[Index].Flags & HALP_ACPI_TABLE_UNUSABLE))
        {
            Count++;
        }
    }

    return Count;
}

VOID
NTAPI
HalpAcpiDumpTables(VOID)
{
#if DBG
    static const PCSTR SourceNames[] = { "none", "boot loader", "BIOS area scan" };
    PHALP_ACPI_TABLE Table;
    ULONG Index;

    DPRINT1("ACPI: root table from %s", SourceNames[HalpAcpiRootSource]);
    if (HalpAcpiRsdpAddress.QuadPart)
    {
        DbgPrint(", RSDP at 0x%I64x rev %u OEM '%.6s'",
                 HalpAcpiRsdpAddress.QuadPart,
                 HalpAcpiRsdpRevision,
                 HalpAcpiRsdpOemId);
    }
    DbgPrint("\n");

    for (Index = 0; Index < HalpAcpiTableCount; Index++)
    {
        Table = &HalpAcpiTables[Index];
        DPRINT1("ACPI: %.4s 0x%016I64x %6lu bytes%s%s%s\n",
                (PCHAR)&Table->Signature,
                Table->PhysicalAddress.QuadPart,
                Table->Length,
                (Table->Flags & HALP_ACPI_TABLE_ROOT) ? " (root)" : "",
                (Table->Flags & HALP_ACPI_TABLE_BAD_CHECKSUM) ? " BAD CHECKSUM" : "",
                (Table->Flags & HALP_ACPI_TABLE_UNUSABLE) ? " UNUSABLE" : "");
    }

    if (HalpAcpiDroppedTables)
        DPRINT1("ACPI: %lu table pointer(s) ignored as invalid\n", HalpAcpiDroppedTables);
#endif
}

/* EOF */
