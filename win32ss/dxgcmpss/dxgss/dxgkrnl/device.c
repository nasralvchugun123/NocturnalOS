/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Devices, contexts, system memory allocations and the software present
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dxgkrnl.h"

#define NDEBUG
#include <debug.h>

/* Everything below runs under the global lock, except the present itself:
 * that calls into win32k, which takes its own locks and may wait */

/* ALLOCATIONS ****************************************************************/


static
VOID
DxgkFreeAllocationMemory(
    _In_ PDXGK_ALLOCATION Allocation,
    _In_ BOOLEAN ProcessIsGone)
{
    VidMmReleaseAllocation(&Allocation->Mem, ProcessIsGone);
    ExFreePoolWithTag(Allocation, DXGK_TAG_ALLOC);
}

static
VOID
DxgkDestroyAllocationObject(
    _In_ PDXGK_ALLOCATION Allocation,
    _In_ BOOLEAN ProcessIsGone)
{
    RemoveEntryList(&Allocation->Link);
    DxgkHmgrFree(Allocation->Handle);
    Allocation->Handle = 0;

    if (Allocation->PinCount)
    {
        /* A present is in flight: it frees the memory when it is through */
        Allocation->Deleted = TRUE;
        InitializeListHead(&Allocation->Link);
        return;
    }

    DxgkFreeAllocationMemory(Allocation, ProcessIsGone);
}

static
VOID
DxgkDestroyResource(
    _In_ PDXGK_RESOURCE Resource,
    _In_ BOOLEAN ProcessIsGone)
{
    while (!IsListEmpty(&Resource->AllocationList))
    {
        PDXGK_ALLOCATION Allocation = CONTAINING_RECORD(Resource->AllocationList.Flink,
                                                        DXGK_ALLOCATION,
                                                        Link);
        DxgkDestroyAllocationObject(Allocation, ProcessIsGone);
    }

    RemoveEntryList(&Resource->Link);
    if (Resource->Handle)
        DxgkHmgrFree(Resource->Handle);
    ExFreePoolWithTag(Resource, DXGK_TAG_GENERIC);
}

static
NTSTATUS
DxgkCreateAllocationObject(
    _In_ const RXGK_SWALLOC_INFO *Info,
    _Out_ PDXGK_ALLOCATION *OutAllocation)
{
    PDXGK_ALLOCATION Allocation;
    NTSTATUS Status;

    *OutAllocation = NULL;

    if (Info->Magic != RXGK_SWALLOC_MAGIC ||
        Info->Width == 0 || Info->Height == 0 ||
        Info->Width > DXGK_MAX_SURFACE_DIM || Info->Height > DXGK_MAX_SURFACE_DIM ||
        (Info->Format != D3DDDIFMT_X8R8G8B8 && Info->Format != D3DDDIFMT_A8R8G8B8))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Allocation = ExAllocatePoolWithTag(PagedPool, sizeof(*Allocation), DXGK_TAG_ALLOC);
    if (!Allocation)
        return STATUS_NO_MEMORY;

    RtlZeroMemory(Allocation, sizeof(*Allocation));

    Status = VidMmCommitAllocation(&Allocation->Mem, Info->Width, Info->Height, Info->Format);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Allocation, DXGK_TAG_ALLOC);
        return Status;
    }

    *OutAllocation = Allocation;
    return STATUS_SUCCESS;
}

