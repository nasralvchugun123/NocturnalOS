/*
 * PROJECT:     ReactOS Storport Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Storport SRB I/O code
 * COPYRIGHT:   Copyright 2017 Eric Kohl (eric.kohl@reactos.org)
 */

/* INCLUDES *******************************************************************/

#include "precomp.h"
#include "inline.h"

#define NDEBUG
#include <debug/driverdbg.h>
#include <debug.h>


/* FUNCTIONS ******************************************************************/

/**
 * @brief Initializes a request reference and sets the SRB => ReqRef link.
 */
static
VOID
StorpSrbInitRequestReference(
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference,
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    /* Both the lookaside entries and the reserve are recycled, so they need zeroing */
    RtlZeroMemory(RequestReference, sizeof(*RequestReference));

    Srb->OriginalRequest = (PVOID)RequestReference;
    RequestReference->Irp = Irp;
    RequestReference->Srb = Srb;
    RequestReference->TimeoutCounter = Srb->TimeOutValue;

    RequestReference->PdoExtension = PdoExtension;
}

/**
 * @brief Allocates QUEUED_REQUEST_REFERENCE for an SRB that is going to be processed.
 *
 * @param Srb
 * @param Irp
 * @return PQUEUED_REQUEST_REFERENCE RequestReference structure allocated, or NULL on failure.
 */
static
PQUEUED_REQUEST_REFERENCE
StorpSrbAllocateRequestReference(
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;

    RequestReference =
        ExAllocateFromNPagedLookasideList(&PdoExtension->FdoExtension->RequestReferenceLookaside);
    if (RequestReference == NULL)
    {
        return NULL;
    }

    StorpSrbInitRequestReference(RequestReference, Srb, Irp, PdoExtension);

    return RequestReference;
}

/**
 * @brief Takes the adapter reserve, if it is there and nobody else holds it.
 *
 * @return PQUEUED_REQUEST_REFERENCE The reserved reference, or NULL if unavailable.
 */
static
PQUEUED_REQUEST_REFERENCE
StorpSrbAcquireReservedRequestReference(
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    PFDO_DEVICE_EXTENSION FdoExtension = PdoExtension->FdoExtension;
    PQUEUED_REQUEST_REFERENCE RequestReference;

    if (FdoExtension->ReservedRequestReference == NULL ||
        InterlockedCompareExchange(&FdoExtension->ReserveInUse, 1, 0) != 0)
    {
        return NULL;
    }

    RequestReference = FdoExtension->ReservedRequestReference;
    StorpSrbInitRequestReference(RequestReference, Srb, Irp, PdoExtension);
    RequestReference->FromReserve = TRUE;

    return RequestReference;
}

/**
 * @brief Frees an SRB's Request Reference and restore Srb->OriginalRequest field to IRP.
 * This function does not check if Srb->OriginalRequest is actually an request reference, and you
 * must determine it by other means.
 *
 * @param Srb
 */
VOID
StorpSrbFreeRequestReference(
    _In_ PSCSI_REQUEST_BLOCK Srb)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PFDO_DEVICE_EXTENSION FdoExtension;

    RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;
    Srb->OriginalRequest = RequestReference->Irp;
    FdoExtension = RequestReference->PdoExtension->FdoExtension;

    if (RequestReference->FromReserve)
    {
        InterlockedExchange(&FdoExtension->ReserveInUse, 0);
    }
    else
    {
        ExFreeToNPagedLookasideList(&FdoExtension->RequestReferenceLookaside, RequestReference);
    }
}


/*
 * Queue tags. A tag identifies one outstanding request of a LUN and must be unique while the
 * request is outstanding, so tags come from a bitmap instead of a running counter. Must be called
 * with the FDO flow control lock held.
 */
static
BOOLEAN
StorpAllocateTag(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _Out_ PUCHAR Tag)
{
    ULONG Max = PdoExtension->OutstandingRequestMax;
    ULONG i;

    if (Max > 254)
        Max = 254;

    for (i = 0; i < Max; i++)
    {
        if (!(PdoExtension->TagBitmap[i >> 5] & (1UL << (i & 31))))
        {
            PdoExtension->TagBitmap[i >> 5] |= (1UL << (i & 31));
            *Tag = (UCHAR)i;
            return TRUE;
        }
    }

    return FALSE;
}

static
VOID
StorpFreeTag(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ UCHAR Tag)
{
    PdoExtension->TagBitmap[Tag >> 5] &= ~(1UL << (Tag & 31));
}


/**
 * @brief Hands a finished request to the completion DPC. A request is queued at most once, so a
 * miniport completing a request that StorPortCompleteRequest or the watchdog already failed is
 * harmless.
 */
static
VOID
PortQueueCompletion(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    if (InterlockedExchange(&RequestReference->CompletionQueued, 1) != 0)
    {
        return;
    }

    InterlockedPushEntrySList(&FdoExtension->CompletionList,
                              &RequestReference->CompletionEntry);
    KeInsertQueueDpc(&FdoExtension->Device->Dpc, NULL, NULL);
}


