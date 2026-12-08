/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hardware configuration tree, ARC disks, SMBIOS and Ventoy data
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>

DBG_DEFAULT_CHANNEL(HWDETECT);

/* GLOBALS ********************************************************************/

#define SMBIOS_MAX_TABLE_SIZE   (1024 * 1024)

static const EFI_GUID OslpSmbiosTableGuid = EFI_SMBIOS_TABLE_GUID;
static const EFI_GUID OslpSmbios3TableGuid = EFI_SMBIOS3_TABLE_GUID;
static const EFI_GUID OslpVentoyGuid = VENTOY_GUID_INIT;

typedef struct _OSL_ARC_DISK
{
    ARC_DISK_SIGNATURE Signature;
    CHAR ArcName[64];
} OSL_ARC_DISK, *POSL_ARC_DISK;

/* FUNCTIONS ******************************************************************/

static
PCONFIGURATION_COMPONENT_DATA
OslpCreateComponent(
    _In_opt_ PCONFIGURATION_COMPONENT_DATA Parent,
    _In_ CONFIGURATION_CLASS Class,
    _In_ CONFIGURATION_TYPE Type,
    _In_ IDENTIFIER_FLAG Flags,
    _In_z_ PCSTR Identifier,
    _In_opt_ PCM_PARTIAL_RESOURCE_LIST ResourceList,
    _In_ ULONG ResourceListSize)
{
    PCONFIGURATION_COMPONENT_DATA Node;
    SIZE_T Length = strlen(Identifier) + 1;

    Node = BlMmAllocateHeap(sizeof(*Node));
    if (!Node)
        return NULL;

    Node->ComponentEntry.Class = Class;
    Node->ComponentEntry.Type = Type;
    Node->ComponentEntry.Flags = Flags;
    Node->ComponentEntry.AffinityMask = 0xFFFFFFFF;
    Node->ComponentEntry.Identifier = BlMmAllocateHeap(Length);
    if (Node->ComponentEntry.Identifier)
    {
        RtlCopyMemory(Node->ComponentEntry.Identifier, Identifier, Length);
        Node->ComponentEntry.IdentifierLength = (ULONG)Length;
    }

    if (ResourceList)
    {
        Node->ConfigurationData = ResourceList;
        Node->ComponentEntry.ConfigurationDataLength = ResourceListSize;
    }

    /* Last child of the parent */
    Node->Parent = Parent;
    if (Parent)
    {
        if (!Parent->Child)
        {
            Parent->Child = Node;
        }
        else
        {
            PCONFIGURATION_COMPONENT_DATA Sibling = Parent->Child;

            while (Sibling->Sibling)
                Sibling = Sibling->Sibling;
            Sibling->Sibling = Node;
        }
    }

    return Node;
}

/* Resource list with Count descriptors and DataSize bytes of device data after them */
static
PCM_PARTIAL_RESOURCE_LIST
OslpCreateResourceList(
    _In_ USHORT Version,
    _In_ USHORT Revision,
    _In_ ULONG Count,
    _In_ ULONG DataSize,
    _Out_ PULONG Size)
{
    PCM_PARTIAL_RESOURCE_LIST List;

    *Size = FIELD_OFFSET(CM_PARTIAL_RESOURCE_LIST, PartialDescriptors) +
            Count * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) + DataSize;

    List = BlMmAllocateHeap(*Size);
    if (!List)
        return NULL;

    List->Version = Version;
    List->Revision = Revision;
    List->Count = Count;
    return List;
}

