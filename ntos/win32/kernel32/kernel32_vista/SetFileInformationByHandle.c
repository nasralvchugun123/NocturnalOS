/*
 * PROJECT:     NocturnalOS
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     SetFileInformationByHandle (based on Wine kernelbase/file.c)
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

#include "k32_vista.h"

#include <ndk/rtlfuncs.h>
#include <ndk/iofuncs.h>

#define NDEBUG
#include <debug.h>

static
NTSTATUS
SetRenameInfo(HANDLE hFile, PFILE_RENAME_INFO Info, DWORD Size)
{
    PFILE_RENAME_INFORMATION Rename;
    UNICODE_STRING NtName;
    IO_STATUS_BLOCK Io;
    ULONG NameChars, NewSize;
    NTSTATUS Status;

    if (Size < FIELD_OFFSET(FILE_RENAME_INFO, FileName) ||
        Size < FIELD_OFFSET(FILE_RENAME_INFO, FileName) + Info->FileNameLength)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* RootDirectory names are relative to it; anything else is a DOS path, a bare name lands in the cwd like on Windows */
    if (Info->RootDirectory)
        return NtSetInformationFile(hFile, &Io, Info, Size, FileRenameInformation);
    NameChars = Info->FileNameLength / sizeof(WCHAR);

    Rename = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size + sizeof(WCHAR));
    if (!Rename)
        return STATUS_NO_MEMORY;
    RtlCopyMemory(Rename, Info, Size);
    Rename->FileName[NameChars] = UNICODE_NULL;

    if (!RtlDosPathNameToNtPathName_U(Rename->FileName, &NtName, NULL, NULL))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Rename);
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Rename);

    NewSize = FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) + NtName.Length;
    Rename = RtlAllocateHeap(RtlGetProcessHeap(), 0, NewSize);
    if (!Rename)
    {
        RtlFreeUnicodeString(&NtName);
        return STATUS_NO_MEMORY;
    }
    Rename->ReplaceIfExists = Info->ReplaceIfExists;
    Rename->RootDirectory = NULL;
    Rename->FileNameLength = NtName.Length;
    RtlCopyMemory(Rename->FileName, NtName.Buffer, NtName.Length);
    RtlFreeUnicodeString(&NtName);

    Status = NtSetInformationFile(hFile, &Io, Rename, NewSize, FileRenameInformation);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Rename);
    return Status;
}

BOOL
WINAPI
SetFileInformationByHandle(HANDLE hFile, FILE_INFO_BY_HANDLE_CLASS FileInformationClass,
                           LPVOID lpFileInformation, DWORD dwBufferSize)
{
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    switch (FileInformationClass)
    {
        case FileBasicInfo:
            Status = NtSetInformationFile(hFile, &Io, lpFileInformation, dwBufferSize, FileBasicInformation);
            break;

        case FileEndOfFileInfo:
            Status = NtSetInformationFile(hFile, &Io, lpFileInformation, dwBufferSize, FileEndOfFileInformation);
            break;

        case FileAllocationInfo:
            Status = NtSetInformationFile(hFile, &Io, lpFileInformation, dwBufferSize, FileAllocationInformation);
            break;

        case FileDispositionInfo:
            Status = NtSetInformationFile(hFile, &Io, lpFileInformation, dwBufferSize, FileDispositionInformation);
            break;

        case FileIoPriorityHintInfo:
            Status = NtSetInformationFile(hFile, &Io, lpFileInformation, dwBufferSize, FileIoPriorityHintInformation);
            break;

        case FileRenameInfo:
            Status = SetRenameInfo(hFile, lpFileInformation, dwBufferSize);
            break;

        default:
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
    }

    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }
    return TRUE;
}
