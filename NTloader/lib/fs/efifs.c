/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Files through the firmware's Simple File System protocol
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(FILESYSTEM);

/* FUNCTIONS ******************************************************************/

static
NTSTATUS
BlpEfiFsMount(
    _Inout_ PBL_VOLUME Volume)
{
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *FileSystem;
    EFI_FILE_PROTOCOL *Root;
    EFI_STATUS Status;

    if (!NT_SUCCESS(BlFwGetProtocol(Volume->Handle,
                                    &BlpSimpleFileSystemProtocolGuid,
                                    (PVOID *)&FileSystem)))
    {
        return STATUS_UNRECOGNIZED_VOLUME;
    }

    Status = FileSystem->OpenVolume(FileSystem, &Root);
    if (EFI_ERROR(Status))
        return EfiStatusToNtStatus(Status);

    /* The root stays open for the life of the loader */
    Volume->FsContext = Root;
    return STATUS_SUCCESS;
}

static
NTSTATUS
BlpEfiFsOpen(
    _In_ PBL_VOLUME Volume,
    _In_z_ PCSTR Path,
    _Inout_ PBL_FILE File)
{
    EFI_FILE_PROTOCOL *Root = Volume->FsContext;
    EFI_FILE_PROTOCOL *Handle;
    UCHAR InfoBuffer[sizeof(EFI_FILE_INFO) + 512 * sizeof(CHAR16)];
    EFI_FILE_INFO *Info = (EFI_FILE_INFO *)InfoBuffer;
    WCHAR Name[BL_MAX_PATH];
    UINTN InfoSize = sizeof(InfoBuffer);
    EFI_STATUS Status;
    ULONG Index;

    BlStringToWide(Name, RTL_NUMBER_OF(Name), Path);
    for (Index = 0; Name[Index]; Index++)
    {
        if (Name[Index] == L'/')
            Name[Index] = L'\\';
    }

    Status = Root->Open(Root, &Handle, Name, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(Status))
        return EfiStatusToNtStatus(Status);

    Status = Handle->GetInfo(Handle, (EFI_GUID *)&BlpFileInfoGuid, &InfoSize, Info);
    if (EFI_ERROR(Status))
    {
        Handle->Close(Handle);
        return EfiStatusToNtStatus(Status);
    }

    File->FsContext = Handle;
    File->Size = Info->FileSize;
    File->Directory = (Info->Attribute & EFI_FILE_DIRECTORY) != 0;
    return STATUS_SUCCESS;
}

static
NTSTATUS
BlpEfiFsRead(
    _In_ PBL_FILE File,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG BytesRead)
{
    EFI_FILE_PROTOCOL *Handle = File->FsContext;
    UINTN Size = Length;
    EFI_STATUS Status;

    *BytesRead = 0;

    Status = Handle->SetPosition(Handle, Offset);
    if (EFI_ERROR(Status))
        return EfiStatusToNtStatus(Status);

    Status = Handle->Read(Handle, &Size, Buffer);
    if (EFI_ERROR(Status))
        return EfiStatusToNtStatus(Status);

    *BytesRead = (ULONG)Size;
    return STATUS_SUCCESS;
}

static
VOID
BlpEfiFsClose(
    _In_ PBL_FILE File)
{
    EFI_FILE_PROTOCOL *Handle = File->FsContext;

    Handle->Close(Handle);
}

const BL_FS_DRIVER BlpEfiFsDriver =
{
    "uefi",
    BlpEfiFsMount,
    BlpEfiFsOpen,
    BlpEfiFsRead,
    BlpEfiFsClose
};

/* EOF */
