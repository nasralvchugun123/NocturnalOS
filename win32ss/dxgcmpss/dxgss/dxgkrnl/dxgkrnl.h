/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     dxgkrnl internals: handle manager, adapter, devices, allocations, vsync
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _DXGKRNL_H_
#define _DXGKRNL_H_

#include <dxgmms.h>
#include <ntstrsafe.h>

#include "dpiport.h"

#define DXGK_TAG_GENERIC    'kgxD'
#define DXGK_TAG_HANDLE     'hgxD'
#define DXGK_TAG_ALLOC      'agxD'

/* There is one VidPn source for now: the display win32k drives */
#define DXGK_MAX_SOURCES        1

/* Sanity limits of the software adapter */
#define DXGK_MAX_SURFACE_DIM    16384
#define DXGK_MAX_SUBRECTS       256
#define DXGK_MAX_ALLOCS_PER_CALL 64

/* HANDLE MANAGER *************************************************************/

typedef enum _DXGK_HMGR_TYPE
{
    DxgkHandleFree = 0,
    DxgkHandleAdapter,
    DxgkHandleDevice,
    DxgkHandleContext,
    DxgkHandleResource,
    DxgkHandleAllocation,
    DxgkHandleSyncObject
} DXGK_HMGR_TYPE;

/* 0x40000000 | index << 6 | generation, like the real thing looks */
#define DXGK_HANDLE_BASE        0x40000000u
#define DXGK_HANDLE_INDEX(h)    (((h) & 0x3FFFFFC0u) >> 6)
#define DXGK_HANDLE_GEN(h)      ((h) & 0x3Fu)
#define DXGK_HANDLE_LIMIT       0x10000

typedef struct _DXGK_HANDLE_ENTRY
{
    DXGK_HMGR_TYPE Type;
    ULONG Generation;
    PVOID Object;
    PEPROCESS Process;
} DXGK_HANDLE_ENTRY, *PDXGK_HANDLE_ENTRY;

/* OBJECTS ********************************************************************/

struct _DXGK_ADAPTER;
struct _DXGK_DEVICE;

/* An emulated scan out with its vertical blank clock */
typedef struct _DXGK_SOURCE
{
    ULONG Id;
    BOOLEAN ModeValid;
    RXGK_DISPLAY_MODE Mode;
    /* vsync */
    KTIMER Timer;
    KDPC Dpc;
    KEVENT VBlankEvent;
    KSPIN_LOCK Lock;
    BOOLEAN Running;
    LONGLONG PeriodQpc;
    LONGLONG NextQpc;
    LARGE_INTEGER QpcFrequency;
    LARGE_INTEGER LastVBlankQpc;
    ULONGLONG VBlankCount;
    /* Nobody waited for a while: the clock is stopped until the next wait */
    BOOLEAN Parked;
    ULONG cWaits;
    ULONG cWaitsSeen;
    ULONG cQuietBlanks;
    ULONG cParkAfter;
    /* statistics */
    ULONGLONG PresentCount;
    ULONGLONG ComposeCount;
    ULONGLONG PixelsPresented;
} DXGK_SOURCE, *PDXGK_SOURCE;

/* Source lock held: counts the blanks a parked clock skipped */
VOID
DxgkSourceCatchUp(
    _Inout_ PDXGK_SOURCE Source,
    _In_ LONGLONG NowQpc);

/* The physical adapter. Rendering is done by the processor */
typedef struct _DXGK_ADAPTER
{
    LUID Luid;
    WCHAR Description[64];
    ULONG OpenCount;
    DXGK_SOURCE Source[DXGK_MAX_SOURCES];
} DXGK_ADAPTER, *PDXGK_ADAPTER;

/* What D3DKMTOpenAdapterFrom* gives a process */
typedef struct _DXGK_ADAPTER_HANDLE
{
    PDXGK_ADAPTER Adapter;
    D3DKMT_HANDLE Handle;
    ULONG VidPnSourceId;
    LIST_ENTRY DeviceList;
} DXGK_ADAPTER_HANDLE, *PDXGK_ADAPTER_HANDLE;

typedef struct _DXGK_DEVICE
{
    LIST_ENTRY Link;                /* in the adapter handle */
    D3DKMT_HANDLE Handle;
    PDXGK_ADAPTER_HANDLE AdapterHandle;
    LIST_ENTRY ContextList;
    LIST_ENTRY ResourceList;        /* resources and lone allocations */
    ULONG PresentCount;
} DXGK_DEVICE, *PDXGK_DEVICE;

typedef struct _DXGK_CONTEXT
{
    LIST_ENTRY Link;
    D3DKMT_HANDLE Handle;
    PDXGK_DEVICE Device;
    INT Priority;
    PVIDSCH_CONTEXT Sched;          /* on the software node, NULL without a scheduler */
} DXGK_CONTEXT, *PDXGK_CONTEXT;

/* A resource groups allocations. A lone allocation gets an anonymous one */
typedef struct _DXGK_RESOURCE
{
    LIST_ENTRY Link;
    D3DKMT_HANDLE Handle;           /* 0 when anonymous */
    PDXGK_DEVICE Device;
    LIST_ENTRY AllocationList;
} DXGK_RESOURCE, *PDXGK_RESOURCE;