VOID
NTAPI
PortPdoAfterBuildingScatterGatherList(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PSCATTER_GATHER_LIST ScatterGatherList,
    _In_ PVOID Context)
{
    PFDO_DEVICE_EXTENSION FdoExtension;
    PVOID MiniportExtension;
    PHW_INITIALIZATION_DATA HwInitData;
    PQUEUED_REQUEST_REFERENCE RequestReference;
    BOOLEAN CanStartIo = TRUE;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(Irp);

    RequestReference = (PQUEUED_REQUEST_REFERENCE)Context;
    FdoExtension = (PFDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    MiniportExtension = &FdoExtension->Miniport.MiniportExtension->HwDeviceExtension;
    HwInitData = FdoExtension->HwInitData;

    /* Save our SG List */
    RequestReference->ScatterGatherList = (PSTOR_SCATTER_GATHER_LIST)ScatterGatherList;

    /* BuildIo and StartIo are called on DISPATCH_LEVEL */
    OldIrql = KfRaiseIrql(DISPATCH_LEVEL);

    do {
        /* Call BuildIo, if one is provided */
        if (HwInitData->HwBuildIo)
        {
            CanStartIo = HwInitData->HwBuildIo(MiniportExtension, RequestReference->Srb);
        }

        /* If BuildIo says the request processing shall stop here, no more processing is needed */
        if (!CanStartIo)
        {
            break;
        }

        if (!HwInitData->HwStartIo(MiniportExtension, RequestReference->Srb))
        {
            /* The miniport refused the request, let the class driver retry it later */
            RequestReference->Srb->SrbStatus = SRB_STATUS_BUSY;
            RequestReference->Srb->DataTransferLength = 0;
            PortQueueCompletion(FdoExtension, RequestReference);
        }
    }
    while (0);

    /* Restore IRQL */
    KeLowerIrql(OldIrql);
}


/**
 * @brief Parks a request that is out of memory, or fails it if there is no reserve to wait for.
 * Either way the IRP is no longer ours, hence STATUS_PENDING.
 */
static
NTSTATUS
PortPdoStarveRequest(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PIRP Irp)
{
    /* Without a reserve nothing guarantees a completion that would retry the request */
    if (FdoExtension->ReservedRequestReference == NULL)
    {
        Srb->InternalStatus = STATUS_INSUFFICIENT_RESOURCES;
        StorpCompleteRequest(Irp, SRB_STATUS_INTERNAL_ERROR, STATUS_INSUFFICIENT_RESOURCES);
    }
    else
    {
        PortQueueStarvedRequest(FdoExtension, Irp);
    }

    return STATUS_PENDING;
}

NTSTATUS
PortPdoSrbAllocatePrivateContexts(
    _In_ PSCSI_REQUEST_BLOCK Srb,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    ULONG SrbExtensionSize = FdoExtension->HwInitData->SrbExtensionSize;
    PIRP Irp;

    Irp = (PIRP)Srb->OriginalRequest;

    /* Allocate our private data area, falling back on the reserve when pool is exhausted */
    RequestReference = StorpSrbAllocateRequestReference(Srb, Irp, PdoExtension);
    if (RequestReference == NULL)
    {
        RequestReference = StorpSrbAcquireReservedRequestReference(Srb, Irp, PdoExtension);
        if (RequestReference == NULL)
        {
            return PortPdoStarveRequest(FdoExtension, Srb, Irp);
        }
    }

    /* Allocate SRB extension */
    if (SrbExtensionSize == 0)
    {
        Srb->SrbExtension = NULL;
        return STATUS_SUCCESS;
    }

    if (RequestReference->FromReserve)
    {
        Srb->SrbExtension = FdoExtension->ReservedSrbExtension;
        RtlZeroMemory(Srb->SrbExtension, SrbExtensionSize);
        return STATUS_SUCCESS;
    }

    Srb->SrbExtension = ExAllocatePoolWithTag(NonPagedPool,
                                              SrbExtensionSize,
                                              TAG_SRB_EXTENSION);
    if (Srb->SrbExtension == NULL)
    {
        StorpSrbFreeRequestReference(Srb);
        return PortPdoStarveRequest(FdoExtension, Srb, Irp);
    }

    RtlZeroMemory(Srb->SrbExtension, SrbExtensionSize);

    return STATUS_SUCCESS;
}


NTSTATUS
PortPdoIssueRequest(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PIRP Irp;
    PMDL Mdl;
    PSCSI_REQUEST_BLOCK Srb;
    NTSTATUS Status;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PHW_INITIALIZATION_DATA HwInitData;
    KIRQL OldIrql;

    Irp = RequestReference->Irp;
    Srb = RequestReference->Srb;
    Mdl = Irp->MdlAddress;
    FdoExtension = PdoExtension->FdoExtension;
    HwInitData = FdoExtension->Miniport.InitData;

    NT_ASSERT(HwInitData);

    /* Fill in SCSI address data */
    Srb->PathId = (UCHAR)PdoExtension->Bus;
    Srb->TargetId = (UCHAR)PdoExtension->Target;
    Srb->Lun = (UCHAR)PdoExtension->Lun;

    /* From here on a reset may complete the request, it is the miniport's now */
    RequestReference->NotYetIssued = FALSE;
    KeMemoryBarrier();

    /* The request is timed from the moment the miniport gets it */
    RequestReference->TimeoutCounter = (Srb->TimeOutValue != 0) ? (Srb->TimeOutValue + 1) : 0;

    if (Mdl != NULL &&
        Srb->DataTransferLength != 0 &&
        Srb->DataBuffer != NULL &&
        TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_DATA_IN | SRB_FLAGS_DATA_OUT))
    {
        /* The IO manager normally hands us locked pages; lock them only when nobody did */
        if (!TEST_FLAG(Mdl->MdlFlags, MDL_PAGES_LOCKED) &&
            !TEST_FLAG(Mdl->MdlFlags, MDL_SOURCE_IS_NONPAGED_POOL))
        {
            MmProbeAndLockPages(Mdl, KernelMode, IoModifyAccess);
            RequestReference->PagesLocked = TRUE;
        }

        RequestReference->WriteToDevice = TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_DATA_OUT);

        /*
         * The SRB may describe only a part of the MDL (split transfers), so the starting
         * address is the one of the SRB. The call requires DISPATCH_LEVEL.
         */
        OldIrql = KfRaiseIrql(DISPATCH_LEVEL);

        Status = FdoExtension->DmaAdapter->DmaOperations->
            GetScatterGatherList(FdoExtension->DmaAdapter,
                                 FdoExtension->Device,
                                 Mdl,
                                 Srb->DataBuffer,
                                 Srb->DataTransferLength,
                                 PortPdoAfterBuildingScatterGatherList,
                                 (PVOID)RequestReference,
                                 RequestReference->WriteToDevice);

        KeLowerIrql(OldIrql);

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("GetScatterGatherList() failed (Status 0x%08lx)\n", Status);

            Srb->SrbStatus = SRB_STATUS_ERROR;
            Srb->DataTransferLength = 0;
            PortQueueCompletion(FdoExtension, RequestReference);
        }
    }
    else
    {
        /* No data to map: start the IO with a NULL scatter gather list */
        PortPdoAfterBuildingScatterGatherList(FdoExtension->Device,
                                              Irp,
                                              NULL,
                                              RequestReference);
    }

    return STATUS_PENDING;
}