/* GOP framebuffer: what lfbbvid and the display drivers start from */
static
VOID
OslpAddDisplayController(
    _In_ PCONFIGURATION_COMPONENT_DATA Bus)
{
    PCM_PARTIAL_RESOURCE_LIST List;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    PCM_FRAMEBUF_DEVICE_DATA Data;
    ULONG Size;

    if (!BlDisplay.Present || !BlDisplay.FrameBufferBase)
        return;

    List = OslpCreateResourceList(1, 2, 2, sizeof(CM_FRAMEBUF_DEVICE_DATA), &Size);
    if (!List)
        return;

    Descriptor = &List->PartialDescriptors[0];
    Descriptor->Type = CmResourceTypeMemory;
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    Descriptor->u.Memory.Start.QuadPart = BlDisplay.FrameBufferBase;
    Descriptor->u.Memory.Length = (ULONG)BlDisplay.FrameBufferSize;

    Descriptor = &List->PartialDescriptors[1];
    Descriptor->Type = CmResourceTypeDeviceSpecific;
    Descriptor->ShareDisposition = CmResourceShareUndetermined;
    Descriptor->u.DeviceSpecificData.DataSize = sizeof(CM_FRAMEBUF_DEVICE_DATA);

    Data = (PCM_FRAMEBUF_DEVICE_DATA)(Descriptor + 1);
    Data->Version = 1;
    Data->Revision = 3;
    Data->FrameBufferOffset = 0;
    Data->ScreenWidth = BlDisplay.Width;
    Data->ScreenHeight = BlDisplay.Height;
    Data->PixelsPerScanLine = BlDisplay.PixelsPerScanLine;
    Data->BitsPerPixel = 32;
    Data->PixelMasks.RedMask = BlDisplay.PixelMasks.RedMask;
    Data->PixelMasks.GreenMask = BlDisplay.PixelMasks.GreenMask;
    Data->PixelMasks.BlueMask = BlDisplay.PixelMasks.BlueMask;
    Data->PixelMasks.ReservedMask = BlDisplay.PixelMasks.ReservedMask;
    Data->RefreshMilliHz = BlDisplay.RefreshMilliHz;
    Data->MaxRefreshHz = BlDisplay.MaxRefreshHz;

    OslpCreateComponent(Bus, ControllerClass, DisplayController, Output | ConsoleOut,
                        "UEFI GOP Framebuffer", List, Size);
}

static
ULONG
OslpReadPciConfig(
    _In_ ULONG Bus,
    _In_ ULONG Device,
    _In_ ULONG Function,
    _In_ ULONG Register)
{
    WRITE_PORT_ULONG((PULONG)0xCF8,
                     0x80000000 | (Bus << 16) | (Device << 11) | (Function << 8) | (Register & 0xFC));
    return READ_PORT_ULONG((PULONG)0xCFC);
}

/* How many buses segment 0 has: MCFG says it, else the bridges on bus 0 */
static
ULONG
OslpCountPciBuses(VOID)
{
    PMCFG_TABLE Mcfg = (PMCFG_TABLE)BlAcpiFindTable(MCFG_SIGNATURE);
    ULONG Highest = 0, Device, Function;
    BOOLEAN Found = FALSE;

    if (Mcfg && Mcfg->Header.Length >= sizeof(MCFG_TABLE))
    {
        ULONG Count = (Mcfg->Header.Length - FIELD_OFFSET(MCFG_TABLE, Allocation)) / sizeof(MCFG_ALLOCATION);
        ULONG Index;

        for (Index = 0; Index < Count; Index++)
        {
            PMCFG_ALLOCATION Allocation = &Mcfg->Allocation[Index];

            if (Allocation->PciSegmentGroup != 0 || Allocation->EndBusNumber < Allocation->StartBusNumber)
                continue;

            Highest = max(Highest, Allocation->EndBusNumber);
            Found = TRUE;
        }

        if (Found)
            return Highest + 1;
    }

    for (Device = 0; Device < PCI_MAX_DEVICES; Device++)
    {
        for (Function = 0; Function < PCI_MAX_FUNCTION; Function++)
        {
            ULONG Id = OslpReadPciConfig(0, Device, Function, 0x00);
            ULONG Header;

            if ((Id & 0xFFFF) == 0xFFFF)
            {
                if (Function == 0)
                    break;
                continue;
            }

            Found = TRUE;
            Header = (OslpReadPciConfig(0, Device, Function, 0x0C) >> 16) & 0xFF;

            /* A bridge covers buses up to its subordinate number */
            if ((Header & 0x7F) == PCI_BRIDGE_TYPE)
            {
                ULONG Buses = OslpReadPciConfig(0, Device, Function, 0x18);

                Highest = max(Highest, (Buses >> 16) & 0xFF);
            }

            if (Function == 0 && !(Header & 0x80))
                break;
        }
    }

    return Found ? Highest + 1 : 0;
}

static
VOID
OslpAddPciBuses(
    _In_ PCONFIGURATION_COMPONENT_DATA System)
{
    ULONG Buses = OslpCountPciBuses(), Bus, Size;

    for (Bus = 0; Bus < Buses; Bus++)
    {
        PCM_PARTIAL_RESOURCE_LIST List;

        if (Bus == 0)
        {
            PPCI_REGISTRY_INFO Info;

            List = OslpCreateResourceList(1, 1, 1, sizeof(PCI_REGISTRY_INFO), &Size);
            if (!List)
                return;

            List->PartialDescriptors[0].Type = CmResourceTypeDeviceSpecific;
            List->PartialDescriptors[0].ShareDisposition = CmResourceShareUndetermined;
            List->PartialDescriptors[0].u.DeviceSpecificData.DataSize = sizeof(PCI_REGISTRY_INFO);

            Info = (PPCI_REGISTRY_INFO)&List->PartialDescriptors[1];
            Info->MajorRevision = 3;
            Info->MinorRevision = 0;
            Info->NoBuses = (UCHAR)Buses;   /* 256 wraps to 0, the readers know */
            Info->HardwareMechanism = 1;
        }
        else
        {
            List = OslpCreateResourceList(0, 0, 0, 0, &Size);
            if (!List)
                return;
        }

        OslpCreateComponent(System, AdapterClass, MultiFunctionAdapter, 0, "PCI", List, Size);
    }

    TRACE("%lu PCI bus(es)\n", Buses);
}

