/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Block devices: disks, partitions and optical drives
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(DISK);

/* GLOBALS ********************************************************************/

#define BL_BOUNCE_SIZE          (64 * 1024)
#define BL_MAX_TRANSFER         (8 * 1024 * 1024)

#define MBR_SIGNATURE_OFFSET    0x1B8
#define MBR_PARTITION_OFFSET    0x1BE
#define MBR_BOOT_SIGNATURE      0xAA55
#define MBR_TYPE_GPT_PROTECTIVE 0xEE

#define GPT_HEADER_SIGNATURE    0x5452415020494645ULL  /* "EFI PART" */
#define GPT_DISK_GUID_OFFSET    56

#define ISO_PVD_OFFSET          0x8000
#define ISO_SECTOR_SIZE         2048

static LIST_ENTRY BlpDeviceList = { &BlpDeviceList, &BlpDeviceList };
static PUCHAR BlpBounceBuffer;

/* FUNCTIONS ******************************************************************/

PLIST_ENTRY
BlDeviceGetList(VOID)
{
    return &BlpDeviceList;
}

PBL_BLOCK_DEVICE
BlDeviceFromHandle(
    _In_ EFI_HANDLE Handle)
{
    PLIST_ENTRY Entry;

    for (Entry = BlpDeviceList.Flink; Entry != &BlpDeviceList; Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);

        if (Device->Handle == Handle)
            return Device;
    }

    return NULL;
}

PBL_BLOCK_DEVICE
BlDeviceFromDevicePath(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
    PLIST_ENTRY Entry;
    ULONG Size = BlDevicePathSize(DevicePath);

    for (Entry = BlpDeviceList.Flink; Entry != &BlpDeviceList; Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);

        if (Device->DevicePath &&
            BlDevicePathSize(Device->DevicePath) == Size &&
            RtlEqualMemory(Device->DevicePath, DevicePath, Size))
        {
            return Device;
        }
    }

    return NULL;
}

static
NTSTATUS
BlpDeviceReadBlocks(
    _In_ PBL_BLOCK_DEVICE Device,
    _In_ ULONGLONG Lba,
    _Out_ PVOID Buffer,
    _In_ ULONG Length)
{
    EFI_STATUS Status;

    Status = Device->BlockIo->ReadBlocks(Device->BlockIo, Device->MediaId, Lba, Length, Buffer);
    if (Status == EFI_MEDIA_CHANGED)
    {
        /* USB sticks and CDs report this once after a reset, take the new id */
        Device->MediaId = Device->BlockIo->Media->MediaId;
        Status = Device->BlockIo->ReadBlocks(Device->BlockIo, Device->MediaId, Lba, Length, Buffer);
    }

    if (EFI_ERROR(Status))
    {
        WARN("ReadBlocks(%s, lba %I64u, %lu bytes) failed: 0x%Ix\n",
             Device->ArcName, Lba, Length, Status);
        return EfiStatusToNtStatus(Status);
    }

    return STATUS_SUCCESS;
}

