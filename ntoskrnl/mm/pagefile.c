/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Paging files: creation, slot allocation and growth
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Each paging file has a bitmap with one bit per page slot, sized for the
 * maximum file size; bits past the current size stay set. Slot 0 is never
 * handed out because a zero offset in a PTE means demand zero.
 */

/* GLOBALS *******************************************************************/

#define MI_PAGEFILE_MINIMUM_BYTES           (2 * _1MB)
#define MI_PAGEFILE_MAXIMUM_BYTES           ((ULONG64)MAXULONG << PAGE_SHIFT)
#define MI_PAGEFILE_GROWTH_PAGES            ((64 * _1MB) >> PAGE_SHIFT)

static PFN_NUMBER MiPagingFilePeakPages;

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializePagingFiles(VOID)
{
    ULONG i;

    KeInitializeSpinLock(&MiPageFileLock);
    for (i = 0; i < MI_MAXIMUM_PAGING_FILES; i++) MmPagingFile[i] = NULL;

    MmNumberOfPagingFiles = 0;
    MmPagingFileTotalPages = 0;
    MmPagingFileUsedPages = 0;
    MiPagingFilesExtensible = FALSE;
}

/* SLOT ALLOCATION ***********************************************************/

ULONG
NTAPI
MiAllocatePageFileSpace(
    _In_ ULONG NumberOfPages,
    _Out_ PULONG PageFileIndex)
{
    PMMPAGING_FILE PagingFile;
    ULONG i, Offset;
    KIRQL OldIrql;

    KeAcquireSpinLock(&MiPageFileLock, &OldIrql);

    for (i = 0; i < MmNumberOfPagingFiles; i++)
    {
        PagingFile = MmPagingFile[i];
        if (!PagingFile || PagingFile->Deleted || (PagingFile->FreeSpace < NumberOfPages)) continue;

        Offset = RtlFindClearBitsAndSet(PagingFile->Bitmap, NumberOfPages, PagingFile->Hint);
        if (Offset == MAXULONG) continue;

        ASSERT(Offset != 0);
        PagingFile->Hint = Offset + NumberOfPages;
        PagingFile->FreeSpace -= NumberOfPages;
        PagingFile->CurrentUsage += NumberOfPages;
        if (PagingFile->CurrentUsage > PagingFile->PeakUsage) PagingFile->PeakUsage = PagingFile->CurrentUsage;

        MmPagingFileUsedPages += NumberOfPages;
        if (MmPagingFileUsedPages > MiPagingFilePeakPages) MiPagingFilePeakPages = MmPagingFileUsedPages;

        KeReleaseSpinLock(&MiPageFileLock, OldIrql);
        *PageFileIndex = i;
        return Offset;
    }

    KeReleaseSpinLock(&MiPageFileLock, OldIrql);
    *PageFileIndex = 0;
    return 0;
}

VOID
NTAPI
MiFreePageFileSpace(
    _In_ ULONG PageFileIndex,
    _In_ ULONG PageFileOffset,
    _In_ ULONG NumberOfPages)
{
    PMMPAGING_FILE PagingFile;
    KIRQL OldIrql;

    if (!PageFileOffset || (PageFileIndex >= MI_MAXIMUM_PAGING_FILES)) return;

    KeAcquireSpinLock(&MiPageFileLock, &OldIrql);

    PagingFile = MmPagingFile[PageFileIndex];
    if (PagingFile && ((PageFileOffset + NumberOfPages) <= PagingFile->Size))
    {
        ASSERT(RtlAreBitsSet(PagingFile->Bitmap, PageFileOffset, NumberOfPages));
        RtlClearBits(PagingFile->Bitmap, PageFileOffset, NumberOfPages);

        PagingFile->FreeSpace += NumberOfPages;
        PagingFile->CurrentUsage -= NumberOfPages;
        if (PageFileOffset < PagingFile->Hint) PagingFile->Hint = PageFileOffset;
        MmPagingFileUsedPages -= NumberOfPages;
    }

    KeReleaseSpinLock(&MiPageFileLock, OldIrql);
}

