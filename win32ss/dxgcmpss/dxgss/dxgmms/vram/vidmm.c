/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VidMm, the video memory manager
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dxgmms.h"

#define NDEBUG
#include <debug.h>

/*
 * Only the aperture segment is backed for now: an allocation is a section,
 * seen by the kernel in system space at all times and by its owner through a
 * view mapped on the first lock. The local segment is bookkeeping for drivers
 * that report their memory, nothing is placed in it yet.
 */

static KSPIN_LOCK VidMmLock;
static VIDMM_SEGMENT_STATS VidMmSegment[VidMmSegmentCount];

NTSTATUS
NTAPI
VidMmInitialize(VOID)
{
    SYSTEM_BASIC_INFORMATION Basic;

    KeInitializeSpinLock(&VidMmLock);
    RtlZeroMemory(VidMmSegment, sizeof(VidMmSegment));

    /* Half of the physical memory, as the aperture of Windows is sized */
    if (NT_SUCCESS(ZwQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL)))
    {
        VidMmSegment[VidMmSegmentSystem].CommitLimit =
            (ULONGLONG)Basic.NumberOfPhysicalPages * Basic.PageSize / 2;
    }

    return STATUS_SUCCESS;
}

static
VOID
VidMmpAccount(
    _In_ VIDMM_SEGMENT_ID Segment,
    _In_ LONGLONG Bytes)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&VidMmLock, &OldIrql);
    VidMmSegment[Segment].BytesCommitted += Bytes;
    VidMmSegment[Segment].BytesResident += Bytes;
    VidMmSegment[Segment].AllocationCount += Bytes > 0 ? 1 : -1;
    KeReleaseSpinLock(&VidMmLock, OldIrql);
}

NTSTATUS
NTAPI
VidMmCommitAllocation(
    _Out_ PVIDMM_ALLOCATION Alloc,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ D3DDDIFORMAT Format)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    LARGE_INTEGER MaxSize;
    PVOID SectionObject;
    SIZE_T ViewSize = 0;
    NTSTATUS Status;

    RtlZeroMemory(Alloc, sizeof(*Alloc));
    Alloc->Segment = VidMmSegmentSystem;
    Alloc->Width = Width;
    Alloc->Height = Height;
    Alloc->Format = Format;
    Alloc->Pitch = Width * 4;
    Alloc->Size = (SIZE_T)Alloc->Pitch * Height;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    MaxSize.QuadPart = Alloc->Size;
    Status = ZwCreateSection(&Alloc->Section, SECTION_ALL_ACCESS, &ObjectAttributes,
                             &MaxSize, PAGE_READWRITE, SEC_COMMIT, NULL);
    if (!NT_SUCCESS(Status))
    {
        Alloc->Section = NULL;
        return Status;
    }

    Status = ObReferenceObjectByHandle(Alloc->Section, SECTION_ALL_ACCESS, NULL,
                                       KernelMode, &SectionObject, NULL);
    if (NT_SUCCESS(Status))
    {
        Status = MmMapViewInSystemSpace(SectionObject, &Alloc->KernelView, &ViewSize);
        ObDereferenceObject(SectionObject);
    }

    if (!NT_SUCCESS(Status) || !Alloc->KernelView)
    {
        Alloc->KernelView = NULL;
        ZwClose(Alloc->Section);
        Alloc->Section = NULL;
        return NT_SUCCESS(Status) ? STATUS_NO_MEMORY : Status;
    }

    VidMmpAccount(Alloc->Segment, (LONGLONG)Alloc->Size);
    return STATUS_SUCCESS;
}

VOID
NTAPI
VidMmReleaseAllocation(
    _Inout_ PVIDMM_ALLOCATION Alloc,
    _In_ BOOLEAN ProcessIsGone)
{
    if (Alloc->UserView && !ProcessIsGone && Alloc->UserProcess == PsGetCurrentProcess())
        ZwUnmapViewOfSection(ZwCurrentProcess(), Alloc->UserView);
    Alloc->UserView = NULL;

    if (Alloc->KernelView)
    {
        MmUnmapViewInSystemSpace(Alloc->KernelView);
        Alloc->KernelView = NULL;
        VidMmpAccount(Alloc->Segment, -(LONGLONG)Alloc->Size);
    }

    if (Alloc->Section)
    {
        ZwClose(Alloc->Section);
        Alloc->Section = NULL;
    }
}

NTSTATUS
NTAPI
VidMmMapUserView(
    _Inout_ PVIDMM_ALLOCATION Alloc,
    _Out_ PVOID *UserView)
{
    SIZE_T ViewSize = 0;
    PVOID Base = NULL;
    NTSTATUS Status;

    if (!Alloc->UserView)
    {
        Status = ZwMapViewOfSection(Alloc->Section, ZwCurrentProcess(), &Base, 0, 0, NULL,
                                    &ViewSize, ViewUnmap, 0, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return Status;

        Alloc->UserView = Base;
        Alloc->UserProcess = PsGetCurrentProcess();
    }

    *UserView = Alloc->UserView;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
VidMmQuerySegment(
    _In_ ULONG Segment,
    _Out_ PVIDMM_SEGMENT_STATS Stats)
{
    KIRQL OldIrql;

    if (Segment >= VidMmSegmentCount)
        return STATUS_INVALID_PARAMETER;

    KeAcquireSpinLock(&VidMmLock, &OldIrql);
    *Stats = VidMmSegment[Segment];
    KeReleaseSpinLock(&VidMmLock, OldIrql);
    return STATUS_SUCCESS;
}

VOID
NTAPI
VidMmSetLocalSegment(
    _In_ ULONGLONG Bytes)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&VidMmLock, &OldIrql);
    VidMmSegment[VidMmSegmentLocal].CommitLimit = Bytes;
    KeReleaseSpinLock(&VidMmLock, OldIrql);
}