VOID
PortPdoScheduleRequestNoFlowControl(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    UNREFERENCED_PARAMETER(FdoExtension);

    /* Adapter level request: not counted by flow control */
    RequestReference->State = RequestStateIdle;
}


/**
 * @brief Tells whether a LUN is willing to take one more request. FDO flow control lock held.
 */
static
BOOLEAN
PortPdoCanAdmit(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PPDO_IO_FLOW_CONTROL Flow = &PdoExtension->FlowControl;
    PSCSI_REQUEST_BLOCK Srb = RequestReference->Srb;

    if (Flow->IsBusy || Flow->IsPaused)
        return FALSE;

    if (Flow->IsFrozen && !TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_BYPASS_FROZEN_QUEUE))
        return FALSE;

    if (Flow->IsLocked && !TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_BYPASS_LOCKED_QUEUE))
        return FALSE;

    /* A strong ordered request is outstanding: everything else has to wait for it */
    if (Flow->StrongOrderedCount != 0)
        return FALSE;

    {
        ULONG Max = PdoExtension->OutstandingRequestMax;

        /* A tag is one byte and 0xFF means no tag */
        if (TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_QUEUE_ACTION_ENABLE) && Max > 254)
            Max = 254;

        if (Flow->OutstandingRequestCount >= Max)
            return FALSE;
    }

    /* A strong ordered request goes only when the LUN is drained */
    if (RequestReference->StrongOrdered && !IsListEmpty(&Flow->ActiveRequestsListHead))
        return FALSE;

    return TRUE;
}


/**
 * @brief Moves a request from the LUN into its active list and decides about the adapter.
 * FDO flow control lock held.
 *
 * @return TRUE when the request is now issued to the miniport, FALSE when it waits for the adapter.
 */
static
BOOLEAN
PortPdoAdmitRequest(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PPDO_IO_FLOW_CONTROL PdoFlow = &PdoExtension->FlowControl;
    PFDO_IO_FLOW_CONTROL FdoFlow = &FdoExtension->FlowControl;
    PSCSI_REQUEST_BLOCK Srb = RequestReference->Srb;
    UCHAR Tag;

    /* Tagged requests get a tag that no other outstanding request of this LUN uses */
    if (TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_QUEUE_ACTION_ENABLE) &&
        StorpAllocateTag(PdoExtension, &Tag))
    {
        Srb->QueueTag = Tag;
        RequestReference->HasTag = TRUE;
        RequestReference->AssignedTag = Tag;
    }

    InsertTailList(&PdoFlow->ActiveRequestsListHead, &RequestReference->PdoEntry);
    ++PdoFlow->OutstandingRequestCount;
    if (RequestReference->StrongOrdered)
    {
        ++PdoFlow->StrongOrderedCount;
    }

    /* If the adapter can't handle more requests, the request waits there */
    if (FdoFlow->IsBusy || FdoFlow->IsPaused ||
        FdoFlow->OutstandingRequestCount >= FdoExtension->OutstandingRequestMax)
    {
        RequestReference->State = RequestStateFdoBlocked;
        InsertTailList(&FdoFlow->FdoBlockedRequestsListHead, &RequestReference->FdoEntry);
        return FALSE;
    }

    ++FdoFlow->OutstandingRequestCount;
    RequestReference->State = RequestStateIssued;
    RequestReference->NotYetIssued = TRUE;
    return TRUE;
}