/* Where the HAL and the ACPI driver find the root table */
static
VOID
OslpAddAcpiBios(
    _In_ PCONFIGURATION_COMPONENT_DATA System)
{
    PCM_PARTIAL_RESOURCE_LIST List;
    PACPI_BIOS_MULTI_NODE Node;
    ULONGLONG RootTable = BlAcpiGetRootTable();
    ULONG Size;

    if (!RootTable)
        return;

    List = OslpCreateResourceList(0, 0, 1, sizeof(ACPI_BIOS_MULTI_NODE), &Size);
    if (!List)
        return;

    List->PartialDescriptors[0].Type = CmResourceTypeDeviceSpecific;
    List->PartialDescriptors[0].ShareDisposition = CmResourceShareUndetermined;
    List->PartialDescriptors[0].u.DeviceSpecificData.DataSize = sizeof(ACPI_BIOS_MULTI_NODE);

    /* UEFI has no E820 map, the memory descriptors carry it */
    Node = (PACPI_BIOS_MULTI_NODE)&List->PartialDescriptors[1];
    Node->RsdtAddress.QuadPart = RootTable;
    Node->Count = 0;

    OslpCreateComponent(System, AdapterClass, MultiFunctionAdapter, 0, "ACPI BIOS", List, Size);
    OslLoaderBlock->Extension.AcpiTable = (PVOID)1;
}

VOID
OslBuildConfigurationTree(VOID)
{
    PCONFIGURATION_COMPONENT_DATA System, Internal;
    PCM_PARTIAL_RESOURCE_LIST List;
    ULONG Size;

    System = OslpCreateComponent(NULL, SystemClass, MaximumType, 0, "AT/AT COMPATIBLE", NULL, 0);
    if (!System)
        OslFatalError("Out of memory for the hardware tree.");

    /* Devices on no standard bus: the firmware framebuffer */
    List = OslpCreateResourceList(1, 1, 0, 0, &Size);
    Internal = OslpCreateComponent(System, AdapterClass, MultiFunctionAdapter, 0, "UEFI Internal", List, Size);
    if (Internal)
        OslpAddDisplayController(Internal);

    OslpAddPciBuses(System);
    OslpAddAcpiBios(System);

    OslLoaderBlock->LoaderBlock.ConfigurationRoot = System;
}

/* What the kernel matches disks with: MBR signature and checksum, GPT id, CD checksum */
VOID
OslBuildArcDiskInformation(VOID)
{
    PLIST_ENTRY Entry;

    for (Entry = BlDeviceGetList()->Flink; Entry != BlDeviceGetList(); Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);
        POSL_ARC_DISK Disk;

        if (Device->Kind != BlDeviceDisk && Device->Kind != BlDeviceCdRom)
            continue;

        Disk = BlMmAllocateHeap(sizeof(*Disk));
        if (!Disk)
            break;

        RtlStringCbCopyA(Disk->ArcName, sizeof(Disk->ArcName), Device->ArcName);
        Disk->Signature.ArcName = OslPaToVa(Disk->ArcName);
        Disk->Signature.Signature = Device->Signature;
        Disk->Signature.CheckSum = Device->CheckSum;
        Disk->Signature.ValidPartitionTable = Device->ValidPartitionTable;
        Disk->Signature.IsGpt = Device->IsGpt;
        if (Device->IsGpt)
            RtlCopyMemory(Disk->Signature.GptSignature, &Device->GptDiskId, sizeof(Disk->Signature.GptSignature));

        InsertTailList(&OslLoaderBlock->ArcDiskInformation.DiskSignatureListHead, &Disk->Signature.ListEntry);
    }
}

static
UCHAR
OslpChecksum(
    _In_reads_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length)
{
    UCHAR Sum = 0;

    while (Length--)
        Sum = (UCHAR)(Sum + *Data++);

    return (UCHAR)(0 - Sum);
}

