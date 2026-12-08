/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Memory manager services for the cache manager
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * The cache manager maps 256 KB views of a file's data section in system
 * space and asks for pages to be made resident before copying through them.
 * Everything here works on the prototype PTEs of the data control area.
 */

/* HELPERS *******************************************************************/

static
PCONTROL_AREA
MiGetDataControlArea(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer)
{
    PCONTROL_AREA ControlArea = (PCONTROL_AREA)SectionObjectPointer->DataSectionObject;

    if (!ControlArea || ControlArea->u.Flags.BeingCreated || !ControlArea->Segment) return NULL;
    return ControlArea;
}

/* VIEWS *********************************************************************/

NTSTATUS
NTAPI
MmMapViewInSystemSpaceEx(
    _In_ PVOID Section,
    _Outptr_result_bytebuffer_(*ViewSize) PVOID *MappedBase,
    _Inout_ PSIZE_T ViewSize,
    _Inout_ PLARGE_INTEGER SectionOffset,
    _In_ ULONG_PTR Flags)
{
    UNREFERENCED_PARAMETER(Flags);

    if (SectionOffset->QuadPart & (PAGE_SIZE - 1)) return STATUS_MAPPED_ALIGNMENT;

    return MiMapViewInSystemSpace((PSECTION)Section, &MmSession, MappedBase, ViewSize,
                                  (ULONG64)SectionOffset->QuadPart >> PAGE_SHIFT, TRUE);
}

/* RESIDENCY *****************************************************************/

BOOLEAN
NTAPI
MmIsDataSectionResident(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length)
{
    PCONTROL_AREA ControlArea;
    PMMPTE ProtoPte;
    MMPTE TempPte;
    ULONG64 Page, EndPage;
    BOOLEAN Resident = TRUE;
    KIRQL OldIrql;

    if (!Length) return TRUE;

    OldIrql = MiAcquirePfnLock();

    ControlArea = MiGetDataControlArea(SectionObjectPointer);
    if (!ControlArea)
    {
        MiReleasePfnLock(OldIrql);
        return FALSE;
    }

    Page = (ULONG64)Offset >> PAGE_SHIFT;
    EndPage = ((ULONG64)Offset + Length - 1) >> PAGE_SHIFT;

    for (; Page <= EndPage; Page++)
    {
        ProtoPte = MiGetProtoPteForOffset(ControlArea, Page, NULL);
        if (!ProtoPte)
        {
            Resident = FALSE;
            break;
        }

        TempPte = *ProtoPte;
        if (MI_IS_PTE_VALID(TempPte)) continue;

        if (MI_IS_PTE_TRANSITION(TempPte) &&
            !MI_PFN_ELEMENT(MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte))->u3.e1.ReadInProgress)
        {
            continue;
        }

        Resident = FALSE;
        break;
    }

    MiReleasePfnLock(OldIrql);
    return Resident;
}

//
// A page past the valid data length is zero: no need to read it
//
static
VOID
MiMakeZeroProtoPage(
    _In_ PMMPTE ProtoPte)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    MMPTE TempPte;
    KIRQL OldIrql;

    OldIrql = MiAcquirePfnLock();

    TempPte = *ProtoPte;
    if (!MI_IS_PTE_PROTOTYPE(TempPte) || MI_IS_PTE_VALID(TempPte))
    {
        MiReleasePfnLock(OldIrql);
        return;
    }

    while (MiEnsureAvailablePageOrWait(NULL, OldIrql))
    {
        if (ProtoPte->u.Long != TempPte.u.Long)
        {
            MiReleasePfnLock(OldIrql);
            return;
        }
    }

    PageFrameIndex = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
    MiInitializePfn(PageFrameIndex, ProtoPte, FALSE);

    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    Pfn1->u4.Usage = MiPfnUsageFile;

    //
    // Valid for a moment, then straight to standby
    //
    TempPte.u.Long = ((ULONG64)PageFrameIndex << PAGE_SHIFT) | MM_PTE_VALID_MASK;
    MI_WRITE_VALID_PTE(ProtoPte, TempPte);
    MiDecrementShareCount(Pfn1, PageFrameIndex);

    MiReleasePfnLock(OldIrql);
}