/**
 * @brief Schedules an outstanding request and return a boolean value to indicate if the request can
 * be immediately issued.
 *
 * @param PdoExtension PDO device extension.
 * @param FdoExtension FDO device extension.
 * @param RequestReference RequestReference must be allocated beforehand.
 * @return BOOLEAN When TRUE, you can call PortPdoIssueRequest to issue request right away;
 *                 When FALSE, the request is already queued in flow control structures and you can
 *                   safely go on without further processing, it will be issued upon completions.
 */
BOOLEAN
PortPdoScheduleRequestFlowControlled(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension,
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PPDO_IO_FLOW_CONTROL FlowControl = &PdoExtension->FlowControl;
    KLOCK_QUEUE_HANDLE LockHandle;
    PSCSI_REQUEST_BLOCK Srb = RequestReference->Srb;
    BOOLEAN HeadOfQueue;
    BOOLEAN IssueRequest = FALSE;

    /* Untagged and ordered requests are strong ordered */
    RequestReference->StrongOrdered =
        (!TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_QUEUE_ACTION_ENABLE) ||
         Srb->QueueAction == SRB_ORDERED_QUEUE_TAG_REQUEST) ? TRUE : FALSE;

    HeadOfQueue = (TEST_FLAG(Srb->SrbFlags, SRB_FLAGS_QUEUE_ACTION_ENABLE) &&
                   Srb->QueueAction == SRB_HEAD_OF_QUEUE_TAG_REQUEST) ? TRUE : FALSE;

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
    StorpCheckFlowControl(FdoExtension);

    /* Older waiting requests go first, unless this one is meant to jump the queue */
    if ((HeadOfQueue || IsListEmpty(&FlowControl->AwaitingRequestsListHead)) &&
        PortPdoCanAdmit(PdoExtension, RequestReference))
    {
        IssueRequest = PortPdoAdmitRequest(FdoExtension, PdoExtension, RequestReference);
    }
    else
    {
        RequestReference->State = RequestStatePdoWaiting;
        if (HeadOfQueue)
        {
            InsertHeadList(&FlowControl->AwaitingRequestsListHead, &RequestReference->PdoEntry);
        }
        else
        {
            InsertTailList(&FlowControl->AwaitingRequestsListHead, &RequestReference->PdoEntry);
        }
    }

    // FIXME: The port driver indicates that an LU-specific queue has been frozen by
    // returning a request with SRB_STATUS_QUEUE_FROZEN in the SrbStatus member. New
    // requests from the class driver can be inserted into the queue, but only autosense
    // requests are sent to the logical unit as long as its queue is frozen.
    // https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/storage-class-driver-s-releasequeue-routine

    StorpCheckFlowControl(FdoExtension);
    KeReleaseInStackQueuedSpinLock(&LockHandle);

    return IssueRequest;
}