/* System memory surface, backed by a section */
typedef struct _DXGK_ALLOCATION
{
    LIST_ENTRY Link;
    D3DKMT_HANDLE Handle;
    PDXGK_RESOURCE Resource;
    VIDMM_ALLOCATION Mem;           /* the backing store, dxgmms2 owns it */
    ULONG LockCount;                /* user mode locks */
    ULONG PinCount;                 /* presents in flight */
    BOOLEAN Deleted;
} DXGK_ALLOCATION, *PDXGK_ALLOCATION;

/* GLOBALS ********************************************************************/

extern FAST_MUTEX DxgkGlobalLock;
extern DXGK_ADAPTER DxgkAdapter;
extern RXGK_WIN32K_CALLBACKS DxgkWin32k;
extern BOOLEAN DxgkWin32kLinked;

#define DxgkLock()      ExAcquireFastMutex(&DxgkGlobalLock)
#define DxgkUnlock()    ExReleaseFastMutex(&DxgkGlobalLock)

/* hmgr.c */
NTSTATUS DxgkHmgrInitialize(VOID);
VOID DxgkHmgrCleanup(VOID);
D3DKMT_HANDLE DxgkHmgrAllocate(_In_ DXGK_HMGR_TYPE Type, _In_ PVOID Object);
PVOID DxgkHmgrLookup(_In_ D3DKMT_HANDLE Handle, _In_ DXGK_HMGR_TYPE Type);
VOID DxgkHmgrFree(_In_ D3DKMT_HANDLE Handle);
D3DKMT_HANDLE DxgkHmgrNextOfProcess(_In_ PEPROCESS Process, _In_ DXGK_HMGR_TYPE Type, _Out_ PVOID *Object);

/* adapter.c */
VOID DxgkAdapterInitialize(VOID);
VOID DxgkAdapterShutdown(VOID);
PDXGK_SOURCE DxgkGetSource(_In_ ULONG VidPnSourceId);
NTSTATUS NTAPI DxgkSetDisplayMode(_In_ ULONG VidPnSourceId, _In_ const RXGK_DISPLAY_MODE *Mode);
NTSTATUS NTAPI DxgkWaitForVBlank(_In_ ULONG VidPnSourceId, _In_ ULONG TimeoutMs);
VOID NTAPI DxgkNotifyCompose(_In_ ULONG VidPnSourceId, _In_ ULONGLONG Pixels);
VOID NTAPI DxgkQueryFrameStats(_In_ ULONG VidPnSourceId, _Out_ PRXGK_FRAME_STATS Stats);
NTSTATUS NTAPI DxgkOpenAdapter(_In_ ULONG VidPnSourceId, _Out_ D3DKMT_HANDLE *phAdapter, _Out_ LUID *pLuid);
VOID DxgkCloseAdapterHandle(_In_ PDXGK_ADAPTER_HANDLE AdapterHandle);

DXGADAPTER_CLOSEADAPTER DxgkCloseAdapter;
DXGADAPTER_QUERYADAPTERINFO DxgkQueryAdapterInfo;
DXGADAPTER_QUERYSTATISTICS DxgkQueryStatistics;
DXGADAPTER_GETDISPLAYMODELIST DxgkGetDisplayModeList;
DXGADAPTER_GETSCANLINE DxgkGetScanLine;
DXGADAPTER_WAITFORVERTICALBLANKEVENT DxgkWaitForVerticalBlankEvent;
DXGADAPTER_CHECKMONITORPOWERSTATE DxgkCheckMonitorPowerState;

/* main.c */
NTSTATUS DxgkCaptureUser(_Out_ PVOID Dest, _In_ const VOID *UserSrc, _In_ SIZE_T Size);
NTSTATUS DxgkWriteUser(_Out_ PVOID UserDest, _In_ const VOID *Src, _In_ SIZE_T Size);

/* device.c */
VOID DxgkDestroyDevice(_In_ PDXGK_DEVICE Device);
VOID NTAPI DxgkProcessCleanup(_In_ PVOID Process);

DXGADAPTER_CREATEDEVICE DxgkCreateDevice;
DXGADAPTER_DESTROYDEVICE DxgkDestroyDeviceThunk;
DXGADAPTER_CREATECONTEXT DxgkCreateContext;
DXGADAPTER_DESTROYCONTEXT DxgkDestroyContextThunk;
DXGADAPTER_GETDEVICESTATE DxgkGetDeviceState;
DXGADAPTER_GETCONTEXTSCHEDULINGPRIORITY DxgkGetContextSchedulingPriority;
DXGADAPTER_SETCONTEXTSCHEDULINGPRIORITY DxgkSetContextSchedulingPriority;
DXGADAPTER_WAITFORIDLE DxgkWaitForIdle;
DXGADAPTER_CREATEALLOCATION DxgkCreateAllocation;
DXGADAPTER_DESTROYALLOCATION DxgkDestroyAllocation;
DXGADAPTER_LOCK DxgkLockAllocation;
DXGADAPTER_UNLOCK DxgkUnlockAllocation;
DXGADAPTER_PRESENT DxgkPresent;
DXGADAPTER_CHECKOCCLUSION DxgkCheckOcclusion;
DXGADAPTER_SETQUEUEDLIMIT DxgkSetQueuedLimit;

#endif /* _DXGKRNL_H_ */
