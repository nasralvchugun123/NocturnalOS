/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Section creation: data files, paging file backed memory, images
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Every segment keeps its prototype PTEs in one array. Data file segments
 * have a single subsection covering the file; growing a file adds extension
 * subsections with arrays of their own. Image segments have one subsection
 * for the headers and one per image section.
 */

/* GLOBALS *******************************************************************/

#define MI_DATA_SEGMENT_ROUNDING            16          // PTEs
#define MI_IMAGE_HEADER_READ_SIZE           (2 * PAGE_SIZE)
//
// Based sections are handed out downwards from below the shared user data
// page and the system DLL area
//
#define MI_BASED_SECTION_TOP                ((ULONG_PTR)0x7F000000)

static ULONG_PTR MiNextBasedSectionAddress = MI_BASED_SECTION_TOP;

/* FILE HELPERS **************************************************************/

NTSTATUS
NTAPI
MiGetFileSize(
    _In_ PFILE_OBJECT File,
    _Out_ PLARGE_INTEGER FileSize)
{
    return FsRtlGetFileSize(File, FileSize);
}

//
// Set the end of a file for a section that outgrows it. The request is
// marked as paging I/O like the FsRtlSetFileSize of NT: the file system
// must not start caching the file because of it, which would come back here
// for a section of the file that is still being created.
//
NTSTATUS
NTAPI
MiSetFileSize(
    _In_ PFILE_OBJECT File,
    _In_ PLARGE_INTEGER FileSize)
{
    FILE_END_OF_FILE_INFORMATION Info;
    PDEVICE_OBJECT DeviceObject;
    PIO_STACK_LOCATION Stack;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    Info.EndOfFile = *FileSize;
    DeviceObject = IoGetRelatedDeviceObject(File);

    Irp = IoAllocateIrp(DeviceObject->StackSize, FALSE);
    if (!Irp) return STATUS_INSUFFICIENT_RESOURCES;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);

    Irp->Flags = IRP_PAGING_IO | IRP_SYNCHRONOUS_PAGING_IO;
    Irp->RequestorMode = KernelMode;
    Irp->UserIosb = &IoStatus;
    Irp->UserEvent = &Event;
    Irp->AssociatedIrp.SystemBuffer = &Info;
    Irp->Tail.Overlay.OriginalFileObject = File;
    Irp->Tail.Overlay.Thread = PsGetCurrentThread();

    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_SET_INFORMATION;
    Stack->FileObject = File;
    Stack->DeviceObject = DeviceObject;
    Stack->Parameters.SetFile.Length = sizeof(Info);
    Stack->Parameters.SetFile.FileInformationClass = FileEndOfFileInformation;
    Stack->Parameters.SetFile.FileObject = NULL;
    Stack->Parameters.SetFile.AdvanceOnly = FALSE;

    Status = IoCallDriver(DeviceObject, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    return Status;
}

//
// Paging read of a few pages of a file into a nonpaged buffer
//
NTSTATUS
NTAPI
MiReadFileBytes(
    _In_ PFILE_OBJECT File,
    _In_ PVOID Buffer,
    _In_ ULONG Length,
    _In_ LONGLONG Offset)
{
    LARGE_INTEGER ByteOffset;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    PMDL Mdl;
    NTSTATUS Status;

    Mdl = IoAllocateMdl(Buffer, Length, FALSE, FALSE, NULL);
    if (!Mdl) return STATUS_INSUFFICIENT_RESOURCES;

    MmBuildMdlForNonPagedPool(Mdl);
    Mdl->MdlFlags |= MDL_IO_PAGE_READ;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    ByteOffset.QuadPart = Offset;

    Status = IoPageRead(File, Mdl, &ByteOffset, &Event, &IoStatus);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, WrPageIn, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    if (Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA) MmUnmapLockedPages(Mdl->MappedSystemVa, Mdl);
    IoFreeMdl(Mdl);

    if (Status == STATUS_END_OF_FILE) Status = STATUS_SUCCESS;
    return Status;
}

/* CONTROL AREA LOOKUP *******************************************************/

//
// Reference the file's control area of the given kind, or install a
// placeholder the caller turns into a real one. Callers that find a
// placeholder or a control area being deleted wait for it.
//
static
NTSTATUS
MiReferenceFileControlArea(
    _In_ PFILE_OBJECT File,
    _In_ BOOLEAN Image,
    _Out_ PCONTROL_AREA *ControlAreaOut,
    _Out_ PBOOLEAN Created)
{
    PSECTION_OBJECT_POINTERS SectionObjectPointers = File->SectionObjectPointer;
    PCONTROL_AREA ControlArea, Placeholder = NULL;
    PVOID *Slot;
    LARGE_INTEGER Delay;
    KIRQL OldIrql;

    *Created = FALSE;
    if (!SectionObjectPointers) return STATUS_INVALID_FILE_FOR_SECTION;

    Slot = Image ? &SectionObjectPointers->ImageSectionObject : &SectionObjectPointers->DataSectionObject;

    for (;;)
    {
        OldIrql = MiAcquirePfnLock();
        ControlArea = (PCONTROL_AREA)*Slot;

        if (!ControlArea)
        {
            if (!Placeholder)
            {
                MiReleasePfnLock(OldIrql);
                Placeholder = ExAllocatePoolZero(NonPagedPool, sizeof(CONTROL_AREA), TAG_MM_CONTROL_AREA);
                if (!Placeholder) return STATUS_INSUFFICIENT_RESOURCES;
                continue;
            }

            Placeholder->u.Flags.BeingCreated = 1;
            Placeholder->u.Flags.Image = Image;
            *Slot = Placeholder;
            MiReleasePfnLock(OldIrql);

            *ControlAreaOut = Placeholder;
            *Created = TRUE;
            return STATUS_SUCCESS;
        }

        if (ControlArea->u.Flags.BeingCreated || ControlArea->u.Flags.BeingDeleted)
        {
            MiReleasePfnLock(OldIrql);
            Delay.QuadPart = -10 * 1000;
            KeDelayExecutionThread(KernelMode, FALSE, &Delay);
            continue;
        }

        MiRemoveUnusedSegment(ControlArea);
        ControlArea->NumberOfSectionReferences++;
        ControlArea->NumberOfUserReferences++;
        MiReleasePfnLock(OldIrql);

        if (Placeholder) ExFreePoolWithTag(Placeholder, TAG_MM_CONTROL_AREA);
        *ControlAreaOut = ControlArea;
        return STATUS_SUCCESS;
    }
}