NTSTATUS
NTAPI
PortPdoScsi(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    NTSTATUS Status;
    PIO_STACK_LOCATION Stack;
    PSCSI_REQUEST_BLOCK Srb;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PMINIPORT Miniport;
    PHW_INITIALIZATION_DATA HwInitData;

    DPRINT("PortPdoScsi(%p %p)\n", DeviceObject, Irp);

    Stack = IoGetCurrentIrpStackLocation(Irp);
    Srb = Stack->Parameters.Scsi.Srb;

    if (Srb == NULL) {
        DPRINT1("Srb is NULL!\n");
        Status = STATUS_INVALID_PARAMETER;

        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = Status;

        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    PdoExtension = (PPDO_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    NT_ASSERT(PdoExtension);
    FdoExtension = PdoExtension->FdoExtension;
    NT_ASSERT(FdoExtension);
    Miniport = &FdoExtension->Miniport;
    HwInitData = Miniport->InitData;

    /* A request for a device that is gone must not reach the miniport */
    if (PdoExtension->PnpState == dsRemoved || PdoExtension->PnpState == dsSurpriseRemoved)
    {
        Status = STATUS_NO_SUCH_DEVICE;
        StorpCompleteRequest(Irp, SRB_STATUS_NO_DEVICE, Status);
        return Status;
    }

    switch (Srb->Function) {
        /* Both of these should be sent to device and let themselves process this */
        case SRB_FUNCTION_IO_CONTROL:
        case SRB_FUNCTION_EXECUTE_SCSI:
        {
            PQUEUED_REQUEST_REFERENCE RequestReference;
            BOOLEAN IssueRequest;

            /* Mark IRP as pending */
            IoMarkIrpPending(Irp);

            /* Allocate private contexts */
            Status = PortPdoSrbAllocatePrivateContexts(Srb, PdoExtension, FdoExtension);
            if (Status != STATUS_SUCCESS)
            {
                break;
            }
            RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;

            DPRINT("New request (%d:%d:%d) ReqRef %p Srb %p Irp %p SrbExt %p(%d)\n",
                    Srb->PathId, Srb->TargetId, Srb->Lun,
                    RequestReference, Srb, Irp,
                    Srb->SrbExtension, HwInitData->SrbExtensionSize);

            /*
             * Do the scheduling. If returns TRUE, we should issue this request to the hardware.
             * Otherwise it will keep waiting until next completion schedules it, or be cancelled on
             * an error, etc. The queue tag is assigned by the scheduler.
             */
            IssueRequest = PortPdoScheduleRequestFlowControlled(PdoExtension,
                                                                FdoExtension,
                                                                RequestReference);

            /* This request is viable to be issued. */
            if (IssueRequest)
            {
                Status = PortPdoIssueRequest(PdoExtension, RequestReference);
            } else {
                Status = STATUS_PENDING;
            }

            break;
        }

        /*
         * These requests are actually sent to adapters and are not outstanding requests for devices
         * so we simply pass them down to miniport
         */
        case SRB_FUNCTION_FLUSH:
        case SRB_FUNCTION_SHUTDOWN:
        {
            PQUEUED_REQUEST_REFERENCE RequestReference;

            /* Mark IRP as pending */
            IoMarkIrpPending(Irp);

            /* Allocate private contexts */
            Status = PortPdoSrbAllocatePrivateContexts(Srb, PdoExtension, FdoExtension);
            if (Status != STATUS_SUCCESS)
            {
                break;
            }
            RequestReference = (PQUEUED_REQUEST_REFERENCE)Srb->OriginalRequest;

            PortPdoScheduleRequestNoFlowControl(FdoExtension, RequestReference);

            /* Fire up the request immediately */
            PortPdoIssueRequest(PdoExtension, RequestReference);

            Status = STATUS_PENDING;
            break;
        }

        case SRB_FUNCTION_CLAIM_DEVICE:
        {
            if (InterlockedCompareExchange(&PdoExtension->IsClaimed, 1, 0))
            {
                Status = STATUS_DEVICE_BUSY;
                StorpCompleteRequest(Irp, SRB_STATUS_BUSY, Status);
                break;
            }

            /* The claimed device object is handed back to the class driver here */
            Srb->DataBuffer = PdoExtension->Device;
            Status = STATUS_SUCCESS;
            StorpCompleteRequest(Irp, SRB_STATUS_SUCCESS, Status);
            break;
        }

        case SRB_FUNCTION_RELEASE_DEVICE:
        {
            InterlockedExchange(&PdoExtension->IsClaimed, 0);

            Status = STATUS_SUCCESS;
            StorpCompleteRequest(Irp, SRB_STATUS_SUCCESS, Status);
            break;
        }

        default:
            DPRINT1("Unsupported Srb Function %02X!\n", Srb->Function);
            Status = STATUS_NOT_IMPLEMENTED;
            StorpCompleteRequest(Irp, SRB_STATUS_INVALID_REQUEST, Status);
            break;
    }

    return Status;
}


/**
 * @brief Picks every request that can go now. FDO flow control lock held by the caller. The
 * requests are linked into Ready by their FdoEntry and must be issued after the lock is released,
 * because the miniport is free to call back into flow control from its StartIo.
 */
static
VOID
PortCollectReadyRequests(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _Inout_ PLIST_ENTRY Ready)
{
    PFDO_IO_FLOW_CONTROL FdoFlow = &FdoExtension->FlowControl;
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE PdoListLock;
    PLIST_ENTRY Entry;
    BOOLEAN AdapterFull = FALSE;

    /* Requests that were accepted by their LUN and only wait for the adapter go first */
    while (!IsListEmpty(&FdoFlow->FdoBlockedRequestsListHead))
    {
        if (FdoFlow->IsBusy || FdoFlow->IsPaused ||
            FdoFlow->OutstandingRequestCount >= FdoExtension->OutstandingRequestMax)
        {
            return;
        }

        Entry = RemoveHeadList(&FdoFlow->FdoBlockedRequestsListHead);
        RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, FdoEntry);

        ++FdoFlow->OutstandingRequestCount;
        RequestReference->State = RequestStateIssued;
        RequestReference->NotYetIssued = TRUE;
        InsertTailList(Ready, &RequestReference->FdoEntry);
    }

    /* Then the requests that wait in the LUN queues */
    KeAcquireInStackQueuedSpinLock(&FdoExtension->PdoListLock, &PdoListLock);

    for (Entry = FdoExtension->PdoListHead.Flink;
         Entry != &FdoExtension->PdoListHead && !AdapterFull;
         Entry = Entry->Flink)
    {
        PdoExtension = CONTAINING_RECORD(Entry, PDO_DEVICE_EXTENSION, PdoListEntry);

        while (!IsListEmpty(&PdoExtension->FlowControl.AwaitingRequestsListHead))
        {
            PLIST_ENTRY Head = PdoExtension->FlowControl.AwaitingRequestsListHead.Flink;

            if (FdoFlow->IsBusy || FdoFlow->IsPaused ||
                FdoFlow->OutstandingRequestCount >= FdoExtension->OutstandingRequestMax)
            {
                AdapterFull = TRUE;
                break;
            }

            RequestReference = CONTAINING_RECORD(Head, QUEUED_REQUEST_REFERENCE, PdoEntry);
            if (!PortPdoCanAdmit(PdoExtension, RequestReference))
            {
                break;
            }

            RemoveEntryList(&RequestReference->PdoEntry);
            if (PortPdoAdmitRequest(FdoExtension, PdoExtension, RequestReference))
            {
                InsertTailList(Ready, &RequestReference->FdoEntry);
            }
        }
    }

    KeReleaseInStackQueuedSpinLock(&PdoListLock);
}


/**
 * @brief Issues every request that became eligible. Must run at DISPATCH_LEVEL or below.
 */
VOID
PortProcessReadyRequests(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    KLOCK_QUEUE_HANDLE LockHandle;
    LIST_ENTRY Ready;
    PLIST_ENTRY Entry;
    PQUEUED_REQUEST_REFERENCE RequestReference;

    InitializeListHead(&Ready);

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
    PortCollectReadyRequests(FdoExtension, &Ready);
    KeReleaseInStackQueuedSpinLock(&LockHandle);

    while (!IsListEmpty(&Ready))
    {
        Entry = RemoveHeadList(&Ready);
        RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, FdoEntry);

        PortPdoIssueRequest(RequestReference->PdoExtension, RequestReference);
    }
}


