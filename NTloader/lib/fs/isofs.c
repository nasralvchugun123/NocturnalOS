/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ISO 9660 file system, read only
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(FILESYSTEM);

/* GLOBALS ********************************************************************/

#define ISO_SECTOR_SIZE             2048
#define ISO_FIRST_DESCRIPTOR        16
#define ISO_MAX_DESCRIPTORS         32

#define ISO_TYPE_PRIMARY            1
#define ISO_TYPE_TERMINATOR         255

#define ISO_FLAG_DIRECTORY          0x02

/* Directory record layout */
#define ISO_DR_LENGTH               0
#define ISO_DR_EXTENT               2
#define ISO_DR_SIZE                 10
#define ISO_DR_FLAGS                25
#define ISO_DR_NAME_LENGTH          32
#define ISO_DR_NAME                 33
#define ISO_DR_MIN_LENGTH           34

/* Primary volume descriptor layout */
#define ISO_PVD_BLOCK_SIZE          128
#define ISO_PVD_ROOT_RECORD         156

/*
 * Loading a system looks up a hundred files in the same few directories,
 * and every request to an optical drive costs milliseconds: keep the
 * directories we walked in memory.
 */
#define ISO_DIRECTORY_CACHE         8
#define ISO_MAX_DIRECTORY_SIZE      (1024 * 1024)

typedef struct _ISO_DIRECTORY
{
    ULONG Extent;
    ULONG Size;
    ULONG LastUse;
    PUCHAR Data;
} ISO_DIRECTORY, *PISO_DIRECTORY;

typedef struct _ISO_VOLUME
{
    ULONG BlockSize;
    ULONG RootExtent;
    ULONG RootSize;
    ULONG UseCounter;
    ISO_DIRECTORY Cache[ISO_DIRECTORY_CACHE];
} ISO_VOLUME, *PISO_VOLUME;

/* BL_FILE::FsData */
#define ISO_FILE_EXTENT(File)       ((File)->FsData[0])

/* FUNCTIONS ******************************************************************/

static
NTSTATUS
BlpIsoFsMount(
    _Inout_ PBL_VOLUME Volume)
{
    PUCHAR Sector;
    PISO_VOLUME Iso;
    ULONG Index;
    NTSTATUS Status = STATUS_UNRECOGNIZED_VOLUME;

    if (!Volume->Device)
        return STATUS_UNRECOGNIZED_VOLUME;

    Sector = BlMmAllocateMemory(ISO_SECTOR_SIZE, LoaderFirmwareTemporary);
    if (!Sector)
        return STATUS_NO_MEMORY;

    for (Index = ISO_FIRST_DESCRIPTOR; Index < ISO_FIRST_DESCRIPTOR + ISO_MAX_DESCRIPTORS; Index++)
    {
        if (!NT_SUCCESS(BlDeviceRead(Volume->Device, (ULONGLONG)Index * ISO_SECTOR_SIZE,
                                     Sector, ISO_SECTOR_SIZE)))
        {
            break;
        }

        if (!RtlEqualMemory(Sector + 1, "CD001", 5) || Sector[0] == ISO_TYPE_TERMINATOR)
            break;

        if (Sector[0] != ISO_TYPE_PRIMARY)
            continue;

        Iso = BlMmAllocateHeap(sizeof(*Iso));
        if (!Iso)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }

        Iso->BlockSize = *(PUSHORT)(Sector + ISO_PVD_BLOCK_SIZE);
        Iso->RootExtent = *(PULONG)(Sector + ISO_PVD_ROOT_RECORD + ISO_DR_EXTENT);
        Iso->RootSize = *(PULONG)(Sector + ISO_PVD_ROOT_RECORD + ISO_DR_SIZE);

        if (Iso->BlockSize != ISO_SECTOR_SIZE || Iso->RootExtent == 0)
        {
            BlMmFreeHeap(Iso);
            break;
        }

        Volume->FsContext = Iso;
        Status = STATUS_SUCCESS;
        break;
    }

    BlMmFreeMemory(Sector);
    return Status;
}

/* Case insensitive, the ";1" version and a lone trailing dot are not part of the name */
static
BOOLEAN
BlpIsoNameMatches(
    _In_reads_(RecordLength) PCSTR RecordName,
    _In_ ULONG RecordLength,
    _In_reads_(NameLength) PCSTR Name,
    _In_ ULONG NameLength)
{
    ULONG Index;

    for (Index = 0; Index < RecordLength; Index++)
    {
        if (RecordName[Index] == ';')
            break;
    }
    RecordLength = Index;

    if (RecordLength && RecordName[RecordLength - 1] == '.')
        RecordLength--;

    if (RecordLength != NameLength)
        return FALSE;

    return _strnicmp(RecordName, Name, NameLength) == 0;
}

