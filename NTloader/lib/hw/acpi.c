/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI table discovery through the UEFI configuration table
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(HWDETECT);

/* GLOBALS ********************************************************************/

#define ACPI_RSDP_V1_LENGTH     20
#define ACPI_RSDP_V2_LENGTH     36
#define ACPI_MAX_TABLE_LENGTH   (16 * 1024 * 1024)

static const EFI_GUID BlpAcpi20TableGuid = EFI_ACPI_20_TABLE_GUID;
static const EFI_GUID BlpAcpi10TableGuid = ACPI_10_TABLE_GUID;

/* FUNCTIONS ******************************************************************/

static
UCHAR
BlpAcpiChecksum(
    _In_reads_bytes_(Length) const VOID *Buffer,
    _In_ ULONG Length)
{
    const UCHAR *Byte = Buffer;
    UCHAR Sum = 0;

    while (Length--)
        Sum = (UCHAR)(Sum + *Byte++);

    return Sum;
}

static
BOOLEAN
BlpAcpiIsValidRsdp(
    _In_opt_ PRSDP Rsdp)
{
    return Rsdp &&
           RtlEqualMemory(&Rsdp->Signature, "RSD PTR ", 8) &&
           BlpAcpiChecksum(Rsdp, ACPI_RSDP_V1_LENGTH) == 0;
}

static
BOOLEAN
BlpAcpiIsValidTable(
    _In_ ULONGLONG Address,
    _In_ ULONG Signature)
{
    PDESCRIPTION_HEADER Header = (PDESCRIPTION_HEADER)(ULONG_PTR)Address;

    if (Address == 0)
        return FALSE;

    return Header->Signature == Signature &&
           Header->Length >= sizeof(*Header) &&
           Header->Length <= ACPI_MAX_TABLE_LENGTH &&
           BlpAcpiChecksum(Header, Header->Length) == 0;
}

/* ACPI 2.0+ RSDP when the firmware publishes one, else the 1.0 one */
PRSDP
BlAcpiGetRsdp(VOID)
{
    PRSDP Rsdp;

    Rsdp = BlFwFindConfigurationTable(&BlpAcpi20TableGuid);
    if (BlpAcpiIsValidRsdp(Rsdp))
        return Rsdp;

    Rsdp = BlFwFindConfigurationTable(&BlpAcpi10TableGuid);
    if (BlpAcpiIsValidRsdp(Rsdp))
        return Rsdp;

    return NULL;
}

/* An intact XSDT, else an intact RSDT */
ULONGLONG
BlAcpiGetRootTable(VOID)
{
    PRSDP Rsdp = BlAcpiGetRsdp();

    if (!Rsdp)
        return 0;

    if (Rsdp->Revision >= 2 &&
        Rsdp->Length >= ACPI_RSDP_V2_LENGTH &&
        Rsdp->Length <= EFI_PAGE_SIZE &&
        BlpAcpiChecksum(Rsdp, Rsdp->Length) == 0 &&
        BlpAcpiIsValidTable((ULONGLONG)Rsdp->XsdtAddress.QuadPart, XSDT_SIGNATURE))
    {
        return (ULONGLONG)Rsdp->XsdtAddress.QuadPart;
    }

    if (BlpAcpiIsValidTable(Rsdp->RsdtAddress, RSDT_SIGNATURE))
        return Rsdp->RsdtAddress;

    ERR("ACPI RSDP present but neither XSDT nor RSDT is valid\n");
    return 0;
}

PDESCRIPTION_HEADER
BlAcpiFindTable(
    _In_ ULONG Signature)
{
    ULONGLONG RootAddress = BlAcpiGetRootTable();
    PDESCRIPTION_HEADER Root;
    ULONG EntrySize, Count, Index;
    PUCHAR Entries;

    if (!RootAddress)
        return NULL;

    Root = (PDESCRIPTION_HEADER)(ULONG_PTR)RootAddress;
    EntrySize = (Root->Signature == XSDT_SIGNATURE) ? sizeof(ULONGLONG) : sizeof(ULONG);
    Count = (Root->Length - sizeof(*Root)) / EntrySize;
    Entries = (PUCHAR)(Root + 1);

    for (Index = 0; Index < Count; Index++)
    {
        ULONGLONG Address = 0;

        /* Entries need not be aligned */
        RtlCopyMemory(&Address, Entries + Index * EntrySize, EntrySize);
        if (BlpAcpiIsValidTable(Address, Signature))
            return (PDESCRIPTION_HEADER)(ULONG_PTR)Address;
    }

    return NULL;
}

/* EOF */