/* No legacy BIOS area to scan under UEFI: give the kernel its own copy */
static
VOID
OslpCopySmbios(VOID)
{
    PUCHAR EntryPoint, Copy, Table;
    BOOLEAN Is3 = TRUE;
    ULONG EntryLength, TableSize;
    ULONGLONG TableAddress;

    EntryPoint = BlFwFindConfigurationTable(&OslpSmbios3TableGuid);
    if (!EntryPoint || !RtlEqualMemory(EntryPoint, "_SM3_", 5))
    {
        Is3 = FALSE;
        EntryPoint = BlFwFindConfigurationTable(&OslpSmbiosTableGuid);
        if (!EntryPoint || !RtlEqualMemory(EntryPoint, "_SM_", 4))
            return;
    }

    if (Is3)
    {
        PSMBIOS3_TABLE_HEADER Header = (PSMBIOS3_TABLE_HEADER)EntryPoint;

        EntryLength = Header->Length;
        TableAddress = Header->StructureTableAddress;
        TableSize = Header->StructureTableMaximumSize;
    }
    else
    {
        PSMBIOS_TABLE_HEADER Header = (PSMBIOS_TABLE_HEADER)EntryPoint;

        EntryLength = Header->Length;
        TableAddress = Header->StructureTableAddress;
        TableSize = Header->StructureTableLength;
    }

    if (EntryLength < 0x18 || EntryLength > 32 || !TableAddress ||
        !TableSize || TableSize > SMBIOS_MAX_TABLE_SIZE)
    {
        WARN("Unusable SMBIOS entry point\n");
        return;
    }

    Copy = BlMmAllocateMemory(32 + TableSize, LoaderFirmwarePermanent);
    if (!Copy)
        return;

    Table = Copy + 32;
    RtlZeroMemory(Copy, 32);
    RtlCopyMemory(Copy, EntryPoint, EntryLength);
    RtlCopyMemory(Table, (PVOID)(ULONG_PTR)TableAddress, TableSize);

    if (Is3)
    {
        PSMBIOS3_TABLE_HEADER Header = (PSMBIOS3_TABLE_HEADER)Copy;

        Header->StructureTableAddress = (ULONG_PTR)Table;
        Header->Checksum = 0;
        Header->Checksum = OslpChecksum(Copy, EntryLength);
    }
    else
    {
        PSMBIOS_TABLE_HEADER Header = (PSMBIOS_TABLE_HEADER)Copy;

        Header->StructureTableAddress = (ULONG)(ULONG_PTR)Table;
        Header->IntermediateChecksum = 0;
        Header->IntermediateChecksum = OslpChecksum(Copy + 0x10, 0x0F);
        Header->Checksum = 0;
        Header->Checksum = OslpChecksum(Copy, EntryLength);
    }

    OslLoaderBlock->Extension.SMBiosEPSHeader = OslPaToVa(Copy);
    TRACE("SMBIOS %s, %lu bytes\n", Is3 ? "3.x" : "2.x", TableSize);
}

/* Booted from a Ventoy stick: where the image lives, for the kernel to map it again */
static
VOID
OslpCopyVentoyParameters(VOID)
{
    VENTOY_OS_PARAM Parameters;
    PVENTOY_IMAGE_LOCATION Location;
    PVENTOY_HANDOFF Handoff;
    ULONG Size = sizeof(Parameters), Length;

    if (!NT_SUCCESS(BlFwGetVariable(VENTOY_OS_PARAM_VARIABLE, &OslpVentoyGuid, &Parameters, &Size, NULL)) ||
        Size != sizeof(Parameters) || !VentoyIsValidOsParam(&Parameters))
    {
        return;
    }

    Location = (PVENTOY_IMAGE_LOCATION)(ULONG_PTR)Parameters.ImageLocationAddress;
    if (!VentoyIsValidLocation(Location, Parameters.ImageLocationLength))
    {
        WARN("Ventoy location table is invalid\n");
        return;
    }

    Length = VENTOY_LOCATION_SIZE(Location->RegionCount);
    Handoff = BlMmAllocateMemory(FIELD_OFFSET(VENTOY_HANDOFF, Location) + Length, LoaderRegistryData);
    if (!Handoff)
        return;

    Handoff->Size = FIELD_OFFSET(VENTOY_HANDOFF, Location) + Length;
    RtlCopyMemory(&Handoff->OsParam, &Parameters, sizeof(Parameters));
    RtlCopyMemory(&Handoff->Location, Location, Length);

    OslLoaderBlock->Extension.VentoyParam = OslPaToVa(Handoff);
    TRACE("Ventoy image %s, %lu region(s)\n", Parameters.ImagePath, Location->RegionCount);
}

VOID
OslCollectFirmwareData(VOID)
{
    OslpCopySmbios();
    OslpCopyVentoyParameters();
}

/* EOF */
