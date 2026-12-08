/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VidMm, the video memory manager: internal declarations
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _VIDMM_H_
#define _VIDMM_H_

#define VIDMM_TAG               'mVxD'

/* Segments as D3DKMTQueryStatistics numbers them */
typedef enum _VIDMM_SEGMENT_ID
{
    VidMmSegmentSystem = 0,     /* aperture: sections in system memory */
    VidMmSegmentLocal,          /* memory of the GPU, once a driver reports one */
    VidMmSegmentCount
} VIDMM_SEGMENT_ID;

typedef struct _VIDMM_SEGMENT_STATS
{
    ULONGLONG CommitLimit;
    ULONGLONG BytesCommitted;
    ULONGLONG BytesResident;
    ULONG AllocationCount;
} VIDMM_SEGMENT_STATS, *PVIDMM_SEGMENT_STATS;

/* Backing store of one D3DKMT allocation. dxgkrnl embeds it in its object */
typedef struct _VIDMM_ALLOCATION
{
    VIDMM_SEGMENT_ID Segment;
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    SIZE_T Size;
    D3DDDIFORMAT Format;
    HANDLE Section;
    PVOID KernelView;
    PVOID UserView;                 /* mapped on the first lock */
    PEPROCESS UserProcess;
} VIDMM_ALLOCATION, *PVIDMM_ALLOCATION;

NTSTATUS NTAPI VidMmInitialize(VOID);

NTSTATUS
NTAPI
VidMmCommitAllocation(
    _Out_ PVIDMM_ALLOCATION Alloc,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ D3DDDIFORMAT Format);

VOID
NTAPI
VidMmReleaseAllocation(
    _Inout_ PVIDMM_ALLOCATION Alloc,
    _In_ BOOLEAN ProcessIsGone);

/* Maps the allocation into the current process, once */
NTSTATUS
NTAPI
VidMmMapUserView(
    _Inout_ PVIDMM_ALLOCATION Alloc,
    _Out_ PVOID *UserView);

NTSTATUS
NTAPI
VidMmQuerySegment(
    _In_ ULONG Segment,
    _Out_ PVIDMM_SEGMENT_STATS Stats);

/* A hardware driver that has memory of its own reports it here */
VOID
NTAPI
VidMmSetLocalSegment(
    _In_ ULONGLONG Bytes);

#endif /* _VIDMM_H_ */