static
VOID
NTAPI
PortKickDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    PortProcessReadyRequests((PFDO_DEVICE_EXTENSION)Context);
}


/**
 * @brief Restarts requests from a DPC. Safe to call from any IRQL, unlike PortProcessReadyRequests.
 */
VOID
PortScheduleKick(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    KeInsertQueueDpc(&FdoExtension->KickDpc, NULL, NULL);
}


static
VOID
NTAPI
PortFdoPauseDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    PFDO_DEVICE_EXTENSION FdoExtension = (PFDO_DEVICE_EXTENSION)Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    FdoExtension->FlowControl.IsPaused = FALSE;
    PortProcessReadyRequests(FdoExtension);
}


static
VOID
NTAPI
PortPdoPauseDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    PPDO_DEVICE_EXTENSION PdoExtension = (PPDO_DEVICE_EXTENSION)Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    PdoExtension->FlowControl.IsPaused = FALSE;
    PortProcessReadyRequests(PdoExtension->FdoExtension);
}


VOID
PortInitializeFdoFlowDpcs(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    KeInitializeTimer(&FdoExtension->PauseTimer);
    KeInitializeDpc(&FdoExtension->PauseDpc, PortFdoPauseDpc, FdoExtension);
    KeInitializeDpc(&FdoExtension->KickDpc, PortKickDpc, FdoExtension);
}


VOID
PortInitializePdoFlowDpcs(
    _In_ PPDO_DEVICE_EXTENSION PdoExtension)
{
    KeInitializeTimer(&PdoExtension->PauseTimer);
    KeInitializeDpc(&PdoExtension->PauseDpc, PortPdoPauseDpc, PdoExtension);
}


/**
 * @brief Fails every request the miniport currently holds for the given address. SP_UNTAGGED is a
 * wildcard for each of the address parts. Requests that still wait in the queues are left alone:
 * they were never given to the miniport. Needs IRQL <= DISPATCH_LEVEL.
 */
VOID
PortCompleteIssuedRequests(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ UCHAR PathId,
    _In_ UCHAR TargetId,
    _In_ UCHAR Lun,
    _In_ UCHAR SrbStatus)
{
    KLOCK_QUEUE_HANDLE FlowLock;
    KLOCK_QUEUE_HANDLE PdoListLock;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PLIST_ENTRY PdoEntry;
    PLIST_ENTRY Entry;

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &FlowLock);
    KeAcquireInStackQueuedSpinLock(&FdoExtension->PdoListLock, &PdoListLock);

    for (PdoEntry = FdoExtension->PdoListHead.Flink;
         PdoEntry != &FdoExtension->PdoListHead;
         PdoEntry = PdoEntry->Flink)
    {
        PdoExtension = CONTAINING_RECORD(PdoEntry, PDO_DEVICE_EXTENSION, PdoListEntry);

        if ((PathId != SP_UNTAGGED && PdoExtension->Bus != PathId) ||
            (TargetId != SP_UNTAGGED && PdoExtension->Target != TargetId) ||
            (Lun != SP_UNTAGGED && PdoExtension->Lun != Lun))
        {
            continue;
        }

        for (Entry = PdoExtension->FlowControl.ActiveRequestsListHead.Flink;
             Entry != &PdoExtension->FlowControl.ActiveRequestsListHead;
             Entry = Entry->Flink)
        {
            RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, PdoEntry);

            if (RequestReference->State != RequestStateIssued || RequestReference->NotYetIssued)
                continue;

            RequestReference->Srb->SrbStatus = SrbStatus;
            if (SrbStatus != SRB_STATUS_SUCCESS)
                RequestReference->Srb->DataTransferLength = 0;

            PortQueueCompletion(FdoExtension, RequestReference);
        }
    }

    KeReleaseInStackQueuedSpinLock(&PdoListLock);
    KeReleaseInStackQueuedSpinLock(&FlowLock);
}


/* A request that does not complete in time makes the adapter reset */

static
BOOLEAN
NTAPI
PortResetBusSynchronized(
    _In_ PVOID Context)
{
    PFDO_DEVICE_EXTENSION FdoExtension = (PFDO_DEVICE_EXTENSION)Context;
    PHW_INITIALIZATION_DATA InitData = FdoExtension->Miniport.InitData;

    if (InitData == NULL || InitData->HwResetBus == NULL)
        return FALSE;

    return InitData->HwResetBus(&FdoExtension->Miniport.MiniportExtension->HwDeviceExtension, 0);
}