/* READS *********************************************************************/

NTSTATUS
NTAPI
MiReadPageFile(
    _In_ PMMINPAGE_SUPPORT InPage,
    _In_ ULONG PageFileIndex,
    _In_ ULONG PageFileOffset)
{
    PMMPAGING_FILE PagingFile;
    NTSTATUS Status;

    if (PageFileIndex >= MI_MAXIMUM_PAGING_FILES) return STATUS_IN_PAGE_ERROR;
    PagingFile = MmPagingFile[PageFileIndex];
    if (!PagingFile || !PagingFile->File) return STATUS_IN_PAGE_ERROR;

    InPage->FilePointer = PagingFile->File;
    InPage->ReadOffset.QuadPart = (LONGLONG)PageFileOffset << PAGE_SHIFT;

    Status = IoPageRead(PagingFile->File, &InPage->Mdl, &InPage->ReadOffset, &InPage->Event, &InPage->IoStatus);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&InPage->Event, WrPageIn, KernelMode, FALSE, NULL);
        Status = InPage->IoStatus.Status;
    }

    return Status;
}

/* GROWTH ********************************************************************/

BOOLEAN
NTAPI
MiExtendPagingFiles(
    _In_ SIZE_T DesiredPages)
{
    PMMPAGING_FILE PagingFile;
    FILE_END_OF_FILE_INFORMATION EndOfFile;
    IO_STATUS_BLOCK IoStatus;
    PFN_NUMBER Growth;
    BOOLEAN Extended = FALSE;
    NTSTATUS Status;
    KIRQL OldIrql;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;

    KeAcquireGuardedMutex(&MmPageFileCreationLock);

    for (i = 0; (i < MmNumberOfPagingFiles) && !Extended; i++)
    {
        PagingFile = MmPagingFile[i];
        if (!PagingFile || PagingFile->Deleted || (PagingFile->Size >= PagingFile->MaximumSize)) continue;

        Growth = max((PFN_NUMBER)DesiredPages, MI_PAGEFILE_GROWTH_PAGES);
        Growth = min(Growth, PagingFile->MaximumSize - PagingFile->Size);

        EndOfFile.EndOfFile.QuadPart = (LONGLONG)(PagingFile->Size + Growth) << PAGE_SHIFT;
        Status = ZwSetInformationFile(PagingFile->FileHandle,
                                      &IoStatus,
                                      &EndOfFile,
                                      sizeof(EndOfFile),
                                      FileEndOfFileInformation);
        if (!NT_SUCCESS(Status) || !NT_SUCCESS(IoStatus.Status)) continue;

        KeAcquireSpinLock(&MiPageFileLock, &OldIrql);
        RtlClearBits(PagingFile->Bitmap, (ULONG)PagingFile->Size, (ULONG)Growth);
        PagingFile->Size += Growth;
        PagingFile->FreeSpace += Growth;
        MmPagingFileTotalPages += Growth;
        KeReleaseSpinLock(&MiPageFileLock, OldIrql);

        InterlockedExchangeAddSizeT(&MmTotalCommitLimit, Growth);
        Extended = TRUE;
    }

    //
    // Nothing left to grow
    //
    if (!Extended)
    {
        MiPagingFilesExtensible = FALSE;
        for (i = 0; i < MmNumberOfPagingFiles; i++)
        {
            if (MmPagingFile[i] && (MmPagingFile[i]->Size < MmPagingFile[i]->MaximumSize))
            {
                MiPagingFilesExtensible = TRUE;
            }
        }
    }

    KeReleaseGuardedMutex(&MmPageFileCreationLock);
    return Extended;
}

/* QUERIES *******************************************************************/

BOOLEAN
NTAPI
MmIsFileObjectAPagingFile(
    _In_ PFILE_OBJECT FileObject)
{
    ULONG i;

    for (i = 0; i < MmNumberOfPagingFiles; i++)
    {
        if (MmPagingFile[i] && (MmPagingFile[i]->File == FileObject)) return TRUE;
    }

    return FALSE;
}