static
PUCHAR
BlpIsoGetDirectory(
    _In_ PBL_VOLUME Volume,
    _In_ ULONG Extent,
    _In_ ULONG Size)
{
    PISO_VOLUME Iso = Volume->FsContext;
    PISO_DIRECTORY Slot = &Iso->Cache[0];
    ULONG Index, Bytes;
    PUCHAR Data;

    for (Index = 0; Index < ISO_DIRECTORY_CACHE; Index++)
    {
        PISO_DIRECTORY Entry = &Iso->Cache[Index];

        if (Entry->Data && Entry->Extent == Extent)
        {
            Entry->LastUse = ++Iso->UseCounter;
            return Entry->Data;
        }

        if (!Entry->Data || Entry->LastUse < Slot->LastUse)
            Slot = Entry;
    }

    if (Size == 0 || Size > ISO_MAX_DIRECTORY_SIZE)
        return NULL;

    Bytes = (ULONG)BL_ALIGN_UP(Size, ISO_SECTOR_SIZE);
    Data = BlMmAllocateMemory(Bytes, LoaderFirmwareTemporary);
    if (!Data)
        return NULL;

    if (!NT_SUCCESS(BlDeviceRead(Volume->Device, (ULONGLONG)Extent * ISO_SECTOR_SIZE, Data, Bytes)))
    {
        BlMmFreeMemory(Data);
        return NULL;
    }

    if (Slot->Data)
        BlMmFreeMemory(Slot->Data);

    Slot->Extent = Extent;
    Slot->Size = Bytes;
    Slot->Data = Data;
    Slot->LastUse = ++Iso->UseCounter;
    return Data;
}

static
NTSTATUS
BlpIsoFindEntry(
    _In_ PBL_VOLUME Volume,
    _In_ ULONG DirectoryExtent,
    _In_ ULONG DirectorySize,
    _In_reads_(NameLength) PCSTR Name,
    _In_ ULONG NameLength,
    _Out_ PULONG Extent,
    _Out_ PULONG Size,
    _Out_ PBOOLEAN Directory)
{
    PUCHAR Data, Sector;
    ULONG Offset, Position;

    Data = BlpIsoGetDirectory(Volume, DirectoryExtent, DirectorySize);
    if (!Data)
        return STATUS_IO_DEVICE_ERROR;

    for (Offset = 0; Offset < DirectorySize; Offset += ISO_SECTOR_SIZE)
    {
        Sector = Data + Offset;

        /* Records never straddle sectors, a zero length pads to the next one */
        for (Position = 0; Position + ISO_DR_MIN_LENGTH <= ISO_SECTOR_SIZE; )
        {
            PUCHAR Record = Sector + Position;
            ULONG Length = Record[ISO_DR_LENGTH];
            ULONG NameBytes = Record[ISO_DR_NAME_LENGTH];

            if (Length == 0)
                break;

            if (Length < ISO_DR_MIN_LENGTH || Position + Length > ISO_SECTOR_SIZE ||
                ISO_DR_NAME + NameBytes > Length)
            {
                break;
            }

            /* Skip "." and ".." (single 0 or 1 byte names) */
            if (!(NameBytes == 1 && Record[ISO_DR_NAME] <= 1) &&
                BlpIsoNameMatches((PCSTR)Record + ISO_DR_NAME, NameBytes, Name, NameLength))
            {
                *Extent = *(PULONG)(Record + ISO_DR_EXTENT);
                *Size = *(PULONG)(Record + ISO_DR_SIZE);
                *Directory = (Record[ISO_DR_FLAGS] & ISO_FLAG_DIRECTORY) != 0;
                return STATUS_SUCCESS;
            }

            Position += Length;
        }
    }

    return STATUS_OBJECT_NAME_NOT_FOUND;
}
static
NTSTATUS
BlpIsoFsOpen(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path,
    _Inout_ PBL_FILE File)
{
    PISO_VOLUME Iso = Volume->FsContext;
    ULONG Extent = Iso->RootExtent;
    ULONG Size = Iso->RootSize;
    BOOLEAN Directory = TRUE;
    NTSTATUS Status;

    while (*Path)
    {
        PCSTR End;

        while (*Path == '\\' || *Path == '/')
            Path++;
        if (!*Path)
            break;

        if (!Directory)
            return STATUS_OBJECT_PATH_NOT_FOUND;

        for (End = Path; *End && *End != '\\' && *End != '/'; End++);

        Status = BlpIsoFindEntry(Volume, Extent, Size, Path, (ULONG)(End - Path),
                                 &Extent, &Size, &Directory);
        if (!NT_SUCCESS(Status))
            return Status;

        Path = End;
    }

    ISO_FILE_EXTENT(File) = Extent;
    File->Size = Size;
    File->Directory = Directory;
    return STATUS_SUCCESS;
}

static
NTSTATUS
BlpIsoFsRead(
    _In_ PBL_FILE File,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    NTSTATUS Status;

    *BytesRead = 0;

    Status = BlDeviceRead(File->Volume->Device,
                          ISO_FILE_EXTENT(File) * ISO_SECTOR_SIZE + Offset,
                          Buffer,
                          Length);
    if (NT_SUCCESS(Status))
        *BytesRead = Length;

    return Status;
}

static
VOID
BlpIsoFsClose(
    _In_ PBL_FILE File)
{
    UNREFERENCED_PARAMETER(File);
}

const BL_FS_DRIVER BlpIsoFsDriver =
{
    "iso9660",
    BlpIsoFsMount,
    BlpIsoFsOpen,
    BlpIsoFsRead,
    BlpIsoFsClose
};

/* EOF */