static
VOID
NTAPI
PortWatchdogDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    PFDO_DEVICE_EXTENSION FdoExtension = (PFDO_DEVICE_EXTENSION)Context;
    KLOCK_QUEUE_HANDLE FlowLock;
    KLOCK_QUEUE_HANDLE PdoListLock;
    PPDO_DEVICE_EXTENSION PdoExtension;
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PLIST_ENTRY PdoEntry;
    PLIST_ENTRY Entry;
    BOOLEAN Expired = FALSE;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (FdoExtension->PnpState != dsStarted)
        return;

    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &FlowLock);
    KeAcquireInStackQueuedSpinLock(&FdoExtension->PdoListLock, &PdoListLock);

    for (PdoEntry = FdoExtension->PdoListHead.Flink;
         PdoEntry != &FdoExtension->PdoListHead;
         PdoEntry = PdoEntry->Flink)
    {
        PdoExtension = CONTAINING_RECORD(PdoEntry, PDO_DEVICE_EXTENSION, PdoListEntry);

        for (Entry = PdoExtension->FlowControl.ActiveRequestsListHead.Flink;
             Entry != &PdoExtension->FlowControl.ActiveRequestsListHead;
             Entry = Entry->Flink)
        {
            RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, PdoEntry);

            if (RequestReference->State == RequestStateIssued &&
                RequestReference->TimeoutCounter != 0 &&
                --RequestReference->TimeoutCounter == 0)
            {
                Expired = TRUE;
            }
        }
    }

    KeReleaseInStackQueuedSpinLock(&PdoListLock);
    KeReleaseInStackQueuedSpinLock(&FlowLock);

    if (!Expired)
        return;

    DPRINT1("A request timed out, resetting the adapter\n");

    if (FdoExtension->Interrupt != NULL)
    {
        KeSynchronizeExecution(FdoExtension->Interrupt, PortResetBusSynchronized, FdoExtension);
    }
    else
    {
        PortResetBusSynchronized(FdoExtension);
    }

    /* Whatever the miniport still held is gone with the reset */
    PortCompleteIssuedRequests(FdoExtension,
                               SP_UNTAGGED,
                               SP_UNTAGGED,
                               SP_UNTAGGED,
                               SRB_STATUS_TIMEOUT);
}


VOID
PortStartWatchdog(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    LARGE_INTEGER DueTime;

    if (FdoExtension->WatchdogRunning)
        return;

    KeInitializeTimerEx(&FdoExtension->WatchdogTimer, SynchronizationTimer);
    KeInitializeDpc(&FdoExtension->WatchdogDpc, PortWatchdogDpc, FdoExtension);

    DueTime.QuadPart = -10000000LL;
    FdoExtension->WatchdogRunning = TRUE;
    KeSetTimerEx(&FdoExtension->WatchdogTimer, DueTime, 1000, &FdoExtension->WatchdogDpc);
}


VOID
PortStopWatchdog(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension)
{
    if (!FdoExtension->WatchdogRunning)
        return;

    FdoExtension->WatchdogRunning = FALSE;
    KeCancelTimer(&FdoExtension->WatchdogTimer);
}