//
// Replace the placeholder with the finished control area (or with nothing)
//
static
VOID
MiPublishFileControlArea(
    _In_ PFILE_OBJECT File,
    _In_ PCONTROL_AREA Placeholder,
    _In_opt_ PCONTROL_AREA ControlArea)
{
    PSECTION_OBJECT_POINTERS SectionObjectPointers = File->SectionObjectPointer;
    PVOID *Slot;
    KIRQL OldIrql;

    Slot = Placeholder->u.Flags.Image ? &SectionObjectPointers->ImageSectionObject
                                      : &SectionObjectPointers->DataSectionObject;

    OldIrql = MiAcquirePfnLock();
    ASSERT(*Slot == Placeholder);
    *Slot = ControlArea;
    MiReleasePfnLock(OldIrql);

    ExFreePoolWithTag(Placeholder, TAG_MM_CONTROL_AREA);
}

/* DATA FILES ****************************************************************/

NTSTATUS
NTAPI
MiCreateDataFileMap(
    _In_ PFILE_OBJECT File,
    _Out_ PSEGMENT *SegmentOut,
    _In_ PUINT64 MaximumSize,
    _In_ ULONG SectionPageProtection,
    _In_ ULONG AllocationAttributes,
    _In_ BOOLEAN IgnoreFileSizing)
{
    PCONTROL_AREA Placeholder, ControlArea;
    PSUBSECTION Subsection;
    PSEGMENT Segment;
    LARGE_INTEGER FileSize;
    UINT64 SegmentSize;
    ULONG Ptes, i;
    MMPTE TempPte;
    BOOLEAN Created;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(AllocationAttributes);

    Status = MiReferenceFileControlArea(File, FALSE, &ControlArea, &Created);
    if (!NT_SUCCESS(Status)) return Status;

    if (!Created)
    {
        *SegmentOut = ControlArea->Segment;
        if (!*MaximumSize) *MaximumSize = ControlArea->Segment->SizeOfSegment;
        return STATUS_SUCCESS;
    }

    Placeholder = ControlArea;

    //
    // The cache manager knows the sizes; stream file objects of volumes
    // cannot even be asked
    //
    if (IgnoreFileSizing && *MaximumSize)
    {
        FileSize.QuadPart = (LONGLONG)*MaximumSize;
    }
    else if (IgnoreFileSizing)
    {
        //
        // A kernel caller with a file object and no size wants the whole
        // file; a stream that cannot be asked starts empty
        //
        if (!NT_SUCCESS(MiGetFileSize(File, &FileSize))) FileSize.QuadPart = 0;
    }
    else
    {
        Status = MiGetFileSize(File, &FileSize);
        if (!NT_SUCCESS(Status)) goto Fail;
    }

    SegmentSize = *MaximumSize ? *MaximumSize : (UINT64)FileSize.QuadPart;
    if (!SegmentSize && !IgnoreFileSizing)
    {
        Status = STATUS_MAPPED_FILE_SIZE_ZERO;
        goto Fail;
    }

    if (!IgnoreFileSizing && (SegmentSize > (UINT64)FileSize.QuadPart))
    {
        //
        // A writable section may grow its file
        //
        if (!MI_IS_PROTECTION_WRITABLE(SectionPageProtection))
        {
            Status = STATUS_SECTION_TOO_BIG;
            goto Fail;
        }

        FileSize.QuadPart = (LONGLONG)SegmentSize;
        Status = MiSetFileSize(File, &FileSize);
        if (!NT_SUCCESS(Status)) goto Fail;
    }

    if (SegmentSize > ((UINT64)MAXULONG << PAGE_SHIFT))
    {
        Status = STATUS_SECTION_TOO_BIG;
        goto Fail;
    }

    //
    // The cache manager also maps empty files; they grow by extension
    //
    Ptes = (ULONG)ALIGN_UP_BY(max(BYTES_TO_PAGES(SegmentSize), 1), MI_DATA_SEGMENT_ROUNDING);

    ControlArea = ExAllocatePoolZero(NonPagedPool, sizeof(MI_CONTROL_AREA_HEADER), TAG_MM_CONTROL_AREA);
    Segment = ExAllocatePoolWithTag(PagedPool,
                                    FIELD_OFFSET(SEGMENT, ThePtes) + (SIZE_T)Ptes * sizeof(MMPTE),
                                    TAG_MM_SEGMENT);
    if (!ControlArea || !Segment)
    {
        if (ControlArea) ExFreePoolWithTag(ControlArea, TAG_MM_CONTROL_AREA);
        if (Segment) ExFreePoolWithTag(Segment, TAG_MM_SEGMENT);
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    RtlZeroMemory(Segment, FIELD_OFFSET(SEGMENT, ThePtes));

    Subsection = MI_FIRST_SUBSECTION(ControlArea);
    Subsection->ControlArea = ControlArea;
    Subsection->u.SubsectionFlags.Protection = MM_EXECUTE_READWRITE;
    Subsection->u.SubsectionFlags.ReadWrite = 1;
    Subsection->StartingSector = 0;

    //
    // The sizes the cache manager gives are its own business: the file
    // system answers reads past its end, so the whole array is file data
    // (a volume stream starts at the size of a boot sector and grows)
    //
    if (IgnoreFileSizing && ((UINT64)FileSize.QuadPart < ((UINT64)Ptes << PAGE_SHIFT)))
    {
        FileSize.QuadPart = (LONGLONG)Ptes << PAGE_SHIFT;
    }

    Subsection->NumberOfFullSectors = (ULONG)(FileSize.QuadPart >> 9);
    Subsection->u.SubsectionFlags.SectorEndOffset = (ULONG)(FileSize.QuadPart & 511);
    Subsection->SubsectionBase = Segment->ThePtes;
    Subsection->PtesInSubsection = Ptes;
    Subsection->NextSubsection = NULL;

    MI_MAKE_SUBSECTION_PTE(&TempPte, Subsection, MM_EXECUTE_READWRITE);
    for (i = 0; i < Ptes; i++) Segment->ThePtes[i] = TempPte;

    Segment->ControlArea = ControlArea;
    Segment->TotalNumberOfPtes = Ptes;
    Segment->NonExtendedPtes = Ptes;
    Segment->SizeOfSegment = SegmentSize;
    Segment->SegmentPteTemplate = TempPte;
    Segment->PrototypePte = Segment->ThePtes;

    ObReferenceObject(File);
    ControlArea->Segment = Segment;
    ControlArea->FilePointer = File;
    ControlArea->NumberOfSectionReferences = 1;
    ControlArea->NumberOfUserReferences = 1;
    ControlArea->u.Flags.File = 1;

    MiPublishFileControlArea(File, Placeholder, ControlArea);

    if (!*MaximumSize) *MaximumSize = SegmentSize;
    *SegmentOut = Segment;
    return STATUS_SUCCESS;

Fail:
    MiPublishFileControlArea(File, Placeholder, NULL);
    return Status;
}

/* PAGING FILE BACKED ********************************************************/

NTSTATUS
NTAPI
MiCreatePagingFileMap(
    _Out_ PSEGMENT *SegmentOut,
    _In_ PUINT64 MaximumSize,
    _In_ ULONG ProtectionMask,
    _In_ ULONG AllocationAttributes)
{
    PCONTROL_AREA ControlArea;
    PSUBSECTION Subsection;
    PSEGMENT Segment;
    ULONG Ptes, i;
    MMPTE TempPte;
    BOOLEAN Commit;

    if (!*MaximumSize) return STATUS_INVALID_PARAMETER_4;
    if (*MaximumSize > ((UINT64)MAXULONG << PAGE_SHIFT)) return STATUS_SECTION_TOO_BIG;

    Ptes = (ULONG)BYTES_TO_PAGES(*MaximumSize);
    Commit = !(AllocationAttributes & SEC_RESERVE);

    if (Commit && !MiChargeCommitment(Ptes, NULL)) return STATUS_COMMITMENT_LIMIT;

    ControlArea = ExAllocatePoolZero(NonPagedPool, sizeof(MI_CONTROL_AREA_HEADER), TAG_MM_CONTROL_AREA);
    Segment = ExAllocatePoolWithTag(PagedPool,
                                    FIELD_OFFSET(SEGMENT, ThePtes) + (SIZE_T)Ptes * sizeof(MMPTE),
                                    TAG_MM_SEGMENT);
    if (!ControlArea || !Segment)
    {
        if (ControlArea) ExFreePoolWithTag(ControlArea, TAG_MM_CONTROL_AREA);
        if (Segment) ExFreePoolWithTag(Segment, TAG_MM_SEGMENT);
        if (Commit) MiReturnCommitment(Ptes);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Segment, FIELD_OFFSET(SEGMENT, ThePtes));

    MI_MAKE_DEMAND_ZERO_PTE(&TempPte, ProtectionMask & ~MM_GUARD_PAGE);
    for (i = 0; i < Ptes; i++) Segment->ThePtes[i].u.Long = Commit ? TempPte.u.Long : 0;

    Subsection = MI_FIRST_SUBSECTION(ControlArea);
    Subsection->ControlArea = ControlArea;
    Subsection->u.SubsectionFlags.Protection = ProtectionMask;
    Subsection->SubsectionBase = Segment->ThePtes;
    Subsection->PtesInSubsection = Ptes;

    Segment->ControlArea = ControlArea;
    Segment->TotalNumberOfPtes = Ptes;
    Segment->NonExtendedPtes = Ptes;
    Segment->SizeOfSegment = *MaximumSize;
    Segment->SegmentPteTemplate = TempPte;
    Segment->PrototypePte = Segment->ThePtes;
    Segment->u1.CreatingProcess = PsGetCurrentProcess();

    if (Commit)
    {
        Segment->NumberOfCommittedPages = Ptes;
        InterlockedExchangeAddSizeT(&MmSharedCommit, Ptes);
        MiTrackCommit(MmCommitPageFileBacked, (SSIZE_T)Ptes);
    }

    ControlArea->Segment = Segment;
    ControlArea->NumberOfSectionReferences = 1;
    ControlArea->NumberOfUserReferences = 1;
    ControlArea->u.Flags.Commit = Commit;
    ControlArea->u.Flags.Reserve = !Commit;

    *SegmentOut = Segment;
    return STATUS_SUCCESS;
}

/* IMAGES ********************************************************************/

static
NTSTATUS
MiBuildImageSegment(
    _In_ PFILE_OBJECT File,
    _In_ PIMAGE_NT_HEADERS64 NtHeaders,
    _In_ LONGLONG FileSize,
    _Out_ PCONTROL_AREA *ControlAreaOut)
{
    PIMAGE_OPTIONAL_HEADER64 Optional = &NtHeaders->OptionalHeader;
    PIMAGE_SECTION_HEADER Sections = IMAGE_FIRST_SECTION(NtHeaders);
    ULONG NumberOfSections = NtHeaders->FileHeader.NumberOfSections;
    PMI_IMAGE_INFORMATION ImageInfo;
    PSECTION_IMAGE_INFORMATION Info;
    PCONTROL_AREA ControlArea;
    PSUBSECTION Subsection;
    PSEGMENT Segment;
    PMMPTE ProtoPte;
    MMPTE TempPte;
    ULONG Ptes, NumberOfSubsections, i, j, Pages, FilePages, Protection;
    ULONG64 DataBytes, VirtualSize, VirtualAddress, ImageSize;
    SIZE_T ImageCommitment = 0;
    BOOLEAN Flat, ContainsCode = FALSE;

    ImageSize = ROUND_TO_PAGES((ULONG64)Optional->SizeOfImage);
    Ptes = (ULONG)(ImageSize >> PAGE_SHIFT);
    Flat = (Optional->SectionAlignment < PAGE_SIZE);
    NumberOfSubsections = Flat ? 1 : (1 + NumberOfSections);

    ControlArea = ExAllocatePoolZero(NonPagedPool,
                                     sizeof(CONTROL_AREA) +
                                     NumberOfSubsections * sizeof(SUBSECTION) +
                                     sizeof(MI_IMAGE_INFORMATION),
                                     TAG_MM_CONTROL_AREA);
    if (!ControlArea) return STATUS_INSUFFICIENT_RESOURCES;

    Segment = ExAllocatePoolWithTag(PagedPool,
                                    FIELD_OFFSET(SEGMENT, ThePtes) + (SIZE_T)Ptes * sizeof(MMPTE),
                                    TAG_MM_SEGMENT);
    if (!Segment)
    {
        ExFreePoolWithTag(ControlArea, TAG_MM_CONTROL_AREA);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Segment, FIELD_OFFSET(SEGMENT, ThePtes) + (SIZE_T)Ptes * sizeof(MMPTE));

    Subsection = MI_FIRST_SUBSECTION(ControlArea);
    ImageInfo = (PMI_IMAGE_INFORMATION)(Subsection + NumberOfSubsections);

    for (i = 0; i < NumberOfSubsections; i++)
    {
        Subsection[i].ControlArea = ControlArea;
        Subsection[i].NextSubsection = (i + 1 < NumberOfSubsections) ? &Subsection[i + 1] : NULL;
    }

    if (Flat)
    {
        //
        // File layout equals memory layout: one subsection maps it all
        //
        DataBytes = min((ULONG64)FileSize, ImageSize);
        Subsection->u.SubsectionFlags.Protection = MM_EXECUTE_WRITECOPY;
        Subsection->StartingSector = 0;
        Subsection->NumberOfFullSectors = (ULONG)(DataBytes >> 9);
        Subsection->u.SubsectionFlags.SectorEndOffset = (ULONG)(DataBytes & 511);
        Subsection->SubsectionBase = Segment->ThePtes;
        Subsection->PtesInSubsection = Ptes;

        FilePages = (ULONG)BYTES_TO_PAGES(DataBytes);
        for (j = 0; j < Ptes; j++)
        {
            if (j < FilePages) MI_MAKE_SUBSECTION_PTE(&Segment->ThePtes[j], Subsection, MM_EXECUTE_WRITECOPY);
            else MI_MAKE_DEMAND_ZERO_PTE(&Segment->ThePtes[j], MM_EXECUTE_WRITECOPY);
        }

        ImageCommitment = Ptes;
        ContainsCode = TRUE;
    }
    else
    {
        //
        // Headers
        //
        DataBytes = min((ULONG64)Optional->SizeOfHeaders, (ULONG64)FileSize);
        Pages = (ULONG)min(BYTES_TO_PAGES(Optional->SizeOfHeaders), Ptes);
        Subsection->u.SubsectionFlags.Protection = MM_READONLY;
        Subsection->u.SubsectionFlags.ReadOnly = 1;
        Subsection->StartingSector = 0;
        Subsection->NumberOfFullSectors = (ULONG)(DataBytes >> 9);
        Subsection->u.SubsectionFlags.SectorEndOffset = (ULONG)(DataBytes & 511);
        Subsection->SubsectionBase = Segment->ThePtes;
        Subsection->PtesInSubsection = max(Pages, 1);

        for (j = 0; j < Subsection->PtesInSubsection; j++)
        {
            MI_MAKE_SUBSECTION_PTE(&Segment->ThePtes[j], Subsection, MM_READONLY);
        }

        //
        // Image sections
        //
        for (i = 0; i < NumberOfSections; i++)
        {
            Subsection = &MI_FIRST_SUBSECTION(ControlArea)[i + 1];

            VirtualAddress = Sections[i].VirtualAddress;
            VirtualSize = Sections[i].Misc.VirtualSize ? Sections[i].Misc.VirtualSize : Sections[i].SizeOfRawData;
            if (!VirtualSize) continue;

            if ((VirtualAddress & (PAGE_SIZE - 1)) || (VirtualAddress + VirtualSize > ImageSize) ||
                (VirtualAddress < (ULONG64)Subsection[-(LONG)i - 1].PtesInSubsection << PAGE_SHIFT))
            {
                goto Invalid;
            }

            if (Sections[i].PointerToRawData & 511) goto Invalid;

            Protection = MiImageSectionProtection(Sections[i].Characteristics);
            if (Sections[i].Characteristics & IMAGE_SCN_CNT_CODE) ContainsCode = TRUE;

            Pages = (ULONG)BYTES_TO_PAGES(VirtualSize);
            ProtoPte = &Segment->ThePtes[VirtualAddress >> PAGE_SHIFT];

            DataBytes = 0;
            if (Sections[i].PointerToRawData && Sections[i].SizeOfRawData &&
                ((LONGLONG)Sections[i].PointerToRawData < FileSize))
            {
                DataBytes = min((ULONG64)Sections[i].SizeOfRawData, ROUND_TO_PAGES(VirtualSize));
                DataBytes = min(DataBytes, (ULONG64)FileSize - Sections[i].PointerToRawData);
            }

            Subsection->u.SubsectionFlags.Protection = Protection;
            Subsection->u.SubsectionFlags.ReadWrite = MI_IS_PROTECTION_WRITABLE(Protection);
            Subsection->StartingSector = Sections[i].PointerToRawData >> 9;
            Subsection->NumberOfFullSectors = (ULONG)(DataBytes >> 9);
            Subsection->u.SubsectionFlags.SectorEndOffset = (ULONG)(DataBytes & 511);
            Subsection->SubsectionBase = ProtoPte;
            Subsection->PtesInSubsection = Pages;

            FilePages = (ULONG)BYTES_TO_PAGES(DataBytes);
            for (j = 0; j < Pages; j++)
            {
                if (ProtoPte[j].u.Long) goto Invalid;

                if (j < FilePages)
                {
                    MI_MAKE_SUBSECTION_PTE(&TempPte, Subsection, Protection);
                }
                else
                {
                    MI_MAKE_DEMAND_ZERO_PTE(&TempPte, Protection);
                }
                ProtoPte[j] = TempPte;
            }

            if (MI_IS_PROTECTION_WRITABLE(Protection)) ImageCommitment += Pages;
        }
    }

    //
    // Image information returned by NtQuerySection and used by the loader
    //
    Info = &ImageInfo->ImageInformation;
    Info->TransferAddress = (PVOID)(ULONG_PTR)(Optional->ImageBase + Optional->AddressOfEntryPoint);
    Info->ZeroBits = 0;
    Info->MaximumStackSize = (SIZE_T)Optional->SizeOfStackReserve;
    Info->CommittedStackSize = (SIZE_T)Optional->SizeOfStackCommit;
    Info->SubSystemType = Optional->Subsystem;
    Info->SubSystemMinorVersion = Optional->MinorSubsystemVersion;
    Info->SubSystemMajorVersion = Optional->MajorSubsystemVersion;
    Info->GpValue = 0;
    Info->ImageCharacteristics = NtHeaders->FileHeader.Characteristics;
    Info->DllCharacteristics = Optional->DllCharacteristics;
    Info->Machine = NtHeaders->FileHeader.Machine;
    Info->ImageContainsCode = ContainsCode || (Optional->AddressOfEntryPoint != 0);
    Info->LoaderFlags = Optional->LoaderFlags;
    Info->ImageFileSize = (ULONG)min(FileSize, (LONGLONG)MAXULONG);
    ImageInfo->ImageBase = (ULONG_PTR)Optional->ImageBase;
    ImageInfo->ImageSize = (SIZE_T)ImageSize;
    ImageInfo->NumberOfSubsections = NumberOfSubsections;

    Segment->ControlArea = ControlArea;
    Segment->TotalNumberOfPtes = Ptes;
    Segment->NonExtendedPtes = Ptes;
    Segment->SizeOfSegment = ImageSize;
    Segment->BasedAddress = (PVOID)(ULONG_PTR)Optional->ImageBase;
    Segment->u1.ImageCommitment = ImageCommitment;
    Segment->u2.ImageInformation = Info;
    Segment->PrototypePte = Segment->ThePtes;

    ObReferenceObject(File);
    ControlArea->Segment = Segment;
    ControlArea->FilePointer = File;
    ControlArea->NumberOfSectionReferences = 1;
    ControlArea->NumberOfUserReferences = 1;
    ControlArea->u.Flags.Image = 1;
    ControlArea->u.Flags.File = 1;

    *ControlAreaOut = ControlArea;
    return STATUS_SUCCESS;

Invalid:
    ExFreePoolWithTag(Segment, TAG_MM_SEGMENT);
    ExFreePoolWithTag(ControlArea, TAG_MM_CONTROL_AREA);
    return STATUS_INVALID_IMAGE_FORMAT;
}

NTSTATUS
NTAPI
MiCreateImageFileMap(
    _In_ PFILE_OBJECT File,
    _In_ BOOLEAN MayRelocate,
    _Out_ PSEGMENT *SegmentOut)
{
    PCONTROL_AREA Placeholder, ControlArea;
    PIMAGE_DOS_HEADER DosHeader;
    PIMAGE_NT_HEADERS64 NtHeaders;
    LARGE_INTEGER FileSize;
    PVOID Buffer = NULL;
    ULONG NtHeaderSize;
    BOOLEAN Created;
    NTSTATUS Status;

    Status = MiReferenceFileControlArea(File, TRUE, &ControlArea, &Created);
    if (!NT_SUCCESS(Status)) return Status;

    if (!Created)
    {
        *SegmentOut = ControlArea->Segment;
        return STATUS_SUCCESS;
    }

    Placeholder = ControlArea;

    Status = MiGetFileSize(File, &FileSize);
    if (!NT_SUCCESS(Status)) goto Fail;

    if (FileSize.QuadPart < (LONGLONG)sizeof(IMAGE_DOS_HEADER))
    {
        Status = STATUS_INVALID_IMAGE_NOT_MZ;
        goto Fail;
    }

    Buffer = ExAllocatePoolWithTag(NonPagedPool, MI_IMAGE_HEADER_READ_SIZE, TAG_MM_SECTION);
    if (!Buffer)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    RtlZeroMemory(Buffer, MI_IMAGE_HEADER_READ_SIZE);
    Status = MiReadFileBytes(File, Buffer, MI_IMAGE_HEADER_READ_SIZE, 0);
    if (!NT_SUCCESS(Status)) goto Fail;

    DosHeader = (PIMAGE_DOS_HEADER)Buffer;
    if (DosHeader->e_magic != IMAGE_DOS_SIGNATURE)
    {
        Status = STATUS_INVALID_IMAGE_NOT_MZ;
        goto Fail;
    }

    if ((DosHeader->e_lfanew <= 0) ||
        ((ULONG)DosHeader->e_lfanew >= MI_IMAGE_HEADER_READ_SIZE - sizeof(IMAGE_NT_HEADERS64)))
    {
        Status = STATUS_INVALID_IMAGE_PROTECT;
        goto Fail;
    }

    NtHeaders = (PIMAGE_NT_HEADERS64)((PUCHAR)Buffer + DosHeader->e_lfanew);
    NtHeaderSize = MI_IMAGE_HEADER_READ_SIZE - DosHeader->e_lfanew;

    Status = MiVerifyImageHeader((PIMAGE_NT_HEADERS)NtHeaders, DosHeader, NtHeaderSize);
    if (!NT_SUCCESS(Status)) goto Fail;

    Status = MiBuildImageSegment(File, NtHeaders, FileSize.QuadPart, &ControlArea);
    if (!NT_SUCCESS(Status)) goto Fail;

    //
    // Before anyone can map it: a moved image must never show a page that
    // has not been fixed up
    //
    if (MayRelocate) MiRelocateImageSegment(File, DosHeader, NtHeaders, FileSize.QuadPart, ControlArea->Segment);

    ExFreePoolWithTag(Buffer, TAG_MM_SECTION);
    MiPublishFileControlArea(File, Placeholder, ControlArea);

    *SegmentOut = ControlArea->Segment;
    return STATUS_SUCCESS;

Fail:
    if (Buffer) ExFreePoolWithTag(Buffer, TAG_MM_SECTION);
    MiPublishFileControlArea(File, Placeholder, NULL);
    return Status;
}

/* SECTION OBJECTS ***********************************************************/

static
ULONG_PTR
MiAssignBasedAddress(
    _In_ UINT64 Size)
{
    ULONG_PTR Base;

    KeAcquireGuardedMutex(&MmSectionBasedMutex);

    Size = ALIGN_UP_BY(Size, _64K);
    if (Size >= MiNextBasedSectionAddress - (ULONG_PTR)MI_LOWEST_USER_ADDRESS)
    {
        KeReleaseGuardedMutex(&MmSectionBasedMutex);
        return 0;
    }

    MiNextBasedSectionAddress -= (ULONG_PTR)Size;
    Base = MiNextBasedSectionAddress;

    KeReleaseGuardedMutex(&MmSectionBasedMutex);
    return Base;
}

static
NTSTATUS
MiCreateSection(
    _Out_ PVOID *SectionObject,
    _In_ ACCESS_MASK DesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ObjectAttributes,
    _In_opt_ PLARGE_INTEGER InputMaximumSize,
    _In_ ULONG SectionPageProtection,
    _In_ ULONG AllocationAttributes,
    _In_opt_ HANDLE FileHandle,
    _In_opt_ PFILE_OBJECT FileObject)
{
    KPROCESSOR_MODE PreviousMode = FileObject ? KernelMode : ExGetPreviousMode();
    PFILE_OBJECT File = NULL;
    PSEGMENT Segment = NULL;
    PSECTION Section;
    ACCESS_MASK FileAccess;
    ULONG ProtectionMask;
    UINT64 MaximumSize;
    ULONG_PTR Base;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(DesiredAccess);

    ProtectionMask = MiMakeProtectionMask(SectionPageProtection);
    if (ProtectionMask == MM_INVALID_PROTECTION) return STATUS_INVALID_PAGE_PROTECTION;
    if (MI_IS_PROTECTION_GUARD(ProtectionMask)) return STATUS_INVALID_PAGE_PROTECTION;

    MaximumSize = InputMaximumSize ? (UINT64)InputMaximumSize->QuadPart : 0;

    if (FileHandle || FileObject)
    {
        if (FileHandle)
        {
            //
            // The file access follows the page protection: execute-only
            // needs FILE_EXECUTE alone
            //
            switch (ProtectionMask & MM_PROTECT_ACCESS)
            {
                case MM_EXECUTE:            FileAccess = FILE_EXECUTE; break;
                case MM_EXECUTE_READ:
                case MM_EXECUTE_WRITECOPY:  FileAccess = FILE_EXECUTE | FILE_READ_DATA; break;
                case MM_EXECUTE_READWRITE:  FileAccess = FILE_EXECUTE | FILE_READ_DATA | FILE_WRITE_DATA; break;
                case MM_READWRITE:          FileAccess = FILE_READ_DATA | FILE_WRITE_DATA; break;
                default:                    FileAccess = FILE_READ_DATA; break;
            }

            if (AllocationAttributes & SEC_IMAGE) FileAccess &= ~FILE_WRITE_DATA;

            Status = ObReferenceObjectByHandle(FileHandle,
                                               FileAccess,
                                               IoFileObjectType,
                                               PreviousMode,
                                               (PVOID *)&File,
                                               NULL);
            if (!NT_SUCCESS(Status)) return Status;
        }
        else
        {
            File = FileObject;
            ObReferenceObject(File);
        }

        if (AllocationAttributes & SEC_IMAGE)
        {
            //
            // Drivers come by file object: the loader copies and relocates
            // them for system space, a user base would be wasted work
            //
            Status = MiCreateImageFileMap(File, (BOOLEAN)(FileHandle != NULL), &Segment);
        }
        else
        {
            Status = MiCreateDataFileMap(File,
                                         &Segment,
                                         &MaximumSize,
                                         ProtectionMask,
                                         AllocationAttributes,
                                         (BOOLEAN)(FileObject != NULL));
        }

        ObDereferenceObject(File);
        if (!NT_SUCCESS(Status)) return Status;
    }
    else
    {
        if (AllocationAttributes & SEC_IMAGE) return STATUS_INVALID_FILE_FOR_SECTION;

        Status = MiCreatePagingFileMap(&Segment, &MaximumSize, ProtectionMask, AllocationAttributes);
        if (!NT_SUCCESS(Status)) return Status;
    }

    Status = ObCreateObject(PreviousMode,
                            MmSectionObjectType,
                            ObjectAttributes,
                            PreviousMode,
                            NULL,
                            sizeof(SECTION),
                            sizeof(SECTION),
                            sizeof(CONTROL_AREA),
                            (PVOID *)&Section);
    if (!NT_SUCCESS(Status))
    {
        MiDereferenceControlArea(Segment->ControlArea);
        return Status;
    }

    RtlZeroMemory(Section, sizeof(SECTION));
    Section->Segment = Segment;
    Section->InitialPageProtection = SectionPageProtection;
    Section->u.Flags.Image = !!(AllocationAttributes & SEC_IMAGE);
    Section->u.Flags.File = (File != NULL);
    Section->u.Flags.Commit = !(AllocationAttributes & SEC_RESERVE);
    Section->u.Flags.Reserve = !!(AllocationAttributes & SEC_RESERVE);
    Section->u.Flags.NoCache = !!(AllocationAttributes & SEC_NOCACHE);
    MI_SECTION_IGNORES_FILE_SIZE(Section) = (FileObject != NULL) && !(AllocationAttributes & SEC_IMAGE);

    if (AllocationAttributes & SEC_IMAGE)
    {
        Section->SizeOfSection.QuadPart = (LONGLONG)Segment->SizeOfSegment;
    }
    else
    {
        Section->SizeOfSection.QuadPart = (LONGLONG)MaximumSize;
    }

    if ((AllocationAttributes & SEC_BASED) && !(AllocationAttributes & SEC_IMAGE))
    {
        Base = MiAssignBasedAddress(Section->SizeOfSection.QuadPart);
        if (!Base)
        {
            ObDereferenceObject(Section);
            return STATUS_NO_MEMORY;
        }

        Section->u.Flags.Based = 1;
        Section->Address.StartingVpn = Base >> PAGE_SHIFT;
        Section->Address.EndingVpn = (Base + Section->SizeOfSection.QuadPart - 1) >> PAGE_SHIFT;
    }

    *SectionObject = Section;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmCreateSection(
    _Out_ PVOID *SectionObject,
    _In_ ACCESS_MASK DesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ObjectAttributes,
    _In_opt_ PLARGE_INTEGER InputMaximumSize,
    _In_ ULONG SectionPageProtection,
    _In_ ULONG AllocationAttributes,
    _In_opt_ HANDLE FileHandle,
    _In_opt_ PFILE_OBJECT FileObject)
{
    return MiCreateSection(SectionObject, DesiredAccess, ObjectAttributes, InputMaximumSize,
                           SectionPageProtection, AllocationAttributes, FileHandle, FileObject);
}

/* SYSTEM SERVICES ***********************************************************/

NTSTATUS
NTAPI
NtCreateSection(
    _Out_ PHANDLE SectionHandle,
    _In_ ACCESS_MASK DesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ObjectAttributes,
    _In_opt_ PLARGE_INTEGER MaximumSize,
    _In_ ULONG SectionPageProtection,
    _In_ ULONG AllocationAttributes,
    _In_opt_ HANDLE FileHandle)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    LARGE_INTEGER SafeMaximumSize;
    PVOID SectionObject;
    HANDLE Handle;
    NTSTATUS Status;

    //
    // Unknown low bits are tolerated: system callers pass them
    //
    if ((AllocationAttributes & SEC_IMAGE) &&
        (AllocationAttributes & (SEC_COMMIT | SEC_RESERVE | SEC_NOCACHE | SEC_NO_CHANGE)))
    {
        return STATUS_INVALID_PARAMETER_6;
    }

    if ((AllocationAttributes & SEC_COMMIT) && (AllocationAttributes & SEC_RESERVE)) return STATUS_INVALID_PARAMETER_6;

    SafeMaximumSize.QuadPart = 0;

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode)
        {
            ProbeForWriteHandle(SectionHandle);
            if (MaximumSize) SafeMaximumSize = ProbeForReadLargeInteger(MaximumSize);
        }
        else if (MaximumSize)
        {
            SafeMaximumSize = *MaximumSize;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if (SafeMaximumSize.QuadPart < 0) return STATUS_INVALID_PARAMETER_4;

    Status = MmCreateSection(&SectionObject,
                             DesiredAccess,
                             ObjectAttributes,
                             &SafeMaximumSize,
                             SectionPageProtection,
                             AllocationAttributes,
                             FileHandle,
                             NULL);
    if (!NT_SUCCESS(Status)) return Status;

    Status = ObInsertObject(SectionObject, NULL, DesiredAccess, 0, NULL, &Handle);
    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            *SectionHandle = Handle;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    return Status;
}

NTSTATUS
NTAPI
NtOpenSection(
    _Out_ PHANDLE SectionHandle,
    _In_ ACCESS_MASK DesiredAccess,
    _In_ POBJECT_ATTRIBUTES ObjectAttributes)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    HANDLE Handle;
    NTSTATUS Status;

    if (PreviousMode != KernelMode)
    {
        _SEH2_TRY
        {
            ProbeForWriteHandle(SectionHandle);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

    Status = ObOpenObjectByName(ObjectAttributes,
                                MmSectionObjectType,
                                PreviousMode,
                                NULL,
                                DesiredAccess,
                                NULL,
                                &Handle);
    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            *SectionHandle = Handle;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    return Status;
}

NTSTATUS
NTAPI
NtQuerySection(
    _In_ HANDLE SectionHandle,
    _In_ SECTION_INFORMATION_CLASS SectionInformationClass,
    _Out_ PVOID SectionInformation,
    _In_ SIZE_T SectionInformationLength,
    _Out_opt_ PSIZE_T ResultLength)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    SECTION_BASIC_INFORMATION BasicInfo;
    PSECTION Section;
    SIZE_T Needed;
    NTSTATUS Status;

    switch (SectionInformationClass)
    {
        case SectionBasicInformation: Needed = sizeof(SECTION_BASIC_INFORMATION); break;
        case SectionImageInformation: Needed = sizeof(SECTION_IMAGE_INFORMATION); break;
        default: return STATUS_INVALID_INFO_CLASS;
    }

    if (SectionInformationLength < Needed) return STATUS_INFO_LENGTH_MISMATCH;

    if (PreviousMode != KernelMode)
    {
        _SEH2_TRY
        {
            ProbeForWrite(SectionInformation, SectionInformationLength, sizeof(ULONG));
            if (ResultLength) ProbeForWriteSize_t(ResultLength);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

    Status = ObReferenceObjectByHandle(SectionHandle,
                                       SECTION_QUERY,
                                       MmSectionObjectType,
                                       PreviousMode,
                                       (PVOID *)&Section,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    if ((SectionInformationClass == SectionImageInformation) && !Section->u.Flags.Image)
    {
        ObDereferenceObject(Section);
        return STATUS_SECTION_NOT_IMAGE;
    }

    _SEH2_TRY
    {
        if (SectionInformationClass == SectionBasicInformation)
        {
            BasicInfo.BaseAddress = Section->u.Flags.Based ? (PVOID)(Section->Address.StartingVpn << PAGE_SHIFT) : NULL;
            BasicInfo.Attributes = 0;
            if (Section->u.Flags.Image) BasicInfo.Attributes |= SEC_IMAGE;
            if (Section->u.Flags.File) BasicInfo.Attributes |= SEC_FILE;
            if (Section->u.Flags.Based) BasicInfo.Attributes |= SEC_BASED;
            if (!Section->u.Flags.Image)
            {
                BasicInfo.Attributes |= Section->u.Flags.Reserve ? SEC_RESERVE : SEC_COMMIT;
            }
            if (Section->u.Flags.NoCache) BasicInfo.Attributes |= SEC_NOCACHE;
            BasicInfo.Size = Section->SizeOfSection;
            *(PSECTION_BASIC_INFORMATION)SectionInformation = BasicInfo;
        }
        else
        {
            *(PSECTION_IMAGE_INFORMATION)SectionInformation = *Section->Segment->u2.ImageInformation;
        }

        if (ResultLength) *ResultLength = Needed;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    ObDereferenceObject(Section);
    return Status;
}

/* QUERIES ON SECTIONS *******************************************************/

VOID
NTAPI
MmGetImageInformation(
    _Out_ PSECTION_IMAGE_INFORMATION ImageInformation)
{
    PSECTION Section = (PSECTION)PsGetCurrentProcess()->SectionObject;

    if (Section && Section->u.Flags.Image && Section->Segment->u2.ImageInformation)
    {
        *ImageInformation = *Section->Segment->u2.ImageInformation;
    }
    else
    {
        RtlZeroMemory(ImageInformation, sizeof(*ImageInformation));
    }
}

PFILE_OBJECT
NTAPI
MmGetFileObjectForSection(
    _In_ PVOID SectionObject)
{
    PSECTION Section = (PSECTION)SectionObject;

    if (!Section || !Section->Segment) return NULL;
    return Section->Segment->ControlArea->FilePointer;
}

static
NTSTATUS
MiQueryFileName(
    _In_ PFILE_OBJECT FileObject,
    _Out_ POBJECT_NAME_INFORMATION *ModuleName)
{
    POBJECT_NAME_INFORMATION NameInfo;
    ULONG ReturnLength = 0;
    NTSTATUS Status;

    NameInfo = ExAllocatePoolWithTag(PagedPool, 1024, TAG_MM);
    if (!NameInfo) return STATUS_INSUFFICIENT_RESOURCES;

    Status = ObQueryNameString(FileObject, NameInfo, 1024, &ReturnLength);
    if (Status == STATUS_INFO_LENGTH_MISMATCH || Status == STATUS_BUFFER_OVERFLOW)
    {
        ExFreePoolWithTag(NameInfo, TAG_MM);
        NameInfo = ExAllocatePoolWithTag(PagedPool, ReturnLength, TAG_MM);
        if (!NameInfo) return STATUS_INSUFFICIENT_RESOURCES;
        Status = ObQueryNameString(FileObject, NameInfo, ReturnLength, &ReturnLength);
    }

    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(NameInfo, TAG_MM);
        return Status;
    }

    *ModuleName = NameInfo;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmGetFileNameForSection(
    _In_ PVOID Section,
    _Out_ POBJECT_NAME_INFORMATION *ModuleName)
{
    PFILE_OBJECT FileObject = MmGetFileObjectForSection(Section);

    if (!FileObject) return STATUS_SECTION_NOT_IMAGE;
    return MiQueryFileName(FileObject, ModuleName);
}

NTSTATUS
NTAPI
MmGetFileNameForAddress(
    _In_ PVOID Address,
    _Out_ PUNICODE_STRING ModuleName)
{
    PEPROCESS Process = PsGetCurrentProcess();
    POBJECT_NAME_INFORMATION NameInfo;
    PFILE_OBJECT FileObject = NULL;
    PMMVAD Vad;
    NTSTATUS Status;

    MiLockProcessAddressSpace(Process);
    Vad = MiLocateVad(Process, Address);
    if (Vad && !Vad->u.VadFlags.PrivateMemory && Vad->ControlArea && Vad->ControlArea->FilePointer)
    {
        FileObject = Vad->ControlArea->FilePointer;
        ObReferenceObject(FileObject);
    }
    MiUnlockProcessAddressSpace(Process);

    if (!FileObject) return STATUS_SECTION_NOT_IMAGE;

    Status = MiQueryFileName(FileObject, &NameInfo);
    ObDereferenceObject(FileObject);
    if (!NT_SUCCESS(Status)) return Status;

    Status = RtlDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE, &NameInfo->Name, ModuleName);
    ExFreePoolWithTag(NameInfo, TAG_MM);
    return Status;
}

NTSTATUS
NTAPI
NtAreMappedFilesTheSame(
    _In_ PVOID File1MappedAsAnImage,
    _In_ PVOID File2MappedAsFile)
{
    PEPROCESS Process = PsGetCurrentProcess();
    PMMVAD Vad1, Vad2;
    PFILE_OBJECT File1 = NULL, File2 = NULL;
    NTSTATUS Status = STATUS_NOT_SAME_DEVICE;

    MiLockProcessAddressSpace(Process);

    Vad1 = MiLocateVad(Process, File1MappedAsAnImage);
    Vad2 = MiLocateVad(Process, File2MappedAsFile);

    if (!Vad1 || !Vad2)
    {
        Status = STATUS_INVALID_ADDRESS;
    }
    else if (Vad1->u.VadFlags.PrivateMemory || !Vad1->ControlArea ||
             Vad2->u.VadFlags.PrivateMemory || !Vad2->ControlArea)
    {
        Status = STATUS_CONFLICTING_ADDRESSES;
    }
    else
    {
        File1 = Vad1->ControlArea->FilePointer;
        File2 = Vad2->ControlArea->FilePointer;
        if (File1 && File2 && (File1->SectionObjectPointer == File2->SectionObjectPointer))
        {
            Status = STATUS_SUCCESS;
        }
    }

    MiUnlockProcessAddressSpace(Process);
    return Status;
}

/* EOF */