NTSTATUS
NTAPI
MmMakeDataSectionResident(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length,
    _In_ PLARGE_INTEGER ValidDataLength)
{
    PCONTROL_AREA ControlArea;
    PMMPTE ProtoPte;
    MMPTE TempPte;
    ULONG64 Page, EndPage;
    ULONG Attempts;
    NTSTATUS Status;
    KIRQL OldIrql;

    if (!Length) return STATUS_SUCCESS;

    OldIrql = MiAcquirePfnLock();
    ControlArea = MiGetDataControlArea(SectionObjectPointer);
    if (ControlArea) ControlArea->NumberOfMappedViews++;
    MiReleasePfnLock(OldIrql);
    if (!ControlArea) return STATUS_NOT_MAPPED_DATA;

    Status = STATUS_SUCCESS;
    Page = (ULONG64)Offset >> PAGE_SHIFT;
    EndPage = ((ULONG64)Offset + Length - 1) >> PAGE_SHIFT;

    for (; Page <= EndPage; Page++)
    {
        ProtoPte = MiGetProtoPteForOffset(ControlArea, Page, NULL);
        if (!ProtoPte) break;

        for (Attempts = 0; Attempts < 8; Attempts++)
        {
            TempPte = *ProtoPte;
            if (MI_IS_PTE_VALID(TempPte) || MI_IS_PTE_TRANSITION(TempPte)) break;

            if (ValidDataLength && ((LONGLONG)(Page << PAGE_SHIFT) >= ValidDataLength->QuadPart))
            {
                MiMakeZeroProtoPage(ProtoPte);
                continue;
            }

            Status = MiReadPrototypePte(ProtoPte);
            if (!NT_SUCCESS(Status)) break;
        }

        if (!NT_SUCCESS(Status)) break;
    }

    OldIrql = MiAcquirePfnLock();
    ControlArea->NumberOfMappedViews--;
    MiCheckControlArea(ControlArea, OldIrql);

    return Status;
}

/* DIRTY STATE ***************************************************************/

NTSTATUS
NTAPI
MmMakeSegmentDirty(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_ LONGLONG Offset,
    _In_ ULONG Length)
{
    PCONTROL_AREA ControlArea;
    PMMPTE ProtoPte;
    MMPTE TempPte;
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    ULONG64 Page, EndPage;
    KIRQL OldIrql;

    if (!Length) return STATUS_SUCCESS;

    OldIrql = MiAcquirePfnLock();

    ControlArea = MiGetDataControlArea(SectionObjectPointer);
    if (!ControlArea)
    {
        MiReleasePfnLock(OldIrql);
        return STATUS_NOT_MAPPED_DATA;
    }

    Page = (ULONG64)Offset >> PAGE_SHIFT;
    EndPage = ((ULONG64)Offset + Length - 1) >> PAGE_SHIFT;

    for (; Page <= EndPage; Page++)
    {
        ProtoPte = MiGetProtoPteForOffset(ControlArea, Page, NULL);
        if (!ProtoPte) break;

        TempPte = *ProtoPte;
        if (MI_IS_PTE_VALID(TempPte))
        {
            PageFrameIndex = MI_GET_PAGE_FRAME_FROM_PTE(&TempPte);
        }
        else if (MI_IS_PTE_TRANSITION(TempPte))
        {
            PageFrameIndex = MI_GET_PAGE_FRAME_FROM_TRANSITION_PTE(&TempPte);
        }
        else
        {
            continue;
        }

        Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
        if (Pfn1->u3.e1.Modified) continue;

        Pfn1->u3.e1.Modified = 1;

        //
        // A clean page on standby moves to the modified list
        //
        if ((Pfn1->u3.e2.ReferenceCount == 0) && (Pfn1->u3.e1.PageLocation == StandbyPageList))
        {
            MiUnlinkPageFromList(Pfn1);
            MiInsertPageInList(&MmModifiedPageListHead, PageFrameIndex);
        }
    }

    MiReleasePfnLock(OldIrql);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MmFlushSegment(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ ULONG Length,
    _Out_opt_ PIO_STATUS_BLOCK Iosb)
{
    IO_STATUS_BLOCK LocalIosb;
    NTSTATUS Status;

    Status = MmFlushSection(SectionObjectPointer, Offset, Length, &LocalIosb, FALSE);
    if (Iosb) *Iosb = LocalIosb;
    return Status;
}

BOOLEAN
NTAPI
MmPurgeSegment(
    _In_ PSECTION_OBJECT_POINTERS SectionObjectPointer,
    _In_opt_ PLARGE_INTEGER Offset,
    _In_ ULONG Length)
{
    return MmPurgeSection(SectionObjectPointer, Offset, Length, FALSE);
}

/* ZERO PAGE *****************************************************************/

PFN_NUMBER
NTAPI
MmGetZeroPage(VOID)
{
    PFN_NUMBER PageFrameIndex;
    PMMPFN Pfn1;
    KIRQL OldIrql;

    //
    // A permanently referenced zeroed page nobody maps
    //
    OldIrql = MiAcquirePfnLock();
    while (MiEnsureAvailablePageOrWait(NULL, OldIrql))
    {
        NOTHING;
    }

    PageFrameIndex = MiRemoveZeroPage(MI_GET_NEXT_COLOR());
    Pfn1 = MI_PFN_ELEMENT(PageFrameIndex);
    Pfn1->u3.e2.ReferenceCount = 1;
    Pfn1->u3.e1.PageLocation = ActiveAndValid;
    Pfn1->u3.e1.CacheAttribute = MiCached;
    Pfn1->u4.Usage = MiPfnUsageDriverLocked;
    MiReleasePfnLock(OldIrql);

    return PageFrameIndex;
}

/* EOF */
