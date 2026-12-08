/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Transfers: control, bulk and interrupt
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_TRANSFER
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


/*
 * Every transfer is exactly one TD and goes through a driver-owned bounce
 * buffer (at most 64 KiB, never crossing a 64 KiB boundary). That keeps the
 * hardware away from caller memory, which makes cancellation trivial and
 * avoids all scatter/gather and 4 GiB address questions. It costs one copy.
 */

PXHCI_TRANSFER
XhciTransferAlloc(
    _In_ PXHCI_ENDPOINT Ep)
{
    PXHCI_TRANSFER Tr;

    Tr = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Tr), XHCI_TAG);
    if (!Tr)
        return NULL;

    RtlZeroMemory(Tr, sizeof(*Tr));
    Tr->Ep = Ep;
    Tr->Fdo = Ep->Slot->Fdo;
    KeInitializeEvent(&Tr->Event, NotificationEvent, FALSE);
    return Tr;
}

VOID
XhciTransferFree(
    _In_ PXHCI_TRANSFER Tr)
{
    if (Tr->PooledBounce)
        XhciBouncePut(Tr->Fdo, Tr->PooledBounce);
    else
        XhciDmaFree(&Tr->Bounce);

    ExFreePoolWithTag(Tr, XHCI_TAG);
}

NTSTATUS
XhciTransferSetupBuffer(
    _Inout_ PXHCI_TRANSFER Tr,
    _In_opt_ PVOID UserBuffer,
    _In_ ULONG Length,
    _In_ BOOLEAN DirIn)
{
    NTSTATUS Status;

    if (Length > XHCI_MAX_TRANSFER || (Length && !UserBuffer))
        return STATUS_INVALID_PARAMETER;

    Tr->UserBuffer = UserBuffer;
    Tr->Length = Length;
    Tr->DirIn = DirIn;

    if (!Length)
        return STATUS_SUCCESS;

    Tr->PooledBounce = XhciBounceGet(Tr->Fdo, Length);
    if (Tr->PooledBounce)
    {
        Tr->Bounce = Tr->PooledBounce->Dma;
    }
    else
    {
        Status = XhciDmaAlloc(&Tr->Bounce, Length, MmCached, 0x10000);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    if (!DirIn)
        RtlCopyMemory(Tr->Bounce.Va, UserBuffer, Length);

    return STATUS_SUCCESS;
}

USBD_STATUS
XhciCompletionCodeToUsbd(
    _In_ ULONG Code)
{
    switch (Code)
    {
        case XHCI_CC_SUCCESS:
        case XHCI_CC_SHORT_PACKET:
            return USBD_STATUS_SUCCESS;
        case XHCI_CC_STALL_ERROR:
            return USBD_STATUS_STALL_PID;
        case XHCI_CC_BABBLE_DETECTED:
            return USBD_STATUS_BABBLE_DETECTED;
        case XHCI_CC_DATA_BUFFER_ERROR:
            return USBD_STATUS_DATA_BUFFER_ERROR;
        case XHCI_CC_USB_TRANSACTION_ERROR:
            return USBD_STATUS_XACT_ERROR;
        case XHCI_CC_NO_PING_RESPONSE:
        case XHCI_CC_MISSED_SERVICE:
            return USBD_STATUS_DEV_NOT_RESPONDING;
        case XHCI_CC_RESOURCE_ERROR:
        case XHCI_CC_BANDWIDTH_ERROR:
            return USBD_STATUS_INSUFFICIENT_RESOURCES;
        default:
            return USBD_STATUS_REQUEST_FAILED;
    }
}

/* ---------------------------------------------------------------------- */
/* Queueing                                                               */
/* ---------------------------------------------------------------------- */

static
ULONG
XhciBuildTrbs(
    _In_ PXHCI_TRANSFER Tr,
    _Out_writes_(3) XHCI_TRB *Trbs)
{
    ULONG Count = 0;
    ULONGLONG BufferPa = Tr->Length ? (ULONGLONG)Tr->Bounce.Pa.QuadPart : 0;

    RtlZeroMemory(Trbs, 3 * sizeof(XHCI_TRB));

    if (!Tr->IsControl)
    {
        Trbs[0].Parameter = BufferPa;
        Trbs[0].Status = XHCI_TRB_LEN(Tr->Length) | XHCI_TRB_TD_SIZE(0);
        Trbs[0].Control = XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC | (Tr->DirIn ? XHCI_TRB_ISP : 0);
        return 1;
    }

    /* Setup stage: the 8 setup bytes travel inside the TRB itself */
    RtlCopyMemory(&Trbs[Count].Parameter, Tr->Setup, 8);
    Trbs[Count].Status = XHCI_TRB_LEN(8);
    Trbs[Count].Control = XHCI_TRB_TYPE(XHCI_TRB_SETUP_STAGE) | XHCI_TRB_IDT |
                          XHCI_TRB_TRT(Tr->Length ? (Tr->DirIn ? XHCI_TRT_IN : XHCI_TRT_OUT)
                                                  : XHCI_TRT_NO_DATA);
    Count++;

    if (Tr->Length)
    {
        Trbs[Count].Parameter = BufferPa;
        Trbs[Count].Status = XHCI_TRB_LEN(Tr->Length);
        Trbs[Count].Control = XHCI_TRB_TYPE(XHCI_TRB_DATA_STAGE) | XHCI_TRB_IOC |
                              (Tr->DirIn ? (XHCI_TRB_DIR_IN | XHCI_TRB_ISP) : 0);
        Count++;
    }

    /* Status stage runs in the opposite direction of the data stage */
    Trbs[Count].Control = XHCI_TRB_TYPE(XHCI_TRB_STATUS_STAGE) | XHCI_TRB_IOC |
                          ((!Tr->Length || !Tr->DirIn) ? XHCI_TRB_DIR_IN : 0);
    Count++;

    return Count;
}

NTSTATUS
XhciTransferQueue(
    _Inout_ PXHCI_TRANSFER Tr)
{
    PXHCI_ENDPOINT Ep = Tr->Ep;
    PXHCI_SLOT Slot = Ep->Slot;
    XHCI_TRB Trbs[3];
    ULONGLONG Pa[3];
    ULONG Count;
    KIRQL OldIrql;

    Count = XhciBuildTrbs(Tr, Trbs);

    KeAcquireSpinLock(&Ep->Lock, &OldIrql);

    if (Slot->Dead || !Ep->Active)
    {
        KeReleaseSpinLock(&Ep->Lock, OldIrql);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    if (!XhciRingEnqueue(&Ep->Ring, Trbs, Count, Pa))
    {
        KeReleaseSpinLock(&Ep->Lock, OldIrql);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Tr->LastTrbPa = Pa[Count - 1];
    Tr->DataTrbPa = (Tr->IsControl && Tr->Length) ? Pa[1] : 0;
    InsertTailList(&Ep->Pending, &Tr->Link);

    KeReleaseSpinLock(&Ep->Lock, OldIrql);

    XHCI_DB_WR32(Slot->Fdo, Slot->SlotId, XHCI_DB_EP_TARGET(Ep->Dci));

    if (Slot->Fdo->PollMode && (Tr->IsControl || Ep->Type == USB_ENDPOINT_TYPE_BULK))
    {
        InterlockedExchange(&Slot->Fdo->FastPollBudget, XHCI_FAST_POLL_ROUNDS);
        KeInsertQueueDpc(&Slot->Fdo->PollDpc, NULL, NULL);
    }

    return STATUS_SUCCESS;
}

static
VOID
NTAPI
XhciCancelIrp(
    _Inout_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PXHCI_ENDPOINT Ep = Irp->Tail.Overlay.DriverContext[0];
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PLIST_ENTRY Entry;
    BOOLEAN Found = FALSE;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(DeviceObject);

    IoReleaseCancelSpinLock(Irp->CancelIrql);

    /*
     * The hardware may still be working on the TRB, so the transfer (and its
     * bounce buffer) is parked until the endpoint has been flushed. The IRP
     * itself can complete right away: the hardware never sees caller memory.
     */
    KeAcquireSpinLock(&Ep->Lock, &OldIrql);
    for (Entry = Ep->Pending.Flink; Entry != &Ep->Pending; Entry = Entry->Flink)
    {
        PXHCI_TRANSFER Tr = CONTAINING_RECORD(Entry, XHCI_TRANSFER, Link);

        if (Tr->Irp == Irp)
        {
            RemoveEntryList(&Tr->Link);
            Tr->Irp = NULL;
            Tr->Urb = NULL;
            InsertTailList(&Ep->Zombies, &Tr->Link);
            Ep->FlushRequested = TRUE;
            Found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&Ep->Lock, OldIrql);

    if (Found)
        XhciRequestWork(Ep->Slot->Fdo);

    if (IoStack->Parameters.Others.Argument1)
        ((PURB)IoStack->Parameters.Others.Argument1)->UrbHeader.Status = USBD_STATUS_CANCELED;

    Irp->IoStatus.Status = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

/* Starts an IRP-backed transfer. The IRP is always pending afterwards. */
NTSTATUS
XhciTransferStartIrp(
    _Inout_ PXHCI_TRANSFER Tr,
    _In_ PIRP Irp)
{
    KIRQL CancelIrql;
    NTSTATUS Status;
    PURB Urb = Tr->Urb;

    Tr->Irp = Irp;
    Irp->Tail.Overlay.DriverContext[0] = Tr->Ep;
    IoMarkIrpPending(Irp);

    IoAcquireCancelSpinLock(&CancelIrql);
    if (Irp->Cancel)
    {
        IoReleaseCancelSpinLock(CancelIrql);
        Tr->Irp = NULL;
        if (Urb)
            Urb->UrbHeader.Status = USBD_STATUS_CANCELED;
        Irp->IoStatus.Status = STATUS_CANCELLED;
        Irp->IoStatus.Information = 0;
        XhciTransferFree(Tr);
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_PENDING;
    }

    IoSetCancelRoutine(Irp, XhciCancelIrp);
    Status = XhciTransferQueue(Tr);
    if (!NT_SUCCESS(Status))
        IoSetCancelRoutine(Irp, NULL);
    IoReleaseCancelSpinLock(CancelIrql);

    if (!NT_SUCCESS(Status))
    {
        Tr->Irp = NULL;
        if (Urb)
        {
            Urb->UrbHeader.Status = (Status == STATUS_DEVICE_NOT_CONNECTED)
                                    ? USBD_STATUS_DEVICE_GONE : USBD_STATUS_INSUFFICIENT_RESOURCES;
        }
        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information = 0;
        XhciTransferFree(Tr);
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }

    return STATUS_PENDING;
}

/* ---------------------------------------------------------------------- */
/* Completion                                                             */
/* ---------------------------------------------------------------------- */

VOID
XhciHandleTransferEvent(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_TRB Event,
    _Inout_ PLIST_ENTRY DoneList)
{
    ULONG SlotId = XHCI_EVT_SLOT(Event->Control);
    ULONG Dci = XHCI_EVT_EPID(Event->Control);
    ULONG Code = XHCI_EVT_CC(Event->Status);
    ULONG Residual = XHCI_EVT_RESIDUAL(Event->Status);
    ULONGLONG Pa = Event->Parameter;
    BOOLEAN Stopped = (Code == XHCI_CC_STOPPED || Code == XHCI_CC_STOPPED_LENGTH_INVALID ||
                       Code == XHCI_CC_STOPPED_SHORT_PACKET);
    BOOLEAN NeedWork = FALSE;
    PXHCI_SLOT Slot;
    PXHCI_ENDPOINT Ep;
    PLIST_ENTRY Entry;

    if (SlotId == 0 || SlotId > Fdo->SlotsEnabled || Dci == 0 || Dci > XHCI_MAX_ENDPOINTS)
        return;

    KeAcquireSpinLockAtDpcLevel(&Fdo->SlotLock);
    Slot = Fdo->Slots[SlotId];
    if (Slot)
        XhciSlotReference(Slot);
    KeReleaseSpinLockFromDpcLevel(&Fdo->SlotLock);

    if (!Slot)
        return;

    Ep = &Slot->Ep[Dci - 1];

    KeAcquireSpinLockAtDpcLevel(&Ep->Lock);
    if (Ep->Active)
    {
        for (Entry = Ep->Pending.Flink; Entry != &Ep->Pending; Entry = Entry->Flink)
        {
            PXHCI_TRANSFER Tr = CONTAINING_RECORD(Entry, XHCI_TRANSFER, Link);

            if (Pa != Tr->LastTrbPa && !(Tr->DataTrbPa && Pa == Tr->DataTrbPa))
                continue;

            if (Stopped)
                break;      /* stays queued, the flush path deals with it */

            if (Tr->DataTrbPa && Pa == Tr->DataTrbPa)
            {
                /* data stage of a control transfer: remember the residue */
                if (Code == XHCI_CC_SUCCESS || Code == XHCI_CC_SHORT_PACKET)
                {
                    Tr->DataSeen = TRUE;
                    Tr->DataResidual = Residual;
                    break;
                }
                Tr->DataResidual = Residual;
            }

            RemoveEntryList(&Tr->Link);
            XhciRingSetDequeueAfter(&Ep->Ring, Tr->LastTrbPa);

            if (Tr->IsControl || Ep->Type == USB_ENDPOINT_TYPE_BULK)
                InterlockedExchange(&Fdo->FastPollBudget, 0);

            Tr->CompletionCode = Code;
            Tr->UsbdStatus = XhciCompletionCodeToUsbd(Code);
            Tr->Status = (Tr->UsbdStatus == USBD_STATUS_SUCCESS) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;

            if (Tr->IsControl)
                Tr->Actual = Tr->DataSeen ? (Tr->Length - min(Tr->DataResidual, Tr->Length)) : 0;
            else
                Tr->Actual = Tr->Length - min(Residual, Tr->Length);

            if (Tr->UsbdStatus != USBD_STATUS_SUCCESS)
            {
                Ep->FlushRequested = TRUE;
                NeedWork = TRUE;
            }

            InsertTailList(DoneList, &Tr->Link);
            break;
        }
    }
    KeReleaseSpinLockFromDpcLevel(&Ep->Lock);

    if (NeedWork)
        XhciRequestWork(Fdo);

    XhciSlotRelease(Slot);
}

VOID
XhciFinishTransfer(
    _In_ PXHCI_TRANSFER Tr)
{
    PIRP Irp = Tr->Irp;
    KIRQL CancelIrql;
    PDRIVER_CANCEL CancelRoutine;

    if (Tr->Sync)
    {
        if (Tr->DirIn && Tr->UserBuffer && Tr->Actual && Tr->UsbdStatus == USBD_STATUS_SUCCESS)
            RtlCopyMemory(Tr->UserBuffer, Tr->Bounce.Va, min(Tr->Actual, Tr->Length));
        KeSetEvent(&Tr->Event, IO_NO_INCREMENT, FALSE);
        return;
    }

    if (!Irp)
    {
        XhciTransferFree(Tr);
        return;
    }

    IoAcquireCancelSpinLock(&CancelIrql);
    CancelRoutine = IoSetCancelRoutine(Irp, NULL);
    IoReleaseCancelSpinLock(CancelIrql);
    if (!CancelRoutine)
    {
        XhciTransferFree(Tr);
        return;
    }

    if (Tr->DirIn && Tr->UserBuffer && Tr->Actual && Tr->UsbdStatus == USBD_STATUS_SUCCESS)
        RtlCopyMemory(Tr->UserBuffer, Tr->Bounce.Va, min(Tr->Actual, Tr->Length));

    if (Tr->Urb)
    {
        Tr->Urb->UrbHeader.Status = Tr->UsbdStatus;
        if (Tr->UrbLength)
            *Tr->UrbLength = Tr->Actual;
    }

    Irp->IoStatus.Status = Tr->Status;
    Irp->IoStatus.Information = 0;
    XhciTransferFree(Tr);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

/* ---------------------------------------------------------------------- */
/* Synchronous control transfers (enumeration, SET_CONFIGURATION, ...)    */
/* ---------------------------------------------------------------------- */

NTSTATUS
XhciControlSync(
    _In_ PXHCI_SLOT Slot,
    _In_ UCHAR RequestType,
    _In_ UCHAR Request,
    _In_ USHORT Value,
    _In_ USHORT Index,
    _In_ USHORT Length,
    _Inout_opt_ PVOID Buffer,
    _Out_opt_ PULONG Actual)
{
    PXHCI_ENDPOINT Ep = &Slot->Ep[0];
    PXHCI_TRANSFER Tr;
    NTSTATUS Status;

    PAGED_CODE();

    if (Actual)
        *Actual = 0;

    Tr = XhciTransferAlloc(Ep);
    if (!Tr)
        return STATUS_INSUFFICIENT_RESOURCES;

    Tr->IsControl = TRUE;
    Tr->Sync = TRUE;
    Tr->Setup[0] = RequestType;
    Tr->Setup[1] = Request;
    Tr->Setup[2] = (UCHAR)(Value & 0xFF);
    Tr->Setup[3] = (UCHAR)(Value >> 8);
    Tr->Setup[4] = (UCHAR)(Index & 0xFF);
    Tr->Setup[5] = (UCHAR)(Index >> 8);
    Tr->Setup[6] = (UCHAR)(Length & 0xFF);
    Tr->Setup[7] = (UCHAR)(Length >> 8);

    Status = XhciTransferSetupBuffer(Tr, Buffer, Length, !!(RequestType & 0x80));
    if (NT_SUCCESS(Status))
        Status = XhciTransferQueue(Tr);
    if (!NT_SUCCESS(Status))
    {
        XhciTransferFree(Tr);
        return Status;
    }

#if XHCI_ENUM_TRACE
    DPRINT1("xHCI[%04x]   slot %u ctrl %02x/%02x val %04x len %u queued\n",
            Slot->Fdo->DeviceId, Slot->SlotId, RequestType, Request, Value, Length);
#endif

    Status = XhciWaitEvent(Slot->Fdo, &Tr->Event, XHCI_CTRL_TIMEOUT_MS);
    if (Status == STATUS_TIMEOUT)
    {
        PXHCI_FDO Fdo = Slot->Fdo;

        DPRINT1("xHCI: slot %u: control request %02x/%02x timed out (USBSTS %08lx IMAN %08lx PORTSC %08lx)\n",
                Slot->SlotId, RequestType, Request,
                XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS),
                XHCI_RT_RD32(Fdo, XHCI_IR0 + XHCI_IR_IMAN),
                XHCI_PORTSC_RD(Fdo, Slot->RootPort));

        /* flushing completes the transfer with an error and signals the event */
        XhciEndpointFlush(Ep, USBD_STATUS_CANCELED);

        if (XhciWaitEvent(Fdo, &Tr->Event, 1000) == STATUS_TIMEOUT)
        {
            DPRINT1("xHCI: slot %u: transfer still owned by the ring after flush, leaking it\n",
                    Slot->SlotId);
            return STATUS_IO_TIMEOUT;   /* still owned by the ring: leak rather than crash */
        }

        XhciTransferFree(Tr);
        return STATUS_IO_TIMEOUT;
    }

    Status = Tr->Status;
    if (Actual)
        *Actual = Tr->Actual;

#if XHCI_ENUM_TRACE
    DPRINT1("xHCI[%04x]   slot %u ctrl %02x/%02x done: %lx, %lu bytes, code %lu\n",
            Slot->Fdo->DeviceId, Slot->SlotId, RequestType, Request,
            Status, Tr->Actual, Tr->CompletionCode);
#endif

    if (!NT_SUCCESS(Status))
        DPRINT1("xHCI: slot %u: control request %02x/%02x failed (USBD %08lx, code %lu)\n",
                Slot->SlotId, RequestType, Request, Tr->UsbdStatus, Tr->CompletionCode);

    XhciTransferFree(Tr);
    return Status;
}
