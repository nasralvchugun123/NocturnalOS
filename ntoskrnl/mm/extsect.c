/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Growing data file sections
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * A data segment grows in place while its PTE array has room; beyond that
 * an extension subsection with its own array is chained at the end.
 */

/* GLOBALS *******************************************************************/

#define MI_EXTENSION_ROUNDING               64          // PTEs (256 KB)

/* HELPERS *******************************************************************/

//
// Record the new end of file data in the subsections
//
static
VOID
MiSetSubsectionDataLength(
    _In_ PCONTROL_AREA ControlArea,
    _In_ ULONG64 FileSize)
{
    PSUBSECTION Subsection;
    ULONG64 Start, Bytes, Capacity;

    Start = 0;
    for (Subsection = MI_FIRST_SUBSECTION(ControlArea); Subsection; Subsection = Subsection->NextSubsection)
    {
        Capacity = (ULONG64)Subsection->PtesInSubsection << PAGE_SHIFT;
        Bytes = (FileSize > Start) ? min(FileSize - Start, Capacity) : 0;

        //
        // Data only ever grows here: pages already read stay what they are
        //
        if (Bytes > (((ULONG64)Subsection->NumberOfFullSectors << 9) +
                     Subsection->u.SubsectionFlags.SectorEndOffset))
        {
            Subsection->NumberOfFullSectors = (ULONG)(Bytes >> 9);
            Subsection->u.SubsectionFlags.SectorEndOffset = (ULONG)(Bytes & 511);
        }
        Start += Capacity;
    }
}

/* EXTENSION *****************************************************************/

NTSTATUS
NTAPI
MmExtendSection(
    _In_ PVOID SectionObject,
    _Inout_ PLARGE_INTEGER NewSize)
{
    PSECTION Section = (PSECTION)SectionObject;
    PCONTROL_AREA ControlArea;
    PSEGMENT Segment;
    PSUBSECTION Subsection, Last;
    PMMPTE NewPtes;
    ULONG64 Capacity, Needed, StartSector;
    ULONG Extra, i;
    MMPTE TempPte;
    LARGE_INTEGER FileSize;
    KIRQL OldIrql;
    NTSTATUS Status;

    if (Section->u.Flags.Image) return STATUS_SECTION_NOT_EXTENDED;
    if (NewSize->QuadPart <= Section->SizeOfSection.QuadPart)
    {
        NewSize->QuadPart = Section->SizeOfSection.QuadPart;
        return STATUS_SUCCESS;
    }

    Segment = Section->Segment;
    ControlArea = Segment->ControlArea;

    //
    // Paging file backed sections cannot grow
    //
    if (!ControlArea->FilePointer) return STATUS_SECTION_NOT_EXTENDED;

    ExAcquireResourceExclusiveLite(&MmSectionExtendResource, TRUE);

    Capacity = 0;
    Last = NULL;
    for (Subsection = MI_FIRST_SUBSECTION(ControlArea); Subsection; Subsection = Subsection->NextSubsection)
    {
        Capacity += (ULONG64)Subsection->PtesInSubsection << PAGE_SHIFT;
        Last = Subsection;
    }

    Needed = (ULONG64)NewSize->QuadPart;

    if (Needed > Capacity)
    {
        Extra = (ULONG)ALIGN_UP_BY(BYTES_TO_PAGES(Needed - Capacity), MI_EXTENSION_ROUNDING);

        Subsection = ExAllocatePoolZero(NonPagedPool, sizeof(SUBSECTION), TAG_MM_SUBSECTION);
        NewPtes = ExAllocatePoolWithTag(PagedPool, (SIZE_T)Extra * sizeof(MMPTE), TAG_MM_SEGMENT);
        if (!Subsection || !NewPtes)
        {
            if (Subsection) ExFreePoolWithTag(Subsection, TAG_MM_SUBSECTION);
            if (NewPtes) ExFreePoolWithTag(NewPtes, TAG_MM_SEGMENT);
            ExReleaseResourceLite(&MmSectionExtendResource);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        StartSector = Capacity >> 9;

        Subsection->ControlArea = ControlArea;
        Subsection->u.SubsectionFlags.Protection = MM_EXECUTE_READWRITE;
        Subsection->u.SubsectionFlags.ReadWrite = 1;
        Subsection->StartingSector = (ULONG)StartSector;
        Subsection->SubsectionBase = NewPtes;
        Subsection->PtesInSubsection = Extra;
        Subsection->NextSubsection = NULL;

        MI_MAKE_SUBSECTION_PTE(&TempPte, Subsection, MM_EXECUTE_READWRITE);
        for (i = 0; i < Extra; i++) NewPtes[i] = TempPte;

        OldIrql = MiAcquirePfnLock();
        Last->NextSubsection = Subsection;
        Segment->TotalNumberOfPtes += Extra;
        MiReleasePfnLock(OldIrql);
    }

    //
    // The file grows with the section
    //
    if (MI_SECTION_IGNORES_FILE_SIZE(Section))
    {
        //
        // The file system is extending its own file through the cache
        // manager: asking it anything now would come back to it
        //
        FileSize = *NewSize;
        Status = STATUS_UNSUCCESSFUL;
    }
    else
    {
        Status = MiGetFileSize(ControlArea->FilePointer, &FileSize);
        if (!NT_SUCCESS(Status)) FileSize = *NewSize;
    }

    if (NT_SUCCESS(Status) && (FileSize.QuadPart < NewSize->QuadPart) && !Section->u.Flags.Reserve)
    {
        FileSize = *NewSize;
        Status = MiSetFileSize(ControlArea->FilePointer, &FileSize);
        if (!NT_SUCCESS(Status)) (VOID)MiGetFileSize(ControlArea->FilePointer, &FileSize);
    }

    OldIrql = MiAcquirePfnLock();
    MiSetSubsectionDataLength(ControlArea, max((ULONG64)FileSize.QuadPart, (ULONG64)NewSize->QuadPart));
    if ((ULONG64)NewSize->QuadPart > Segment->SizeOfSegment) Segment->SizeOfSegment = NewSize->QuadPart;
    Section->SizeOfSection = *NewSize;
    MiReleasePfnLock(OldIrql);

    ExReleaseResourceLite(&MmSectionExtendResource);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NtExtendSection(
    _In_ HANDLE SectionHandle,
    _Inout_ PLARGE_INTEGER NewMaximumSize)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    LARGE_INTEGER SafeNewSize;
    PSECTION Section;
    NTSTATUS Status;

    _SEH2_TRY
    {
        if (PreviousMode != KernelMode) ProbeForWriteLargeInteger(NewMaximumSize);
        SafeNewSize = *NewMaximumSize;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    Status = ObReferenceObjectByHandle(SectionHandle,
                                       SECTION_EXTEND_SIZE,
                                       MmSectionObjectType,
                                       PreviousMode,
                                       (PVOID *)&Section,
                                       NULL);
    if (!NT_SUCCESS(Status)) return Status;

    if (!Section->u.Flags.File || Section->u.Flags.Image)
    {
        ObDereferenceObject(Section);
        return STATUS_SECTION_NOT_EXTENDED;
    }

    Status = MmExtendSection(Section, &SafeNewSize);
    ObDereferenceObject(Section);

    if (NT_SUCCESS(Status))
    {
        _SEH2_TRY
        {
            *NewMaximumSize = SafeNewSize;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    return Status;
}

/* EOF */
