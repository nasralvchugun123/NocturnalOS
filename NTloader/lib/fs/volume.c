/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Volumes and files on top of the file system drivers
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(FILESYSTEM);

/* GLOBALS ********************************************************************/

/* Large reads in one go are fast, but some firmware drivers choke on huge ones */
#define BL_FILE_READ_CHUNK      (4 * 1024 * 1024)

static LIST_ENTRY BlpVolumeList = { &BlpVolumeList, &BlpVolumeList };

/* Tried in this order: what the firmware mounts, then our own drivers */
static const BL_FS_DRIVER * const BlpFsDrivers[] =
{
    &BlpEfiFsDriver,
    &BlpIsoFsDriver,
};

/* FUNCTIONS ******************************************************************/

PLIST_ENTRY
BlVolumeGetList(VOID)
{
    return &BlpVolumeList;
}

/*
 * The kernel needs the name of the file system driver that can mount the
 * boot volume to put it in the boot driver list. Firmware does not say what
 * it mounted, so look at the boot sector.
 */
static
PCWSTR
BlpVolumeDetectFileSystem(
    _In_ PBL_VOLUME Volume)
{
    PUCHAR Sector;
    PCWSTR Name = L"fastfat";

    if (Volume->Driver == &BlpIsoFsDriver)
        return L"cdfs";

    if (!Volume->Device)
        return Name;

    Sector = BlMmAllocateMemory(EFI_PAGE_SIZE, LoaderFirmwareTemporary);
    if (!Sector)
        return Name;

    if (NT_SUCCESS(BlDeviceRead(Volume->Device, 0, Sector, 512)))
    {
        if (RtlEqualMemory(Sector + 3, "NTFS    ", 8))
            Name = L"ntfs";
        else if (RtlEqualMemory(Sector + 3, "EXFAT   ", 8))
            Name = L"exfat";
    }

    if (Name[0] == L'f' &&
        NT_SUCCESS(BlDeviceRead(Volume->Device, 0x10040, Sector, 8)) &&
        RtlEqualMemory(Sector, "_BHRfS_M", 8))
    {
        Name = L"btrfs";
    }

    BlMmFreeMemory(Sector);
    return Name;
}

NTSTATUS
BlVolumeOpen(
    _In_ EFI_HANDLE Handle,
    _Out_ PBL_VOLUME *Volume)
{
    PLIST_ENTRY Entry;
    PBL_VOLUME NewVolume;
    ULONG Index;

    *Volume = NULL;

    for (Entry = BlpVolumeList.Flink; Entry != &BlpVolumeList; Entry = Entry->Flink)
    {
        PBL_VOLUME Existing = CONTAINING_RECORD(Entry, BL_VOLUME, ListEntry);

        if (Existing->Handle == Handle)
        {
            *Volume = Existing;
            return STATUS_SUCCESS;
        }
    }

    NewVolume = BlMmAllocateHeap(sizeof(*NewVolume));
    if (!NewVolume)
        return STATUS_NO_MEMORY;

    NewVolume->Handle = Handle;
    NewVolume->Device = BlDeviceFromHandle(Handle);

    for (Index = 0; Index < RTL_NUMBER_OF(BlpFsDrivers); Index++)
    {
        NewVolume->Driver = BlpFsDrivers[Index];
        if (NT_SUCCESS(NewVolume->Driver->Mount(NewVolume)))
            break;
        NewVolume->Driver = NULL;
    }

    if (!NewVolume->Driver)
    {
        BlMmFreeHeap(NewVolume);
        return STATUS_UNRECOGNIZED_VOLUME;
    }

    NewVolume->BootFileSystem = BlpVolumeDetectFileSystem(NewVolume);
    InsertTailList(&BlpVolumeList, &NewVolume->ListEntry);

    TRACE("Volume %s mounted by %s (%S)\n",
          NewVolume->Device ? NewVolume->Device->ArcName : "?",
          NewVolume->Driver->Name,
          NewVolume->BootFileSystem);

    *Volume = NewVolume;
    return STATUS_SUCCESS;
}