NTSTATUS
DxgkCreateAllocation(
    _Inout_ D3DKMT_CREATEALLOCATION *UserData)
{
    D3DKMT_CREATEALLOCATION Data;
    D3DDDI_ALLOCATIONINFO *Infos = NULL;
    RXGK_SWALLOC_INFO *Privates = NULL;
    PDXGK_ALLOCATION *Created = NULL;
    PDXGK_DEVICE Device;
    PDXGK_RESOURCE Resource = NULL;
    BOOLEAN NewResource = FALSE;
    NTSTATUS Status;
    ULONG i, Count;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    Count = Data.NumAllocations;
    if (Count == 0 || Count > DXGK_MAX_ALLOCS_PER_CALL || !Data.pAllocationInfo)
        return STATUS_INVALID_PARAMETER;

    /* Standard allocations, shared ones and opened ones need a real driver */
    if (Data.Flags.CreateShared || Data.Flags.ExistingSysMem)
        return STATUS_NOT_SUPPORTED;

    Infos = ExAllocatePoolWithTag(PagedPool, Count * sizeof(*Infos), DXGK_TAG_GENERIC);
    Privates = ExAllocatePoolWithTag(PagedPool, Count * sizeof(*Privates), DXGK_TAG_GENERIC);
    Created = ExAllocatePoolWithTag(PagedPool, Count * sizeof(*Created), DXGK_TAG_GENERIC);
    if (!Infos || !Privates || !Created)
    {
        Status = STATUS_NO_MEMORY;
        goto Exit;
    }
    RtlZeroMemory(Created, Count * sizeof(*Created));

    Status = DxgkCaptureUser(Infos, Data.pAllocationInfo, Count * sizeof(*Infos));
    if (!NT_SUCCESS(Status))
        goto Exit;

    for (i = 0; i < Count; i++)
    {
        if (Infos[i].pSystemMem || !Infos[i].pPrivateDriverData ||
            Infos[i].PrivateDriverDataSize < sizeof(RXGK_SWALLOC_INFO))
        {
            Status = STATUS_INVALID_PARAMETER;
            goto Exit;
        }

        Status = DxgkCaptureUser(&Privates[i], Infos[i].pPrivateDriverData, sizeof(Privates[i]));
        if (!NT_SUCCESS(Status))
            goto Exit;
    }

    for (i = 0; i < Count; i++)
    {
        Status = DxgkCreateAllocationObject(&Privates[i], &Created[i]);
        if (!NT_SUCCESS(Status))
            goto Exit;

        Privates[i].Pitch = Created[i]->Mem.Pitch;
        Privates[i].Size = (ULONG)Created[i]->Mem.Size;
    }

    DxgkLock();

    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    if (!Device)
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Unlock;
    }

    if (Data.hResource && !Data.Flags.CreateResource)
    {
        Resource = DxgkHmgrLookup(Data.hResource, DxgkHandleResource);
        if (!Resource || Resource->Device != Device)
        {
            Status = STATUS_INVALID_PARAMETER;
            goto Unlock;
        }
    }
    else
    {
        Resource = ExAllocatePoolWithTag(PagedPool, sizeof(*Resource), DXGK_TAG_GENERIC);
        if (!Resource)
        {
            Status = STATUS_NO_MEMORY;
            goto Unlock;
        }

        RtlZeroMemory(Resource, sizeof(*Resource));
        Resource->Device = Device;
        InitializeListHead(&Resource->AllocationList);
        NewResource = TRUE;

        if (Data.Flags.CreateResource)
        {
            Resource->Handle = DxgkHmgrAllocate(DxgkHandleResource, Resource);
            if (!Resource->Handle)
            {
                ExFreePoolWithTag(Resource, DXGK_TAG_GENERIC);
                Resource = NULL;
                Status = STATUS_INSUFFICIENT_RESOURCES;
                goto Unlock;
            }
        }

        InsertTailList(&Device->ResourceList, &Resource->Link);
    }

    for (i = 0; i < Count; i++)
    {
        Created[i]->Handle = DxgkHmgrAllocate(DxgkHandleAllocation, Created[i]);
        if (!Created[i]->Handle)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }

        Created[i]->Resource = Resource;
        InsertTailList(&Resource->AllocationList, &Created[i]->Link);
        Infos[i].hAllocation = Created[i]->Handle;
        Created[i] = NULL;
    }

    if (!NT_SUCCESS(Status) && NewResource)
    {
        /* Takes the allocations that made it into the list along */
        DxgkDestroyResource(Resource, FALSE);
        Resource = NULL;
    }

    if (NT_SUCCESS(Status))
        Data.hResource = Resource->Handle;

Unlock:
    DxgkUnlock();

    if (NT_SUCCESS(Status))
    {
        /* Hand the results back. A caller with a bad buffer keeps the
         * allocations: they go with its device */
        for (i = 0; i < Count; i++)
            DxgkWriteUser(Infos[i].pPrivateDriverData, &Privates[i], sizeof(Privates[i]));

        Status = DxgkWriteUser(Data.pAllocationInfo, Infos, Count * sizeof(*Infos));
        if (NT_SUCCESS(Status))
            Status = DxgkWriteUser(UserData, &Data, sizeof(Data));
    }