VOID
NTAPI
MmQueryPagingFileUsage(
    _Out_ PFN_NUMBER *TotalPages,
    _Out_ PFN_NUMBER *UsedPages,
    _Out_ PFN_NUMBER *PeakPages)
{
    *TotalPages = MmPagingFileTotalPages;
    *UsedPages = MmPagingFileUsedPages;
    *PeakPages = MiPagingFilePeakPages;
}

/* CREATION ******************************************************************/

static
NTSTATUS
MiBuildPagingFileSecurity(
    _Out_ PSECURITY_DESCRIPTOR SecurityDescriptor,
    _Out_ PACL *DaclOut)
{
    ULONG Size;
    PACL Dacl;
    NTSTATUS Status;

    Status = RtlCreateSecurityDescriptor(SecurityDescriptor, SECURITY_DESCRIPTOR_REVISION);
    if (!NT_SUCCESS(Status)) return Status;

    //
    // Only administrators and SYSTEM may touch a paging file
    //
    Size = sizeof(ACL) + (sizeof(ACE) + RtlLengthSid(SeLocalSystemSid)) +
                         (sizeof(ACE) + RtlLengthSid(SeAliasAdminsSid));
    Dacl = ExAllocatePoolWithTag(PagedPool, Size, TAG_MM_PAGEFILE);
    if (!Dacl) return STATUS_INSUFFICIENT_RESOURCES;

    Status = RtlCreateAcl(Dacl, Size, ACL_REVISION);
    if (NT_SUCCESS(Status)) Status = RtlAddAccessAllowedAce(Dacl, ACL_REVISION, FILE_ALL_ACCESS, SeAliasAdminsSid);
    if (NT_SUCCESS(Status)) Status = RtlAddAccessAllowedAce(Dacl, ACL_REVISION, FILE_ALL_ACCESS, SeLocalSystemSid);
    if (NT_SUCCESS(Status)) Status = RtlSetDaclSecurityDescriptor(SecurityDescriptor, TRUE, Dacl, FALSE);

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Dacl, TAG_MM_PAGEFILE);
        return Status;
    }

    *DaclOut = Dacl;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NtCreatePagingFile(
    _In_ PUNICODE_STRING FileName,
    _In_ PLARGE_INTEGER MinimumSize,
    _In_ PLARGE_INTEGER MaximumSize,
    _In_ ULONG Reserved)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    LARGE_INTEGER SafeMinimumSize, SafeMaximumSize, AllocationSize;
    UNICODE_STRING PageFileName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    SECURITY_DESCRIPTOR SecurityDescriptor;
    FILE_FS_DEVICE_INFORMATION FsDeviceInfo;
    IO_STATUS_BLOCK IoStatus;
    PMMPAGING_FILE PagingFile = NULL;
    PFILE_OBJECT FileObject = NULL;
    HANDLE FileHandle = NULL;
    PACL Dacl = NULL;
    PWSTR Buffer;
    DEVICE_TYPE DeviceType;
    PFN_NUMBER MinimumPages, MaximumPages;
    SIZE_T BitmapSize;
    ULONG Returned;
    NTSTATUS Status;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(Reserved);
    PAGED_CODE();

    if (MmNumberOfPagingFiles >= MI_MAXIMUM_PAGING_FILES) return STATUS_TOO_MANY_PAGING_FILES;

    if (PreviousMode != KernelMode)
    {
        if (!SeSinglePrivilegeCheck(SeCreatePagefilePrivilege, PreviousMode)) return STATUS_PRIVILEGE_NOT_HELD;

        _SEH2_TRY
        {
            SafeMinimumSize = ProbeForReadLargeInteger(MinimumSize);
            SafeMaximumSize = ProbeForReadLargeInteger(MaximumSize);
            PageFileName = ProbeForReadUnicodeString(FileName);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }
    else
    {
        SafeMinimumSize = *MinimumSize;
        SafeMaximumSize = *MaximumSize;
        PageFileName = *FileName;
    }

    if ((SafeMinimumSize.QuadPart < MI_PAGEFILE_MINIMUM_BYTES) ||
        ((ULONG64)SafeMinimumSize.QuadPart > MI_PAGEFILE_MAXIMUM_BYTES))
    {
        return STATUS_INVALID_PARAMETER_2;
    }

    if ((SafeMaximumSize.QuadPart < SafeMinimumSize.QuadPart) ||
        ((ULONG64)SafeMaximumSize.QuadPart > MI_PAGEFILE_MAXIMUM_BYTES))
    {
        return STATUS_INVALID_PARAMETER_3;
    }

    if (!PageFileName.Length || (PageFileName.Length > MAXIMUM_FILENAME_LENGTH)) return STATUS_OBJECT_NAME_INVALID;

    //
    // Keep our own copy of the name
    //
    Buffer = ExAllocatePoolWithTag(PagedPool, PageFileName.Length, TAG_MM_PAGEFILE);
    if (!Buffer) return STATUS_INSUFFICIENT_RESOURCES;

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode) ProbeForRead(PageFileName.Buffer, PageFileName.Length, sizeof(WCHAR));
        RtlCopyMemory(Buffer, PageFileName.Buffer, PageFileName.Length);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        ExFreePoolWithTag(Buffer, TAG_MM_PAGEFILE);
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    PageFileName.Buffer = Buffer;
    PageFileName.MaximumLength = PageFileName.Length;

    Status = MiBuildPagingFileSecurity(&SecurityDescriptor, &Dacl);
    if (!NT_SUCCESS(Status)) goto Fail;

    InitializeObjectAttributes(&ObjectAttributes,
                               &PageFileName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL,
                               &SecurityDescriptor);

    //
    // One spare page so a fragmented file can always hold full pages
    //
    AllocationSize.QuadPart = SafeMinimumSize.QuadPart + PAGE_SIZE;

    Status = IoCreateFile(&FileHandle,
                          SYNCHRONIZE | WRITE_DAC | FILE_READ_DATA | FILE_WRITE_DATA,
                          &ObjectAttributes,
                          &IoStatus,
                          &AllocationSize,
                          FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN,
                          FILE_SHARE_WRITE,
                          FILE_SUPERSEDE,
                          FILE_DELETE_ON_CLOSE | FILE_NO_COMPRESSION | FILE_NO_INTERMEDIATE_BUFFERING,
                          NULL,
                          0,
                          CreateFileTypeNone,
                          NULL,
                          IO_OPEN_PAGING_FILE | IO_NO_PARAMETER_CHECKING);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Mm: cannot create paging file %wZ: %lx\n", &PageFileName, Status);
        FileHandle = NULL;
        goto Fail;
    }

    if (NT_SUCCESS(IoStatus.Status))
    {
        Status = ZwSetSecurityObject(FileHandle, DACL_SECURITY_INFORMATION, &SecurityDescriptor);
        if (!NT_SUCCESS(Status)) goto Fail;
    }

    ExFreePoolWithTag(Dacl, TAG_MM_PAGEFILE);
    Dacl = NULL;

    Status = ZwSetInformationFile(FileHandle,
                                  &IoStatus,
                                  &SafeMinimumSize,
                                  sizeof(LARGE_INTEGER),
                                  FileEndOfFileInformation);
    if (!NT_SUCCESS(Status) || !NT_SUCCESS(IoStatus.Status))
    {
        if (NT_SUCCESS(Status)) Status = IoStatus.Status;
        goto Fail;
    }

    Status = ObReferenceObjectByHandle(FileHandle,
                                       FILE_READ_DATA | FILE_WRITE_DATA,
                                       IoFileObjectType,
                                       KernelMode,
                                       (PVOID *)&FileObject,
                                       NULL);
    if (!NT_SUCCESS(Status)) goto Fail;

    DeviceType = IoGetRelatedDeviceObject(FileObject)->DeviceType;
    if ((DeviceType != FILE_DEVICE_DISK_FILE_SYSTEM) &&
        (DeviceType != FILE_DEVICE_NETWORK_FILE_SYSTEM) &&
        (DeviceType != FILE_DEVICE_DFS_VOLUME) &&
        (DeviceType != FILE_DEVICE_DFS_FILE_SYSTEM))
    {
        Status = STATUS_UNRECOGNIZED_VOLUME;
        goto Fail;
    }

    FsDeviceInfo.Characteristics = 0;
    IoQueryVolumeInformation(FileObject, FileFsDeviceInformation, sizeof(FsDeviceInfo), &FsDeviceInfo, &Returned);
    if (FsDeviceInfo.Characteristics & FILE_FLOPPY_DISKETTE)
    {
        Status = STATUS_FLOPPY_VOLUME;
        goto Fail;
    }

    MinimumPages = (PFN_NUMBER)(SafeMinimumSize.QuadPart >> PAGE_SHIFT);
    MaximumPages = (PFN_NUMBER)(SafeMaximumSize.QuadPart >> PAGE_SHIFT);

    PagingFile = ExAllocatePoolZero(NonPagedPool, sizeof(MMPAGING_FILE), TAG_MM_PAGEFILE);
    if (!PagingFile)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    BitmapSize = sizeof(RTL_BITMAP) + ((MaximumPages + 31) / 32) * sizeof(ULONG);
    PagingFile->Bitmap = ExAllocatePoolWithTag(NonPagedPool, BitmapSize, TAG_MM_PAGEFILE);
    if (!PagingFile->Bitmap)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    RtlInitializeBitMap(PagingFile->Bitmap, (PULONG)(PagingFile->Bitmap + 1), (ULONG)MaximumPages);
    RtlSetAllBits(PagingFile->Bitmap);
    RtlClearBits(PagingFile->Bitmap, 1, (ULONG)MinimumPages - 1);

    PagingFile->Size = MinimumPages;
    PagingFile->MinimumSize = MinimumPages;
    PagingFile->MaximumSize = MaximumPages;
    PagingFile->FreeSpace = MinimumPages - 1;
    PagingFile->Hint = 1;
    PagingFile->File = FileObject;
    PagingFile->FileHandle = FileHandle;
    PagingFile->PageFileName = PageFileName;

    KeAcquireGuardedMutex(&MmPageFileCreationLock);

    KeAcquireSpinLock(&MiPageFileLock, &OldIrql);
    PagingFile->PageFileNumber = MmNumberOfPagingFiles;
    MmPagingFile[MmNumberOfPagingFiles] = PagingFile;
    MmNumberOfPagingFiles++;
    MmPagingFileTotalPages += MinimumPages - 1;
    KeReleaseSpinLock(&MiPageFileLock, OldIrql);

    InterlockedExchangeAddSizeT(&MmTotalCommitLimit, MinimumPages - 1);
    InterlockedExchangeAddSizeT(&MmtotalCommitLimitMaximum, MaximumPages - 1);
    if (MaximumPages > MinimumPages) MiPagingFilesExtensible = TRUE;

    KeReleaseGuardedMutex(&MmPageFileCreationLock);

    DPRINT1("Mm: paging file %wZ, %Iu MB (max %Iu MB)\n",
            &PageFileName, MinimumPages >> (20 - PAGE_SHIFT), MaximumPages >> (20 - PAGE_SHIFT));

    //
    // The modified writer can now move private pages out
    //
    if (MiModifiedWriterActive) MiSignalModifiedWriter();
    return STATUS_SUCCESS;

Fail:
    if (PagingFile)
    {
        if (PagingFile->Bitmap) ExFreePoolWithTag(PagingFile->Bitmap, TAG_MM_PAGEFILE);
        ExFreePoolWithTag(PagingFile, TAG_MM_PAGEFILE);
    }
    if (FileObject) ObDereferenceObject(FileObject);
    if (FileHandle) ZwClose(FileHandle);
    if (Dacl) ExFreePoolWithTag(Dacl, TAG_MM_PAGEFILE);
    ExFreePoolWithTag(Buffer, TAG_MM_PAGEFILE);
    return Status;
}

/* EOF */