NTSTATUS
BlDeviceRead(
    _In_ PBL_BLOCK_DEVICE Device,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    ULONG BlockSize = Device->BlockSize;
    PUCHAR Output = Buffer;
    NTSTATUS Status;

    if (Length == 0)
        return STATUS_SUCCESS;

    if (Offset + Length > (Device->BlockCount * BlockSize))
        return STATUS_END_OF_FILE;

    while (Length)
    {
        ULONG Chunk;
        ULONG Skip = (ULONG)(Offset % BlockSize);
        BOOLEAN Aligned = (Device->IoAlign <= 1) ||
                          (((ULONG_PTR)Output & (Device->IoAlign - 1)) == 0);

        if (Skip == 0 && Length >= BlockSize && Aligned)
        {
            /* Straight into the caller's buffer, whole blocks only */
            Chunk = min(Length, BL_MAX_TRANSFER);
            Chunk -= Chunk % BlockSize;

            Status = BlpDeviceReadBlocks(Device, Offset / BlockSize, Output, Chunk);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        else
        {
            ULONG Window;

            if (!BlpBounceBuffer)
            {
                BlpBounceBuffer = BlMmAllocateMemory(BL_BOUNCE_SIZE, LoaderFirmwareTemporary);
                if (!BlpBounceBuffer)
                    return STATUS_NO_MEMORY;
            }

            /* Partial head or tail, or an unaligned buffer: go through the bounce buffer */
            Window = min(BL_BOUNCE_SIZE, (ULONG)BL_ALIGN_UP((ULONGLONG)Skip + Length, BlockSize));
            Window -= Window % BlockSize;
            if (Window == 0)
                return STATUS_INVALID_PARAMETER;

            Status = BlpDeviceReadBlocks(Device, Offset / BlockSize, BlpBounceBuffer, Window);
            if (!NT_SUCCESS(Status))
                return Status;

            Chunk = min(Length, Window - Skip);
            RtlCopyMemory(Output, BlpBounceBuffer + Skip, Chunk);
        }

        Output += Chunk;
        Offset += Chunk;
        Length -= Chunk;
    }

    return STATUS_SUCCESS;
}

static
BOOLEAN
BlpDevicePathHasUsb(
    _In_ EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
    EFI_DEVICE_PATH_PROTOCOL *Node;

    for (Node = DevicePath; !BlDevicePathIsEnd(Node); Node = BlDevicePathNextNode(Node))
    {
        if (Node->Type == MESSAGING_DEVICE_PATH &&
            (Node->SubType == MSG_USB_DP ||
             Node->SubType == MSG_USB_CLASS_DP ||
             Node->SubType == MSG_USB_WWID_DP))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/* What the kernel needs to match this disk again: MBR signature and checksum, GPT id */
static
VOID
BlpDeviceIdentifyDisk(
    _Inout_ PBL_BLOCK_DEVICE Disk)
{
    PUCHAR Sector;
    PULONG Words;
    ULONG Sum = 0, Index;
    USHORT BootSignature;
    BOOLEAN Protective = FALSE;

    if (Disk->BlockSize < 512 || Disk->BlockSize > EFI_PAGE_SIZE)
        return;

    Sector = BlMmAllocateMemory(EFI_PAGE_SIZE, LoaderFirmwareTemporary);
    if (!Sector)
        return;

    if (NT_SUCCESS(BlpDeviceReadBlocks(Disk, 0, Sector, Disk->BlockSize)))
    {
        /* The kernel sums the first 512 bytes of sector 0 */
        Words = (PULONG)Sector;
        for (Index = 0; Index < 512 / sizeof(ULONG); Index++)
            Sum += Words[Index];

        Disk->CheckSum = ~Sum + 1;
        Disk->Signature = *(PULONG)(Sector + MBR_SIGNATURE_OFFSET);
        BootSignature = *(PUSHORT)(Sector + 510);
        Disk->ValidPartitionTable = (BootSignature == MBR_BOOT_SIGNATURE);

        for (Index = 0; Index < 4; Index++)
        {
            if (Sector[MBR_PARTITION_OFFSET + Index * 16 + 4] == MBR_TYPE_GPT_PROTECTIVE)
                Protective = TRUE;
        }

        if (Disk->ValidPartitionTable && Protective &&
            NT_SUCCESS(BlpDeviceReadBlocks(Disk, 1, Sector, Disk->BlockSize)) &&
            *(PULONGLONG)Sector == GPT_HEADER_SIGNATURE)
        {
            Disk->IsGpt = TRUE;
            RtlCopyMemory(&Disk->GptDiskId, Sector + GPT_DISK_GUID_OFFSET, sizeof(GUID));
        }
    }

    BlMmFreeMemory(Sector);
}

/* Optical media are matched on the checksum of the volume descriptor sector */
static
VOID
BlpDeviceIdentifyCdRom(
    _Inout_ PBL_BLOCK_DEVICE CdRom)
{
    PULONG Words;
    ULONG Sum = 0, Index;

    Words = BlMmAllocateMemory(ISO_SECTOR_SIZE, LoaderFirmwareTemporary);
    if (!Words)
        return;

    if (NT_SUCCESS(BlDeviceRead(CdRom, ISO_PVD_OFFSET, Words, ISO_SECTOR_SIZE)))
    {
        for (Index = 0; Index < ISO_SECTOR_SIZE / sizeof(ULONG); Index++)
            Sum += Words[Index];

        CdRom->CheckSum = ~Sum + 1;
    }

    BlMmFreeMemory(Words);
}

static
PBL_BLOCK_DEVICE
BlpDeviceFindParent(
    _In_ PBL_BLOCK_DEVICE Partition)
{
    PLIST_ENTRY Entry;
    PBL_BLOCK_DEVICE Best = NULL;
    ULONG BestSize = 0;

    for (Entry = BlpDeviceList.Flink; Entry != &BlpDeviceList; Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);
        ULONG Size;

        if (Device == Partition || !Device->DevicePath ||
            (Device->Kind != BlDeviceDisk && Device->Kind != BlDeviceCdRom))
        {
            continue;
        }

        if (!BlDevicePathIsPrefix(Device->DevicePath, Partition->DevicePath))
            continue;

        Size = BlDevicePathSize(Device->DevicePath);
        if (Size > BestSize)
        {
            Best = Device;
            BestSize = Size;
        }
    }

    return Best;
}

NTSTATUS
BlDeviceEnumerate(VOID)
{
    EFI_HANDLE *Handles;
    ULONG Count, Index;
    ULONG DiskNumber = 0, CdRomNumber = 0;
    PLIST_ENTRY Entry;
    NTSTATUS Status;

    /* Rebuilt from scratch, firmware may have connected more since */
    while (!IsListEmpty(&BlpDeviceList))
    {
        Entry = RemoveHeadList(&BlpDeviceList);
        BlMmFreeHeap(CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry));
    }

    Status = BlFwLocateHandles(&BlpBlockIoProtocolGuid, &Handles, &Count);
    if (!NT_SUCCESS(Status))
        return Status;

    for (Index = 0; Index < Count; Index++)
    {
        EFI_BLOCK_IO_PROTOCOL *BlockIo;
        EFI_DEVICE_PATH_PROTOCOL *Last;
        PBL_BLOCK_DEVICE Device;

        if (!NT_SUCCESS(BlFwGetProtocol(Handles[Index], &BlpBlockIoProtocolGuid, (PVOID *)&BlockIo)))
            continue;

        if (!BlockIo->Media || !BlockIo->Media->MediaPresent ||
            BlockIo->Media->BlockSize == 0 || BlockIo->Media->LastBlock == 0)
        {
            continue;
        }

        Device = BlMmAllocateHeap(sizeof(*Device));
        if (!Device)
            break;

        Device->Handle = Handles[Index];
        Device->BlockIo = BlockIo;
        Device->DevicePath = BlFwGetDevicePath(Handles[Index]);
        Device->MediaId = BlockIo->Media->MediaId;
        Device->BlockSize = BlockIo->Media->BlockSize;
        Device->IoAlign = BlockIo->Media->IoAlign;
        Device->BlockCount = BlockIo->Media->LastBlock + 1;
        Device->Removable = BlockIo->Media->RemovableMedia;
        Device->Usb = Device->DevicePath ? BlpDevicePathHasUsb(Device->DevicePath) : FALSE;

        Last = Device->DevicePath ? BlDevicePathLastNode(Device->DevicePath) : NULL;

        if (BlockIo->Media->LogicalPartition)
        {
            Device->Kind = BlDevicePartition;

            if (Last && Last->Type == MEDIA_DEVICE_PATH && Last->SubType == MEDIA_HARDDRIVE_DP)
            {
                HARDDRIVE_DEVICE_PATH *HardDrive = (HARDDRIVE_DEVICE_PATH *)Last;

                Device->PartitionNumber = HardDrive->PartitionNumber;
                if (HardDrive->SignatureType == SIGNATURE_TYPE_GUID)
                    RtlCopyMemory(&Device->PartitionGuid, HardDrive->Signature, sizeof(GUID));
            }
            else if (Last && Last->Type == MEDIA_DEVICE_PATH && Last->SubType == MEDIA_CDROM_DP)
            {
                Device->Kind = BlDeviceCdRomPartition;
            }
        }
        else
        {
            Device->Kind = (Device->BlockSize == ISO_SECTOR_SIZE) ? BlDeviceCdRom : BlDeviceDisk;
        }

        InsertTailList(&BlpDeviceList, &Device->ListEntry);
    }

    BlFwFreePool(Handles);

    /* Whole devices first: numbering and identification */
    for (Entry = BlpDeviceList.Flink; Entry != &BlpDeviceList; Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);

        if (Device->Kind == BlDeviceDisk)
        {
            Device->ArcNumber = DiskNumber++;
            RtlStringCbPrintfA(Device->ArcName, sizeof(Device->ArcName),
                               "multi(0)disk(0)rdisk(%lu)", Device->ArcNumber);
            BlpDeviceIdentifyDisk(Device);
        }
        else if (Device->Kind == BlDeviceCdRom)
        {
            Device->ArcNumber = CdRomNumber++;
            RtlStringCbPrintfA(Device->ArcName, sizeof(Device->ArcName),
                               "multi(0)disk(0)cdrom(%lu)", Device->ArcNumber);
            BlpDeviceIdentifyCdRom(Device);
        }
    }

    /* Then partitions, named after their disk */
    for (Entry = BlpDeviceList.Flink; Entry != &BlpDeviceList; Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);

        if (Device->Kind != BlDevicePartition && Device->Kind != BlDeviceCdRomPartition)
            continue;

        Device->Parent = Device->DevicePath ? BlpDeviceFindParent(Device) : NULL;
        if (!Device->Parent)
        {
            RtlStringCbCopyA(Device->ArcName, sizeof(Device->ArcName), "multi(0)disk(0)");
            continue;
        }

        if (Device->Kind == BlDeviceCdRomPartition)
        {
            /* The El Torito image is the CD as far as the kernel is concerned */
            RtlStringCbCopyA(Device->ArcName, sizeof(Device->ArcName), Device->Parent->ArcName);
        }
        else
        {
            RtlStringCbPrintfA(Device->ArcName, sizeof(Device->ArcName), "%spartition(%lu)",
                               Device->Parent->ArcName, Device->PartitionNumber);
        }
    }

#if DBG
    for (Entry = BlpDeviceList.Flink; Entry != &BlpDeviceList; Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);

        TRACE("%-40s %4lu B x %10I64u%s%s%s sig %08lx\n",
              Device->ArcName, Device->BlockSize, Device->BlockCount,
              Device->Removable ? " removable" : "",
              Device->Usb ? " usb" : "",
              Device->IsGpt ? " gpt" : "",
              Device->Signature);
    }
#endif

    return STATUS_SUCCESS;
}

/* EOF */