Exit:
    if (Created)
    {
        for (i = 0; i < Count; i++)
        {
            if (Created[i])
                DxgkFreeAllocationMemory(Created[i], FALSE);
        }
        ExFreePoolWithTag(Created, DXGK_TAG_GENERIC);
    }
    if (Privates)
        ExFreePoolWithTag(Privates, DXGK_TAG_GENERIC);
    if (Infos)
        ExFreePoolWithTag(Infos, DXGK_TAG_GENERIC);

    return Status;
}

NTSTATUS
DxgkDestroyAllocation(
    _In_ const D3DKMT_DESTROYALLOCATION *UserData)
{
    D3DKMT_DESTROYALLOCATION Data;
    D3DKMT_HANDLE Handles[DXGK_MAX_ALLOCS_PER_CALL];
    PDXGK_DEVICE Device;
    NTSTATUS Status;
    ULONG i;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    if (!Data.hResource)
    {
        if (!Data.phAllocationList || Data.AllocationCount == 0 ||
            Data.AllocationCount > DXGK_MAX_ALLOCS_PER_CALL)
        {
            return STATUS_INVALID_PARAMETER;
        }

        Status = DxgkCaptureUser(Handles, Data.phAllocationList,
                                 Data.AllocationCount * sizeof(D3DKMT_HANDLE));
        if (!NT_SUCCESS(Status))
            return Status;
    }

    DxgkLock();

    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    if (!Device)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else if (Data.hResource)
    {
        PDXGK_RESOURCE Resource = DxgkHmgrLookup(Data.hResource, DxgkHandleResource);

        if (Resource && Resource->Device == Device)
            DxgkDestroyResource(Resource, FALSE);
        else
            Status = STATUS_INVALID_PARAMETER;
    }
    else
    {
        for (i = 0; i < Data.AllocationCount; i++)
        {
            PDXGK_ALLOCATION Allocation = DxgkHmgrLookup(Handles[i], DxgkHandleAllocation);
            PDXGK_RESOURCE Resource;

            if (!Allocation || Allocation->Resource->Device != Device)
            {
                Status = STATUS_INVALID_PARAMETER;
                continue;
            }

            Resource = Allocation->Resource;
            DxgkDestroyAllocationObject(Allocation, FALSE);

            /* The anonymous resource of lone allocations goes with the last one */
            if (!Resource->Handle && IsListEmpty(&Resource->AllocationList))
                DxgkDestroyResource(Resource, FALSE);
        }
    }

    DxgkUnlock();
    return Status;
}

NTSTATUS
DxgkLockAllocation(
    _Inout_ D3DKMT_LOCK *UserData)
{
    D3DKMT_LOCK Data;
    PDXGK_DEVICE Device;
    PDXGK_ALLOCATION Allocation;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();

    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    Allocation = DxgkHmgrLookup(Data.hAllocation, DxgkHandleAllocation);
    if (!Device || !Allocation || Allocation->Resource->Device != Device)
    {
        DxgkUnlock();
        return STATUS_INVALID_PARAMETER;
    }

    Status = VidMmMapUserView(&Allocation->Mem, &Data.pData);
    if (!NT_SUCCESS(Status))
    {
        DxgkUnlock();
        return Status;
    }

    Allocation->LockCount++;
    DxgkUnlock();

    return DxgkWriteUser(UserData, &Data, sizeof(Data));
}