/* Every volume the firmware or our drivers can read */
NTSTATUS
BlVolumeEnumerate(VOID)
{
    EFI_HANDLE *Handles;
    ULONG Count, Index;
    PLIST_ENTRY Entry;
    PBL_VOLUME Volume;

    if (NT_SUCCESS(BlFwLocateHandles(&BlpSimpleFileSystemProtocolGuid, &Handles, &Count)))
    {
        for (Index = 0; Index < Count; Index++)
            BlVolumeOpen(Handles[Index], &Volume);

        BlFwFreePool(Handles);
    }

    /* Optical media: the firmware only mounts the El Torito image */
    for (Entry = BlDeviceGetList()->Flink; Entry != BlDeviceGetList(); Entry = Entry->Flink)
    {
        PBL_BLOCK_DEVICE Device = CONTAINING_RECORD(Entry, BL_BLOCK_DEVICE, ListEntry);

        if (Device->Kind == BlDeviceCdRom || (Device->Kind == BlDeviceDisk && Device->Removable))
            BlVolumeOpen(Device->Handle, &Volume);
    }

    return STATUS_SUCCESS;
}

NTSTATUS
BlFileOpen(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path,
    _Out_ PBL_FILE *File)
{
    PBL_FILE NewFile;
    NTSTATUS Status;

    *File = NULL;

    NewFile = BlMmAllocateHeap(sizeof(*NewFile));
    if (!NewFile)
        return STATUS_NO_MEMORY;

    NewFile->Volume = Volume;
    Status = Volume->Driver->Open(Volume, Path, NewFile);
    if (!NT_SUCCESS(Status))
    {
        BlMmFreeHeap(NewFile);
        return Status;
    }

    *File = NewFile;
    return STATUS_SUCCESS;
}

NTSTATUS
BlFileRead(
    _In_ PBL_FILE File,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_opt_ PULONG BytesRead)
{
    ULONG Done;
    NTSTATUS Status;

    if (Offset >= File->Size)
        Length = 0;
    else if (Offset + Length > File->Size)
        Length = (ULONG)(File->Size - Offset);

    Status = Length ? File->Volume->Driver->Read(File, Offset, Buffer, Length, &Done) : STATUS_SUCCESS;
    if (!Length)
        Done = 0;

    if (BytesRead)
        *BytesRead = NT_SUCCESS(Status) ? Done : 0;

    return Status;
}

VOID
BlFileClose(
    _In_ PBL_FILE File)
{
    File->Volume->Driver->Close(File);
    BlMmFreeHeap(File);
}

BOOLEAN
BlFileExists(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path)
{
    PBL_FILE File;

    if (!NT_SUCCESS(BlFileOpen(Volume, Path, &File)))
        return FALSE;

    BlFileClose(File);
    return TRUE;
}

NTSTATUS
BlFileReadAll(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path,
    _In_ TYPE_OF_MEMORY MemoryType,
    _Out_ PVOID *Buffer,
    _Out_ PULONG Size)
{
    PBL_FILE File;
    PUCHAR Data;
    ULONG FileSize, Offset, Chunk, Done;
    NTSTATUS Status;

    *Buffer = NULL;
    *Size = 0;

    Status = BlFileOpen(Volume, Path, &File);
    if (!NT_SUCCESS(Status))
        return Status;

    if (File->Directory || File->Size > 0x7FFFFFFF)
    {
        BlFileClose(File);
        return STATUS_FILE_IS_A_DIRECTORY;
    }

    FileSize = (ULONG)File->Size;

    /* Whole pages, zero filled past the end */
    Data = BlMmAllocateMemory(max(FileSize, 1), MemoryType);
    if (!Data)
    {
        BlFileClose(File);
        return STATUS_NO_MEMORY;
    }

    for (Offset = 0; Offset < FileSize; Offset += Done)
    {
        Chunk = min(FileSize - Offset, BL_FILE_READ_CHUNK);
        Status = BlFileRead(File, Offset, Data + Offset, Chunk, &Done);
        if (NT_SUCCESS(Status) && Done == 0)
            Status = STATUS_END_OF_FILE;
        if (!NT_SUCCESS(Status))
        {
            ERR("Reading %s failed at %lu: 0x%lx\n", Path, Offset, Status);
            BlFileClose(File);
            BlMmFreeMemory(Data);
            return Status;
        }
    }

    RtlZeroMemory(Data + FileSize, (BL_PAGES(max(FileSize, 1)) << EFI_PAGE_SHIFT) - FileSize);
    BlFileClose(File);

    *Buffer = Data;
    *Size = FileSize;
    return STATUS_SUCCESS;
}

/* EOF */