static
VOID
PortCompleteRequest(
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PSCSI_REQUEST_BLOCK Srb;
    PIRP Irp;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PPDO_DEVICE_EXTENSION PdoExtension;
    KLOCK_QUEUE_HANDLE LockHandle;
    LIST_ENTRY Ready;
    PLIST_ENTRY Entry;
    NTSTATUS IoStatus;
    BOOLEAN FromReserve;

    /* Take out our information */
    Srb = RequestReference->Srb;
    Irp = RequestReference->Irp;
    PdoExtension = RequestReference->PdoExtension;
    FdoExtension = PdoExtension->FdoExtension;

    /* The reference is released further down, so remember this while it is still valid */
    FromReserve = RequestReference->FromReserve;

    DPRINT("Completing request: (%d:%d:%d) ReqRef %p Srb %p Irp %p Tag %x\n",
            Srb->PathId, Srb->TargetId, Srb->Lun, RequestReference, Srb, Irp, Srb->QueueTag);

    /* Return SG list resources back to system */
    if (RequestReference->ScatterGatherList)
    {
        FdoExtension->DmaAdapter->DmaOperations->
            PutScatterGatherList(FdoExtension->DmaAdapter,
                                 (PSCATTER_GATHER_LIST)RequestReference->ScatterGatherList,
                                 RequestReference->WriteToDevice);
        RequestReference->ScatterGatherList = NULL;
    }

    /* Unlock the pages if we are the ones who locked them */
    if (RequestReference->PagesLocked)
    {
        MmUnlockPages(Irp->MdlAddress);
        RequestReference->PagesLocked = FALSE;
    }

    InitializeListHead(&Ready);

    /* Take the request out of the flow control structures and update their data */
    KeAcquireInStackQueuedSpinLock(&FdoExtension->FlowControl.Lock, &LockHandle);
    StorpCheckFlowControl(FdoExtension);

    switch (RequestReference->State)
    {
        case RequestStateIssued:
        case RequestStateFdoBlocked:
            if (RequestReference->State == RequestStateIssued)
            {
                FdoExtension->FlowControl.OutstandingRequestCount--;
                if (FdoExtension->FlowControl.RemainingBusyRequests)
                {
                    --FdoExtension->FlowControl.RemainingBusyRequests;

                    /* Clear busy state as needed */
                    if (FdoExtension->FlowControl.OutstandingRequestCount == 0 ||
                        FdoExtension->FlowControl.RemainingBusyRequests == 0)
                    {
                        FdoExtension->FlowControl.IsBusy = FALSE;
                    }
                }
            }
            else
            {
                RemoveEntryList(&RequestReference->FdoEntry);
            }

            RemoveEntryList(&RequestReference->PdoEntry);
            --PdoExtension->FlowControl.OutstandingRequestCount;
            if (PdoExtension->FlowControl.RemainingBusyRequests)
            {
                --PdoExtension->FlowControl.RemainingBusyRequests;

                /* Clear busy state as needed */
                if (PdoExtension->FlowControl.OutstandingRequestCount == 0 ||
                    PdoExtension->FlowControl.RemainingBusyRequests == 0)
                {
                    PdoExtension->FlowControl.IsBusy = FALSE;
                }
            }

            /* Decrement strong ordered request count if needed */
            if (RequestReference->StrongOrdered)
            {
                --PdoExtension->FlowControl.StrongOrderedCount;
            }

            if (RequestReference->HasTag)
            {
                StorpFreeTag(PdoExtension, RequestReference->AssignedTag);
            }
            break;

        case RequestStatePdoWaiting:
            RemoveEntryList(&RequestReference->PdoEntry);
            break;

        default:
            break;
    }

    RequestReference->State = RequestStateIdle;

    /* Free the private data structure. No one should use it anymore */
    StorpSrbFreeRequestReference(Srb);
    RequestReference = NULL;

    /* Decide what can go next before the lock is released */
    PortCollectReadyRequests(FdoExtension, &Ready);

    StorpCheckFlowControl(FdoExtension);
    KeReleaseInStackQueuedSpinLock(&LockHandle);

    /* The miniport gets the next requests with no lock held, it may call back into us */
    while (!IsListEmpty(&Ready))
    {
        PQUEUED_REQUEST_REFERENCE Next;

        Entry = RemoveHeadList(&Ready);
        Next = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, FdoEntry);
        PortPdoIssueRequest(Next->PdoExtension, Next);
    }

    /*
     * Free SRB extension as this request will never go back to miniport again. Must free it before
     * IoCompleteRequest because class driver's completion routine may issue another request. If we
     * free it after IoCompleteRequest we may zero out the newly-issued SRB's extension, since one
     * single SRB can be reused between requests, and the SRB issued in completion routine could be
     * the same one we operating here.
     */
    if (Srb->SrbExtension)
    {
        /* The reserved one is handed back along with its packet, not freed */
        if (!FromReserve)
        {
            ExFreePoolWithTag(Srb->SrbExtension, TAG_SRB_EXTENSION);
        }
        Srb->SrbExtension = NULL;
    }

    switch (SRB_STATUS(Srb->SrbStatus))
    {
        case SRB_STATUS_SUCCESS:
            IoStatus = STATUS_SUCCESS;
            break;

        case SRB_STATUS_BUSY:
            IoStatus = STATUS_DEVICE_BUSY;
            break;

        case SRB_STATUS_NO_DEVICE:
        case SRB_STATUS_SELECTION_TIMEOUT:
            IoStatus = STATUS_NO_SUCH_DEVICE;
            break;

        case SRB_STATUS_TIMEOUT:
            IoStatus = STATUS_IO_TIMEOUT;
            break;

        default:
            IoStatus = STATUS_UNSUCCESSFUL; // FIXME:
            break;
    }
    Irp->IoStatus.Status = IoStatus;
    Irp->IoStatus.Information = Srb->DataTransferLength;

    /* We just gave memory back, so let one request that ran out of it through */
    PortRetryStarvedRequest(FdoExtension);

    DPRINT("Calling IoCompleteRequest\n");
    IoCompleteRequest(Irp, IO_DISK_INCREMENT);
}


VOID
NTAPI
PortCompletionDpc(
    _In_ PKDPC Dpc,
    _In_ PVOID Context,
    _In_ PVOID SystemArgument1,
    _In_ PVOID SystemArgument2)
{
    PQUEUED_REQUEST_REFERENCE RequestReference;
    PFDO_DEVICE_EXTENSION FdoExtension;
    PSLIST_ENTRY Entry;
    PSLIST_ENTRY Next;
    ULONG Count = 0;

    DPRINT("PortCompletionDpc(%p %p %p %p)\n", Dpc, Context, SystemArgument1, SystemArgument2);

    /* Take context pointer as FDO extension */
    FdoExtension = (PFDO_DEVICE_EXTENSION)Context;

    /* Flush all entries in the list and complete all requests */
    Entry = InterlockedFlushSList(&FdoExtension->CompletionList);
    while (Entry)
    {
        /* Prepare Next pointer first (Completion routine will free the memory that contains it) */
        Next = Entry->Next;

        /* Get original request */
        RequestReference = CONTAINING_RECORD(Entry, QUEUED_REQUEST_REFERENCE, CompletionEntry);

        /* Call real completion routine */
        PortCompleteRequest(RequestReference);

        /* Move on to next one */
        Entry = Next;
        ++Count;
    }

    DPRINT("Completed %d requests\n", Count);
}


/* Used by StorPortNotification(RequestComplete) */
VOID
StorpQueueRequestCompletion(
    _In_ PFDO_DEVICE_EXTENSION FdoExtension,
    _In_ PQUEUED_REQUEST_REFERENCE RequestReference)
{
    PortQueueCompletion(FdoExtension, RequestReference);
}

/* EOF */