NTSTATUS
DxgkUnlockAllocation(
    _In_ const D3DKMT_UNLOCK *UserData)
{
    D3DKMT_UNLOCK Data;
    D3DKMT_HANDLE Handles[DXGK_MAX_ALLOCS_PER_CALL];
    PDXGK_DEVICE Device;
    NTSTATUS Status;
    ULONG i;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    if (!Data.phAllocations || Data.NumAllocations == 0 ||
        Data.NumAllocations > DXGK_MAX_ALLOCS_PER_CALL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Status = DxgkCaptureUser(Handles, Data.phAllocations,
                             Data.NumAllocations * sizeof(D3DKMT_HANDLE));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();

    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    if (!Device)
        Status = STATUS_INVALID_PARAMETER;

    for (i = 0; Device && i < Data.NumAllocations; i++)
    {
        PDXGK_ALLOCATION Allocation = DxgkHmgrLookup(Handles[i], DxgkHandleAllocation);

        if (!Allocation || Allocation->Resource->Device != Device ||
            !Allocation->LockCount)
        {
            Status = STATUS_INVALID_PARAMETER;
            continue;
        }

        /* The view stays: the next lock of a frame loop finds it in place */
        Allocation->LockCount--;
    }

    DxgkUnlock();
    return Status;
}

/* PRESENT ********************************************************************/

NTSTATUS
DxgkPresent(
    _In_ D3DKMT_PRESENT *UserData)
{
    D3DKMT_PRESENT Data;
    RXGK_PRESENT_BLT Blt;
    RECT *SubRects = NULL;
    PDXGK_DEVICE Device;
    PDXGK_CONTEXT Context;
    PDXGK_ALLOCATION Allocation;
    PDXGK_SOURCE Source;
    NTSTATUS Status;
    KIRQL OldIrql;
    ULONG SourceId;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    if (Data.Flags.ColorFill)
        return STATUS_NOT_SUPPORTED;

    if (!DxgkWin32kLinked || !DxgkWin32k.PresentBlt)
        return STATUS_DEVICE_NOT_READY;

    if (Data.SubRectCnt)
    {
        if (Data.SubRectCnt > DXGK_MAX_SUBRECTS || !Data.pSrcSubRects)
            return STATUS_INVALID_PARAMETER;

        SubRects = ExAllocatePoolWithTag(PagedPool,
                                         Data.SubRectCnt * sizeof(RECT),
                                         DXGK_TAG_GENERIC);
        if (!SubRects)
            return STATUS_NO_MEMORY;

        Status = DxgkCaptureUser(SubRects, Data.pSrcSubRects, Data.SubRectCnt * sizeof(RECT));
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(SubRects, DXGK_TAG_GENERIC);
            return Status;
        }
    }

    DxgkLock();

    /* The first member is a context or, for a device without one, the device */
    Context = DxgkHmgrLookup(Data.hContext, DxgkHandleContext);
    Device = Context ? Context->Device : DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    Allocation = DxgkHmgrLookup(Data.hSource, DxgkHandleAllocation);

    if (!Device || !Allocation || Allocation->Resource->Device != Device)
    {
        DxgkUnlock();
        if (SubRects)
            ExFreePoolWithTag(SubRects, DXGK_TAG_GENERIC);
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(&Blt, sizeof(Blt));
    Blt.hWindow = Data.hWindow;
    Blt.Bits = Allocation->Mem.KernelView;
    Blt.Width = Allocation->Mem.Width;
    Blt.Height = Allocation->Mem.Height;
    Blt.Pitch = Allocation->Mem.Pitch;
    Blt.Format = Allocation->Mem.Format;
    Blt.SubRectCount = Data.SubRectCnt;
    Blt.SubRects = SubRects;

    if (Data.Flags.SrcRectValid)
    {
        Blt.SrcRect = Data.SrcRect;
    }
    else
    {
        Blt.SrcRect.right = Allocation->Mem.Width;
        Blt.SrcRect.bottom = Allocation->Mem.Height;
    }

    if (Blt.SrcRect.left < 0 || Blt.SrcRect.top < 0 ||
        Blt.SrcRect.right > (LONG)Allocation->Mem.Width ||
        Blt.SrcRect.bottom > (LONG)Allocation->Mem.Height ||
        Blt.SrcRect.left >= Blt.SrcRect.right ||
        Blt.SrcRect.top >= Blt.SrcRect.bottom)
    {
        DxgkUnlock();
        if (SubRects)
            ExFreePoolWithTag(SubRects, DXGK_TAG_GENERIC);
        return STATUS_INVALID_PARAMETER;
    }

    if (Data.Flags.DstRectValid)
    {
        Blt.DstRect = Data.DstRect;
    }
    else
    {
        Blt.DstRect.right = Blt.SrcRect.right - Blt.SrcRect.left;
        Blt.DstRect.bottom = Blt.SrcRect.bottom - Blt.SrcRect.top;
    }

    SourceId = Device->AdapterHandle->VidPnSourceId;
    Device->PresentCount++;

    /* Pin the surface and let go of the lock for the trip into win32k */
    Allocation->PinCount++;
    DxgkUnlock();

    Status = DxgkWin32k.PresentBlt(&Blt);

    DxgkLock();
    Allocation->PinCount--;
    if (Allocation->Deleted && !Allocation->PinCount)
        DxgkFreeAllocationMemory(Allocation, FALSE);
    DxgkUnlock();

    if (SubRects)
        ExFreePoolWithTag(SubRects, DXGK_TAG_GENERIC);

    Source = DxgkGetSource(SourceId);
    if (Source && NT_SUCCESS(Status))
    {
        KeAcquireSpinLock(&Source->Lock, &OldIrql);
        Source->PresentCount++;
        KeReleaseSpinLock(&Source->Lock, OldIrql);
    }

    return Status;
}

NTSTATUS
DxgkCheckOcclusion(
    _In_ const D3DKMT_CHECKOCCLUSION *UserData)
{
    D3DKMT_CHECKOCCLUSION Data;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    /* A composited window keeps its own surface whatever covers it */
    return STATUS_SUCCESS;
}

NTSTATUS
DxgkSetQueuedLimit(
    _In_ const D3DKMT_SETQUEUEDLIMIT *UserData)
{
    D3DKMT_SETQUEUEDLIMIT Data;

    /* Presents are synchronous blts: there is no queue to limit */
    return DxgkCaptureUser(&Data, UserData, sizeof(Data));
}

/* DEVICES AND CONTEXTS *******************************************************/

static
VOID
DxgkDestroyContext(
    _In_ PDXGK_CONTEXT Context)
{
    RemoveEntryList(&Context->Link);
    DxgkHmgrFree(Context->Handle);

    /* Nothing of D3DKMT reaches the engine yet, so this does not wait */
    if (Context->Sched)
        VidSchDestroyContext(Context->Sched);

    ExFreePoolWithTag(Context, DXGK_TAG_GENERIC);
}

/* What the scheduler knows of the contexts of a device, for D3DKMT */
static
D3DKMT_DEVICEEXECUTION_STATE
DxgkDeviceExecutionState(
    _In_ PDXGK_DEVICE Device)
{
    PLIST_ENTRY Entry;

    for (Entry = Device->ContextList.Flink; Entry != &Device->ContextList; Entry = Entry->Flink)
    {
        PDXGK_CONTEXT Context = CONTAINING_RECORD(Entry, DXGK_CONTEXT, Link);
        NTSTATUS Fault;

        if (!Context->Sched)
            continue;

        Fault = VidSchGetContextFault(Context->Sched);
        if (Fault == STATUS_IO_TIMEOUT)
            return D3DKMT_DEVICEEXECUTION_RESET;
        if (Fault == STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE)
            return D3DKMT_DEVICEEXECUTION_ERROR_DMAFAULT;
        if (!NT_SUCCESS(Fault))
            return D3DKMT_DEVICEEXECUTION_HUNG;
    }

    return D3DKMT_DEVICEEXECUTION_ACTIVE;
}

static
VOID
DxgkDestroyDeviceEx(
    _In_ PDXGK_DEVICE Device,
    _In_ BOOLEAN ProcessIsGone)
{
    while (!IsListEmpty(&Device->ContextList))
    {
        DxgkDestroyContext(CONTAINING_RECORD(Device->ContextList.Flink, DXGK_CONTEXT, Link));
    }

    while (!IsListEmpty(&Device->ResourceList))
    {
        DxgkDestroyResource(CONTAINING_RECORD(Device->ResourceList.Flink, DXGK_RESOURCE, Link),
                            ProcessIsGone);
    }

    RemoveEntryList(&Device->Link);
    DxgkHmgrFree(Device->Handle);
    ExFreePoolWithTag(Device, DXGK_TAG_GENERIC);
}

VOID
DxgkDestroyDevice(
    _In_ PDXGK_DEVICE Device)
{
    DxgkDestroyDeviceEx(Device, FALSE);
}

NTSTATUS
DxgkCreateDevice(
    _Inout_ const D3DKMT_CREATEDEVICE *UserData)
{
    D3DKMT_CREATEDEVICE Data;
    PDXGK_ADAPTER_HANDLE AdapterHandle;
    PDXGK_DEVICE Device;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    Device = ExAllocatePoolWithTag(PagedPool, sizeof(*Device), DXGK_TAG_GENERIC);
    if (!Device)
        return STATUS_NO_MEMORY;

    RtlZeroMemory(Device, sizeof(*Device));
    InitializeListHead(&Device->ContextList);
    InitializeListHead(&Device->ResourceList);

    DxgkLock();

    AdapterHandle = DxgkHmgrLookup(Data.hAdapter, DxgkHandleAdapter);
    if (AdapterHandle)
        Device->Handle = DxgkHmgrAllocate(DxgkHandleDevice, Device);

    if (!AdapterHandle || !Device->Handle)
    {
        DxgkUnlock();
        ExFreePoolWithTag(Device, DXGK_TAG_GENERIC);
        return AdapterHandle ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
    }

    Device->AdapterHandle = AdapterHandle;
    InsertTailList(&AdapterHandle->DeviceList, &Device->Link);
    Data.hDevice = Device->Handle;

    DxgkUnlock();

    /* There is no command stream for the processor to run */
    Data.pCommandBuffer = NULL;
    Data.CommandBufferSize = 0;
    Data.pAllocationList = NULL;
    Data.AllocationListSize = 0;
    Data.pPatchLocationList = NULL;
    Data.PatchLocationListSize = 0;

    return DxgkWriteUser((PVOID)UserData, &Data, sizeof(Data));
}

NTSTATUS
DxgkDestroyDeviceThunk(
    _In_ const D3DKMT_DESTROYDEVICE *UserData)
{
    D3DKMT_DESTROYDEVICE Data;
    PDXGK_DEVICE Device;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    if (Device)
        DxgkDestroyDevice(Device);
    DxgkUnlock();

    return Device ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS
DxgkCreateContext(
    _Inout_ const D3DKMT_CREATECONTEXT *UserData)
{
    D3DKMT_CREATECONTEXT Data;
    PDXGK_DEVICE Device;
    PDXGK_CONTEXT Context;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    Context = ExAllocatePoolWithTag(PagedPool, sizeof(*Context), DXGK_TAG_GENERIC);
    if (!Context)
        return STATUS_NO_MEMORY;

    RtlZeroMemory(Context, sizeof(*Context));

    /* The software adapter has one node: whatever NodeOrdinal says, it is node 0 */
    if (VidSchGetSoftwareAdapter())
    {
        Status = VidSchCreateContext(VidSchGetSoftwareAdapter(), 0, 0, &Context->Sched);
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(Context, DXGK_TAG_GENERIC);
            return Status;
        }
    }

    DxgkLock();

    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    if (Device)
        Context->Handle = DxgkHmgrAllocate(DxgkHandleContext, Context);

    if (!Device || !Context->Handle)
    {
        DxgkUnlock();
        if (Context->Sched)
            VidSchDestroyContext(Context->Sched);
        ExFreePoolWithTag(Context, DXGK_TAG_GENERIC);
        return Device ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
    }

    Context->Device = Device;
    InsertTailList(&Device->ContextList, &Context->Link);
    Data.hContext = Context->Handle;

    DxgkUnlock();

    Data.pCommandBuffer = NULL;
    Data.CommandBufferSize = 0;
    Data.pAllocationList = NULL;
    Data.AllocationListSize = 0;
    Data.pPatchLocationList = NULL;
    Data.PatchLocationListSize = 0;

    return DxgkWriteUser((PVOID)UserData, &Data, sizeof(Data));
}

NTSTATUS
DxgkDestroyContextThunk(
    _In_ const D3DKMT_DESTROYCONTEXT *UserData)
{
    D3DKMT_DESTROYCONTEXT Data;
    PDXGK_CONTEXT Context;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    Context = DxgkHmgrLookup(Data.hContext, DxgkHandleContext);
    if (Context)
        DxgkDestroyContext(Context);
    DxgkUnlock();

    return Context ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS
DxgkGetContextSchedulingPriority(
    _Inout_ const D3DKMT_GETCONTEXTSCHEDULINGPRIORITY *UserData)
{
    D3DKMT_GETCONTEXTSCHEDULINGPRIORITY Data;
    PDXGK_CONTEXT Context;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    Context = DxgkHmgrLookup(Data.hContext, DxgkHandleContext);
    if (Context)
        Data.Priority = Context->Priority;
    DxgkUnlock();

    if (!Context)
        return STATUS_INVALID_PARAMETER;

    return DxgkWriteUser((PVOID)UserData, &Data, sizeof(Data));
}

NTSTATUS
DxgkSetContextSchedulingPriority(
    _In_ const D3DKMT_SETCONTEXTSCHEDULINGPRIORITY *UserData)
{
    D3DKMT_SETCONTEXTSCHEDULINGPRIORITY Data;
    PDXGK_CONTEXT Context;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    /* The scheduler clamps it to its -7..7, the caller gets back what it set */
    DxgkLock();
    Context = DxgkHmgrLookup(Data.hContext, DxgkHandleContext);
    if (Context)
    {
        Context->Priority = Data.Priority;
        if (Context->Sched)
            VidSchSetContextPriority(Context->Sched, Data.Priority);
    }
    DxgkUnlock();

    return Context ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS
DxgkGetDeviceState(
    _Inout_ D3DKMT_GETDEVICESTATE *UserData)
{
    D3DKMT_GETDEVICESTATE Data;
    D3DKMT_DEVICEEXECUTION_STATE Execution = D3DKMT_DEVICEEXECUTION_ACTIVE;
    PDXGK_DEVICE Device;
    PDXGK_SOURCE Source = NULL;
    ULONG PresentCount = 0;
    NTSTATUS Status;
    KIRQL OldIrql;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    if (Device)
    {
        Source = DxgkGetSource(Device->AdapterHandle->VidPnSourceId);
        PresentCount = Device->PresentCount;
        Execution = DxgkDeviceExecutionState(Device);
    }
    DxgkUnlock();

    if (!Device)
        return STATUS_INVALID_PARAMETER;

    switch (Data.StateType)
    {
        case D3DKMT_DEVICESTATE_EXECUTION:
            Data.ExecutionState = Execution;
            break;

        case D3DKMT_DEVICESTATE_RESET:
            Data.ResetState.Value = 0;
            break;

        case D3DKMT_DEVICESTATE_PRESENT:
            RtlZeroMemory(&Data.PresentState.PresentStats, sizeof(Data.PresentState.PresentStats));
            Data.PresentState.PresentStats.PresentCount = PresentCount;
            if (Source)
            {
                KeAcquireSpinLock(&Source->Lock, &OldIrql);
                DxgkSourceCatchUp(Source, KeQueryPerformanceCounter(NULL).QuadPart);
                Data.PresentState.PresentStats.PresentRefreshCount = (UINT)Source->VBlankCount;
                Data.PresentState.PresentStats.SyncRefreshCount = (UINT)Source->VBlankCount;
                Data.PresentState.PresentStats.SyncQPCTime = Source->LastVBlankQpc;
                KeReleaseSpinLock(&Source->Lock, OldIrql);
            }
            break;

        default:
            return STATUS_NOT_SUPPORTED;
    }

    return DxgkWriteUser(UserData, &Data, sizeof(Data));
}

NTSTATUS
DxgkWaitForIdle(
    _In_ const D3DKMT_WAITFORIDLE *UserData)
{
    D3DKMT_WAITFORIDLE Data;
    PDXGK_DEVICE Device;
    NTSTATUS Status;

    Status = DxgkCaptureUser(&Data, UserData, sizeof(Data));
    if (!NT_SUCCESS(Status))
        return Status;

    DxgkLock();
    Device = DxgkHmgrLookup(Data.hDevice, DxgkHandleDevice);
    DxgkUnlock();

    /* Nothing is ever queued: the device is idle whenever it is asked */
    return Device ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* PROCESS RUNDOWN ************************************************************/

VOID
NTAPI
DxgkProcessCleanup(
    _In_ PVOID Process)
{
    D3DKMT_HANDLE Handle;
    PVOID Object;

    DxgkLock();

    /* Closing the adapters takes the devices and all below them along */
    while ((Handle = DxgkHmgrNextOfProcess(Process, DxgkHandleAdapter, &Object)) != 0)
    {
        PDXGK_ADAPTER_HANDLE AdapterHandle = Object;

        while (!IsListEmpty(&AdapterHandle->DeviceList))
        {
            DxgkDestroyDeviceEx(CONTAINING_RECORD(AdapterHandle->DeviceList.Flink, DXGK_DEVICE, Link),
                                TRUE);
        }

        DxgkCloseAdapterHandle(AdapterHandle);
    }

    DxgkUnlock();
}
