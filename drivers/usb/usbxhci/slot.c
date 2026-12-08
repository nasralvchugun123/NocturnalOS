/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Device slots: enumeration, contexts, endpoint configuration
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_ENUMERATION
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


#define XHCI_SS_COMPANION_TYPE  0x30

typedef struct _XHCI_EP_INFO
{
    UCHAR Address;
    UCHAR Attributes;
    USHORT MaxPacketRaw;
    UCHAR Interval;
    UCHAR MaxBurst;
} XHCI_EP_INFO, *PXHCI_EP_INFO;

/* ---------------------------------------------------------------------- */
/* Reference counting                                                     */
/* ---------------------------------------------------------------------- */

VOID
XhciSlotReference(
    _In_ PXHCI_SLOT Slot)
{
    InterlockedIncrement(&Slot->RefCount);
}

VOID
XhciSlotRelease(
    _In_ PXHCI_SLOT Slot)
{
    if (InterlockedDecrement(&Slot->RefCount) == 0)
    {
        if (Slot->Config)
            ExFreePoolWithTag(Slot->Config, XHCI_TAG);
        ExFreePoolWithTag(Slot, XHCI_TAG);
    }
}

static
PXHCI_SLOT
XhciSlotAlloc(
    _In_ PXHCI_FDO Fdo)
{
    PXHCI_SLOT Slot;
    ULONG i;

    Slot = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Slot), XHCI_TAG);
    if (!Slot)
        return NULL;

    RtlZeroMemory(Slot, sizeof(*Slot));
    Slot->Fdo = Fdo;
    Slot->RefCount = 1;

    for (i = 0; i < XHCI_MAX_ENDPOINTS; i++)
    {
        PXHCI_ENDPOINT Ep = &Slot->Ep[i];

        Ep->Slot = Slot;
        Ep->Dci = (UCHAR)(i + 1);
        KeInitializeSpinLock(&Ep->Lock);
        InitializeListHead(&Ep->Pending);
        InitializeListHead(&Ep->Zombies);
    }

    return Slot;
}

/* ---------------------------------------------------------------------- */
/* Endpoint helpers                                                       */
/* ---------------------------------------------------------------------- */

/*
 * Takes every transfer off an endpoint and completes it with the given
 * status. Used when the endpoint (or the whole device) goes away.
 */
VOID
XhciEndpointDrain(
    _In_ PXHCI_ENDPOINT Ep,
    _In_ USBD_STATUS Status)
{
    LIST_ENTRY Local;
    LIST_ENTRY Zombies;
    KIRQL OldIrql;

    InitializeListHead(&Local);
    InitializeListHead(&Zombies);

    KeAcquireSpinLock(&Ep->Lock, &OldIrql);
    Ep->Active = FALSE;
    while (!IsListEmpty(&Ep->Pending))
        InsertTailList(&Local, RemoveHeadList(&Ep->Pending));
    while (!IsListEmpty(&Ep->Zombies))
        InsertTailList(&Zombies, RemoveHeadList(&Ep->Zombies));
    KeReleaseSpinLock(&Ep->Lock, OldIrql);

    while (!IsListEmpty(&Zombies))
    {
        PXHCI_TRANSFER Zombie = CONTAINING_RECORD(RemoveHeadList(&Zombies), XHCI_TRANSFER, Link);
        XhciTransferFree(Zombie);
    }

    while (!IsListEmpty(&Local))
    {
        PXHCI_TRANSFER Tr = CONTAINING_RECORD(RemoveHeadList(&Local), XHCI_TRANSFER, Link);

        Tr->UsbdStatus = Status;
        Tr->Status = (Status == USBD_STATUS_CANCELED) ? STATUS_CANCELLED : STATUS_DEVICE_NOT_CONNECTED;
        XhciFinishTransfer(Tr);
    }
}

static
VOID
XhciEndpointFreeRing(
    _In_ PXHCI_ENDPOINT Ep)
{
    if (Ep->Ring.Dma.Va)
        XhciRingFree(&Ep->Ring);
}

/*
 * Recovers an endpoint after a stall or a cancelled transfer, then fails
 * everything that was queued on it. PASSIVE_LEVEL.
 */
NTSTATUS
XhciEndpointFlush(
    _In_ PXHCI_ENDPOINT Ep,
    _In_ USBD_STATUS Status)
{
    PXHCI_SLOT Slot = Ep->Slot;
    PXHCI_FDO Fdo = Slot->Fdo;
    XHCI_TRB Trb;
    XHCI_CMD_RESULT Result;
    LIST_ENTRY Local;
    LIST_ENTRY Zombies;
    ULONGLONG NewDeq;
    ULONG State, Cycle;
    KIRQL OldIrql;
    NTSTATUS CmdStatus;

    PAGED_CODE();

    if (Slot->Dead || !Ep->Active || Fdo->Removed)
        return STATUS_DEVICE_NOT_CONNECTED;

    State = XHCI_EP0_GET_STATE(XHCI_CTX(Slot->DeviceCtx.Va, Ep->Dci, Fdo->ContextSize)[0]);

    RtlZeroMemory(&Trb, sizeof(Trb));
    if (State == XHCI_EP_STATE_RUNNING)
    {
        Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_STOP_ENDPOINT) | XHCI_TRB_SLOT(Slot->SlotId) |
                      XHCI_TRB_EPID(Ep->Dci);
        CmdStatus = XhciCommand(Fdo, &Trb, &Result);
        if (!NT_SUCCESS(CmdStatus) || (Result.Code != XHCI_CC_SUCCESS &&
                                       Result.Code != XHCI_CC_CONTEXT_STATE_ERROR))
            DPRINT1("xHCI: stop endpoint %u failed (%lx, code %lu)\n", Ep->Dci, CmdStatus, Result.Code);
    }
    else if (State == XHCI_EP_STATE_HALTED)
    {
        Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_RESET_ENDPOINT) | XHCI_TRB_SLOT(Slot->SlotId) |
                      XHCI_TRB_EPID(Ep->Dci);
        CmdStatus = XhciCommand(Fdo, &Trb, &Result);
        if (!NT_SUCCESS(CmdStatus) || Result.Code != XHCI_CC_SUCCESS)
            DPRINT1("xHCI: reset endpoint %u failed (%lx, code %lu)\n", Ep->Dci, CmdStatus, Result.Code);
    }

    /* skip everything that is still queued: the ring restarts at the enqueue pointer */
    InitializeListHead(&Local);
    InitializeListHead(&Zombies);
    KeAcquireSpinLock(&Ep->Lock, &OldIrql);
    while (!IsListEmpty(&Ep->Pending))
        InsertTailList(&Local, RemoveHeadList(&Ep->Pending));
    Ep->Ring.Dequeue = Ep->Ring.Enqueue;
    NewDeq = XhciRingEnqueuePa(&Ep->Ring);
    Cycle = Ep->Ring.Cycle;
    KeReleaseSpinLock(&Ep->Lock, OldIrql);

    RtlZeroMemory(&Trb, sizeof(Trb));
    Trb.Parameter = (NewDeq & ~0xFULL) | Cycle;
    Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_SET_TR_DEQUEUE) | XHCI_TRB_SLOT(Slot->SlotId) |
                  XHCI_TRB_EPID(Ep->Dci);
    CmdStatus = XhciCommand(Fdo, &Trb, &Result);
    if (!NT_SUCCESS(CmdStatus) || Result.Code != XHCI_CC_SUCCESS)
        DPRINT1("xHCI: set TR dequeue on endpoint %u failed (%lx, code %lu)\n",
                Ep->Dci, CmdStatus, Result.Code);

    /* the hardware is done with the old TRBs now */
    KeAcquireSpinLock(&Ep->Lock, &OldIrql);
    while (!IsListEmpty(&Ep->Zombies))
        InsertTailList(&Zombies, RemoveHeadList(&Ep->Zombies));
    KeReleaseSpinLock(&Ep->Lock, OldIrql);

    while (!IsListEmpty(&Zombies))
    {
        PXHCI_TRANSFER Zombie = CONTAINING_RECORD(RemoveHeadList(&Zombies), XHCI_TRANSFER, Link);
        XhciTransferFree(Zombie);
    }

    while (!IsListEmpty(&Local))
    {
        PXHCI_TRANSFER Tr = CONTAINING_RECORD(RemoveHeadList(&Local), XHCI_TRANSFER, Link);

        Tr->UsbdStatus = Status;
        Tr->Status = STATUS_CANCELLED;
        XhciFinishTransfer(Tr);
    }

    /* kick the endpoint back to Running */
    XHCI_DB_WR32(Fdo, Slot->SlotId, XHCI_DB_EP_TARGET(Ep->Dci));
    return STATUS_SUCCESS;
}

VOID
XhciFlushRequestedEndpoints(
    _In_ PXHCI_FDO Fdo)
{
    ULONG Id, Dci;

    for (Id = 1; Id <= Fdo->SlotsEnabled && Fdo->Started; Id++)
    {
        PXHCI_SLOT Slot;
        KIRQL OldIrql;

        KeAcquireSpinLock(&Fdo->SlotLock, &OldIrql);
        Slot = Fdo->Slots[Id];
        if (Slot)
            XhciSlotReference(Slot);
        KeReleaseSpinLock(&Fdo->SlotLock, OldIrql);

        if (!Slot)
            continue;

        for (Dci = 1; Dci <= XHCI_MAX_ENDPOINTS; Dci++)
        {
            PXHCI_ENDPOINT Ep = &Slot->Ep[Dci - 1];

            if (Ep->FlushRequested)
            {
                Ep->FlushRequested = FALSE;
                XhciEndpointFlush(Ep, USBD_STATUS_CANCELED);
            }
        }

        XhciSlotRelease(Slot);
    }
}

/* ---------------------------------------------------------------------- */
/* Contexts                                                               */
/* ---------------------------------------------------------------------- */

static
ULONG
XhciDefaultEp0MaxPacket(
    _In_ ULONG Speed)
{
    switch (Speed)
    {
        case XHCI_SPEED_HIGH:
            return 64;
        case XHCI_SPEED_SUPER:
        case XHCI_SPEED_SUPER_PLUS:
            return 512;
        default:
            return 8;
    }
}

static
VOID
XhciSetTrDequeue(
    _Out_writes_(2) PULONG Dw,
    _In_ PXHCI_RING Ring)
{
    ULONGLONG Deq = XhciRingEnqueuePa(Ring);

    Dw[0] = (ULONG)(Deq & 0xFFFFFFF0UL) | (Ring->Cycle & 1);
    Dw[1] = (ULONG)(Deq >> 32);
}

/* Input context for the Address Device command: slot + default control endpoint */
static
VOID
XhciBuildAddressInput(
    _In_ PXHCI_SLOT Slot)
{
    ULONG Csz = Slot->Fdo->ContextSize;
    PXHCI_ENDPOINT Ep0 = &Slot->Ep[0];
    PULONG Icc, Sc, E0;

    RtlZeroMemory(Slot->InputCtx.Va, Slot->InputCtx.Size);

    Icc = XHCI_CTX(Slot->InputCtx.Va, 0, Csz);
    Sc = XHCI_CTX(Slot->InputCtx.Va, 1, Csz);
    E0 = XHCI_CTX(Slot->InputCtx.Va, 2, Csz);

    Icc[XHCI_ICC_ADD] = XHCI_ADD_FLAG(0) | XHCI_ADD_FLAG(1);

    Sc[0] = XHCI_SLOT0_ROUTE(0) | XHCI_SLOT0_SPEED(Slot->Speed) | XHCI_SLOT0_ENTRIES(1);
    Sc[1] = XHCI_SLOT1_ROOT_PORT(Slot->RootPort);

    E0[0] = 0;
    E0[1] = XHCI_EP1_CERR(3) | XHCI_EP1_TYPE(XHCI_EP_TYPE_CONTROL) | XHCI_EP1_MAXPKT(Ep0->MaxPacket);
    XhciSetTrDequeue(&E0[2], &Ep0->Ring);
    E0[4] = XHCI_EP4_AVG_TRB_LEN(8);
}

static
NTSTATUS
XhciAddressDevice(
    _In_ PXHCI_SLOT Slot,
    _In_ BOOLEAN BlockSetAddress)
{
    XHCI_TRB Trb;
    XHCI_CMD_RESULT Result;
    NTSTATUS Status;

    RtlZeroMemory(&Trb, sizeof(Trb));
    Trb.Parameter = Slot->InputCtx.Pa.QuadPart;
    Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_ADDRESS_DEVICE) | XHCI_TRB_SLOT(Slot->SlotId) |
                  (BlockSetAddress ? XHCI_TRB_BSR : 0);

    Status = XhciCommand(Slot->Fdo, &Trb, &Result);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Result.Code != XHCI_CC_SUCCESS)
    {
        DPRINT1("xHCI: address device (BSR %u) failed, code %lu\n", BlockSetAddress, Result.Code);
        return STATUS_DEVICE_NOT_READY;
    }

    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------------- */
/* Slot life cycle                                                        */
/* ---------------------------------------------------------------------- */

NTSTATUS
XhciSlotCreate(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_PORT Port,
    _In_ ULONG Speed,
    _Out_ PXHCI_SLOT *OutSlot)
{
    XHCI_TRB Trb;
    XHCI_CMD_RESULT Result;
    PXHCI_SLOT Slot;
    UCHAR Buffer[8];
    USB_CONFIGURATION_DESCRIPTOR Cfg9;
    ULONG SlotId, Actual, Mps0;
    KIRQL OldIrql;
    NTSTATUS Status;

    PAGED_CODE();

    *OutSlot = NULL;

    XhciEnumStage(Fdo, Port->Number, "slot: Enable Slot command", Port->SlotType);
    RtlZeroMemory(&Trb, sizeof(Trb));
    Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_ENABLE_SLOT) | XHCI_TRB_SLOT_TYPE(Port->SlotType);
    Status = XhciCommand(Fdo, &Trb, &Result);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Result.Code != XHCI_CC_SUCCESS)
    {
        DPRINT1("xHCI: enable slot failed, code %lu\n", Result.Code);
        return (Result.Code == XHCI_CC_NO_SLOTS_AVAILABLE) ? STATUS_INSUFFICIENT_RESOURCES
                                                           : STATUS_UNSUCCESSFUL;
    }

    SlotId = Result.SlotId;
    if (SlotId == 0 || SlotId > Fdo->SlotsEnabled || Fdo->Slots[SlotId])
    {
        DPRINT1("xHCI: controller returned a bad slot id %lu\n", SlotId);
        return STATUS_UNSUCCESSFUL;
    }

    Slot = XhciSlotAlloc(Fdo);
    if (!Slot)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto DisableOnly;
    }

    Slot->SlotId = (UCHAR)SlotId;
    Slot->RootPort = Port->Number;
    Slot->Speed = (UCHAR)Speed;

    XhciEnumStage(Fdo, Port->Number, "slot: got slot id, allocating contexts", SlotId);

    Status = XhciDmaAlloc(&Slot->DeviceCtx, PAGE_SIZE, MmCached, 0);
    if (NT_SUCCESS(Status))
        Status = XhciDmaAlloc(&Slot->InputCtx, PAGE_SIZE, MmCached, 0);
    if (NT_SUCCESS(Status))
        Status = XhciRingInit(&Slot->Ep[0].Ring);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Slot->Ep[0].Active = TRUE;
    Slot->Ep[0].Type = USB_ENDPOINT_TYPE_CONTROL;
    Slot->Ep[0].MaxPacket = (USHORT)XhciDefaultEp0MaxPacket(Speed);

    /* publish the slot before the first command that can produce events for it */
    ((PULONGLONG)Fdo->Dcbaa.Va)[SlotId] = Slot->DeviceCtx.Pa.QuadPart;
    KeMemoryBarrier();

    KeAcquireSpinLock(&Fdo->SlotLock, &OldIrql);
    Fdo->Slots[SlotId] = Slot;
    Port->Slot = Slot;
    KeReleaseSpinLock(&Fdo->SlotLock, OldIrql);

    /* Step 1: default state only (BSR), so the device is still at address 0 */
    XhciEnumStage(Fdo, Port->Number, "slot: Address Device (BSR=1)", Slot->Ep[0].MaxPacket);
    XhciBuildAddressInput(Slot);
    Status = XhciAddressDevice(Slot, TRUE);
    if (!NT_SUCCESS(Status))
        goto Fail;

    /* Step 2: learn the real EP0 packet size from the first 8 descriptor bytes */
    XhciEnumStage(Fdo, Port->Number, "slot: GET_DESCRIPTOR(device, 8)", SlotId);
    RtlZeroMemory(Buffer, sizeof(Buffer));
    Status = XhciControlSync(Slot, 0x80, USB_REQUEST_GET_DESCRIPTOR,
                             (USB_DEVICE_DESCRIPTOR_TYPE << 8), 0, sizeof(Buffer), Buffer, &Actual);
    if (!NT_SUCCESS(Status) || Actual < sizeof(Buffer))
    {
        DPRINT1("xHCI: slot %lu: cannot read the first device descriptor bytes (%lx)\n", SlotId, Status);
        Status = NT_SUCCESS(Status) ? STATUS_DEVICE_DATA_ERROR : Status;
        goto Fail;
    }

    Mps0 = Buffer[7];
    if (Speed >= XHCI_SPEED_SUPER)
        Mps0 = (Mps0 < 16) ? (1UL << Mps0) : 512;
    if (Mps0 == 0)
        Mps0 = XhciDefaultEp0MaxPacket(Speed);
    Slot->Ep[0].MaxPacket = (USHORT)Mps0;

    /* Step 3: address the device for real. The EP0 ring restarts from scratch. */
    XhciEnumStage(Fdo, Port->Number, "slot: Address Device (BSR=0), ep0 mps", Mps0);
    XhciRingReset(&Slot->Ep[0].Ring);
    XhciBuildAddressInput(Slot);
    Status = XhciAddressDevice(Slot, FALSE);
    if (!NT_SUCCESS(Status))
        goto Fail;

    /* SET_ADDRESS recovery; some real devices need more than the 2 ms the spec promises */
    XhciEnumStage(Fdo, Port->Number, "slot: SET_ADDRESS recovery delay", 10);
    XhciDelayMs(10);

    XhciEnumStage(Fdo, Port->Number, "slot: GET_DESCRIPTOR(device, 18)", SlotId);

    Status = XhciControlSync(Slot, 0x80, USB_REQUEST_GET_DESCRIPTOR,
                             (USB_DEVICE_DESCRIPTOR_TYPE << 8), 0,
                             sizeof(Slot->DevDesc), &Slot->DevDesc, &Actual);
    if (!NT_SUCCESS(Status) || Actual < sizeof(Slot->DevDesc))
    {
        DPRINT1("xHCI: slot %lu: cannot read the device descriptor (%lx)\n", SlotId, Status);
        Status = NT_SUCCESS(Status) ? STATUS_DEVICE_DATA_ERROR : Status;
        goto Fail;
    }

    /* Configuration 0: header first, then the whole thing */
    XhciEnumStage(Fdo, Port->Number, "slot: GET_DESCRIPTOR(config, 9)", SlotId);
    RtlZeroMemory(&Cfg9, sizeof(Cfg9));
    Status = XhciControlSync(Slot, 0x80, USB_REQUEST_GET_DESCRIPTOR,
                             (USB_CONFIGURATION_DESCRIPTOR_TYPE << 8), 0,
                             sizeof(Cfg9), &Cfg9, &Actual);
    if (!NT_SUCCESS(Status) || Actual < sizeof(Cfg9) ||
        Cfg9.wTotalLength < sizeof(Cfg9) || Cfg9.wTotalLength > 8192)
    {
        DPRINT1("xHCI: slot %lu: cannot read the configuration descriptor (%lx)\n", SlotId, Status);
        Status = NT_SUCCESS(Status) ? STATUS_DEVICE_DATA_ERROR : Status;
        goto Fail;
    }

    Slot->Config = ExAllocatePoolWithTag(NonPagedPool, Cfg9.wTotalLength, XHCI_TAG);
    if (!Slot->Config)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    XhciEnumStage(Fdo, Port->Number, "slot: GET_DESCRIPTOR(config, full)", Cfg9.wTotalLength);
    RtlZeroMemory(Slot->Config, Cfg9.wTotalLength);
    Status = XhciControlSync(Slot, 0x80, USB_REQUEST_GET_DESCRIPTOR,
                             (USB_CONFIGURATION_DESCRIPTOR_TYPE << 8), 0,
                             Cfg9.wTotalLength, Slot->Config, &Actual);
    if (!NT_SUCCESS(Status) || Actual < Cfg9.wTotalLength)
    {
        DPRINT1("xHCI: slot %lu: cannot read the full configuration (%lx)\n", SlotId, Status);
        Status = NT_SUCCESS(Status) ? STATUS_DEVICE_DATA_ERROR : Status;
        goto Fail;
    }

    DPRINT1("xHCI: slot %lu port %u: %04x:%04x USB%x.%02x cls %02x spd %lu ep0 %u\n",
            SlotId, Slot->RootPort,
            Slot->DevDesc.idVendor, Slot->DevDesc.idProduct,
            Slot->DevDesc.bcdUSB >> 8, Slot->DevDesc.bcdUSB & 0xFF,
            Slot->DevDesc.bDeviceClass, Speed, Slot->Ep[0].MaxPacket);

    *OutSlot = Slot;
    return STATUS_SUCCESS;

Fail:
    XhciSlotDestroy(Slot);
    return Status;

DisableOnly:
    RtlZeroMemory(&Trb, sizeof(Trb));
    Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT) | XHCI_TRB_SLOT(SlotId);
    XhciCommand(Fdo, &Trb, &Result);
    return Status;
}

VOID
XhciSlotDestroy(
    _In_ PXHCI_SLOT Slot)
{
    PXHCI_FDO Fdo = Slot->Fdo;
    XHCI_TRB Trb;
    XHCI_CMD_RESULT Result;
    KIRQL OldIrql;
    ULONG i;

    PAGED_CODE();

    if (InterlockedExchange(&Slot->Dead, 1))
        return;

    XhciMarkPdoMissing(Slot);

    /* After this command the controller no longer touches any of our memory */
    if (!Fdo->Removed)
    {
        RtlZeroMemory(&Trb, sizeof(Trb));
        Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT) | XHCI_TRB_SLOT(Slot->SlotId);
        if (!NT_SUCCESS(XhciCommand(Fdo, &Trb, &Result)) || Result.Code != XHCI_CC_SUCCESS)
            DPRINT1("xHCI: disable slot %u failed\n", Slot->SlotId);
    }

    for (i = 0; i < XHCI_MAX_ENDPOINTS; i++)
    {
        XhciEndpointDrain(&Slot->Ep[i], USBD_STATUS_DEVICE_GONE);
        XhciEndpointFreeRing(&Slot->Ep[i]);
    }

    ((PULONGLONG)Fdo->Dcbaa.Va)[Slot->SlotId] = 0;

    KeAcquireSpinLock(&Fdo->SlotLock, &OldIrql);
    if (Fdo->Slots[Slot->SlotId] == Slot)
        Fdo->Slots[Slot->SlotId] = NULL;
    if (Fdo->Ports && Slot->RootPort && Fdo->Ports[Slot->RootPort - 1].Slot == Slot)
        Fdo->Ports[Slot->RootPort - 1].Slot = NULL;
    KeReleaseSpinLock(&Fdo->SlotLock, OldIrql);

    XhciDmaFree(&Slot->InputCtx);
    XhciDmaFree(&Slot->DeviceCtx);
    Slot->HwReleased = TRUE;

    /* the controller's reference; the child PDO may keep the slot alive a bit longer */
    XhciSlotRelease(Slot);
}

/* ---------------------------------------------------------------------- */
/* Configuration                                                          */
/* ---------------------------------------------------------------------- */

static
PUSB_INTERFACE_DESCRIPTOR
XhciFindInterface(
    _In_ PUSB_CONFIGURATION_DESCRIPTOR Cfg,
    _In_ UCHAR Number,
    _In_ UCHAR Alternate)
{
    PUCHAR p = (PUCHAR)Cfg + Cfg->bLength;
    PUCHAR End = (PUCHAR)Cfg + Cfg->wTotalLength;

    while (p + 2 <= End && p[0] >= 2 && p + p[0] <= End)
    {
        if (p[1] == USB_INTERFACE_DESCRIPTOR_TYPE && p[0] >= sizeof(USB_INTERFACE_DESCRIPTOR))
        {
            PUSB_INTERFACE_DESCRIPTOR Intf = (PUSB_INTERFACE_DESCRIPTOR)p;

            if (Intf->bInterfaceNumber == Number && Intf->bAlternateSetting == Alternate)
                return Intf;
        }
        p += p[0];
    }

    return NULL;
}

/* Collects the endpoint descriptors that belong to one interface descriptor */
static
ULONG
XhciParseEndpoints(
    _In_ PUSB_CONFIGURATION_DESCRIPTOR Cfg,
    _In_ PUSB_INTERFACE_DESCRIPTOR Intf,
    _Out_writes_(Max) PXHCI_EP_INFO Out,
    _In_ ULONG Max)
{
    PUCHAR p = (PUCHAR)Intf + Intf->bLength;
    PUCHAR End = (PUCHAR)Cfg + Cfg->wTotalLength;
    ULONG Count = 0;

    while (p + 2 <= End && p[0] >= 2 && p + p[0] <= End)
    {
        if (p[1] == USB_INTERFACE_DESCRIPTOR_TYPE)
            break;

        if (p[1] == USB_ENDPOINT_DESCRIPTOR_TYPE && p[0] >= 7 && Count < Max)
        {
            PUSB_ENDPOINT_DESCRIPTOR Ed = (PUSB_ENDPOINT_DESCRIPTOR)p;
            PXHCI_EP_INFO Info = &Out[Count++];
            PUCHAR Next = p + p[0];

            Info->Address = Ed->bEndpointAddress;
            Info->Attributes = Ed->bmAttributes;
            Info->MaxPacketRaw = Ed->wMaxPacketSize;
            Info->Interval = Ed->bInterval;
            Info->MaxBurst = 0;

            if (Next + 3 <= End && Next[0] >= 6 && Next[1] == XHCI_SS_COMPANION_TYPE)
                Info->MaxBurst = Next[2];
        }

        p += p[0];
    }

    return Count;
}

static
ULONG
XhciIntervalExponent(
    _In_ ULONG Speed,
    _In_ ULONG TransferType,
    _In_ ULONG Interval)
{
    ULONG Exp, Value;

    if (TransferType != USB_ENDPOINT_TYPE_INTERRUPT)
        return 0;

    if (Speed >= XHCI_SPEED_HIGH)
    {
        Exp = Interval ? Interval - 1 : 0;
        return min(Exp, 15);
    }

    /* low/full speed: bInterval is in milliseconds, the context wants 125 us exponents */
    Value = (Interval ? Interval : 1) * 8;
    Exp = 0;
    while (Exp < 31 && (1UL << Exp) < Value)
        Exp++;

    return min(max(Exp, 3), 10);
}

static
NTSTATUS
XhciDeconfigure(
    _In_ PXHCI_SLOT Slot)
{
    XHCI_TRB Trb;
    XHCI_CMD_RESULT Result;
    NTSTATUS Status;
    ULONG i;

    RtlZeroMemory(&Trb, sizeof(Trb));
    Trb.Parameter = Slot->InputCtx.Pa.QuadPart;
    Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_CONFIGURE_ENDPOINT) | XHCI_TRB_SLOT(Slot->SlotId) | XHCI_TRB_DC;

    Status = XhciCommand(Slot->Fdo, &Trb, &Result);
    if (!NT_SUCCESS(Status) || Result.Code != XHCI_CC_SUCCESS)
        DPRINT1("xHCI: deconfigure failed (%lx, code %lu)\n", Status, Result.Code);

    for (i = 1; i < XHCI_MAX_ENDPOINTS; i++)
    {
        XhciEndpointDrain(&Slot->Ep[i], USBD_STATUS_CANCELED);
        XhciEndpointFreeRing(&Slot->Ep[i]);
    }

    Slot->ConfigValue = 0;
    return Status;
}

/*
 * URB_FUNCTION_SELECT_CONFIGURATION: sets up the endpoints of the requested
 * interfaces, issues Configure Endpoint, then SET_CONFIGURATION. The pipe
 * handles handed back to the class driver are XHCI_ENDPOINT pointers.
 * PASSIVE_LEVEL.
 */
NTSTATUS
XhciSlotSelectConfiguration(
    _In_ PXHCI_SLOT Slot,
    _Inout_ PURB Urb)
{
    PXHCI_FDO Fdo = Slot->Fdo;
    ULONG Csz = Fdo->ContextSize;
    PUSB_CONFIGURATION_DESCRIPTOR Cfg = Urb->UrbSelectConfiguration.ConfigurationDescriptor;
    PUSBD_INTERFACE_INFORMATION Intf;
    PULONG Icc, Sc;
    XHCI_EP_INFO Infos[XHCI_MAX_ENDPOINTS];
    XHCI_TRB Trb;
    XHCI_CMD_RESULT Result;
    ULONG Remaining, MaxDci = 1, AddFlags, n, k;
    NTSTATUS Status;

    PAGED_CODE();

    if (!Cfg)
    {
        Urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
        if (Slot->ConfigValue)
            return XhciDeconfigure(Slot);
        return STATUS_SUCCESS;
    }

    if (Slot->ConfigValue)
        XhciDeconfigure(Slot);

    RtlZeroMemory(Slot->InputCtx.Va, Slot->InputCtx.Size);
    Icc = XHCI_CTX(Slot->InputCtx.Va, 0, Csz);
    Sc = XHCI_CTX(Slot->InputCtx.Va, 1, Csz);
    RtlCopyMemory(Sc, XHCI_CTX(Slot->DeviceCtx.Va, 0, Csz), Csz);

    AddFlags = XHCI_ADD_FLAG(0);
    Intf = &Urb->UrbSelectConfiguration.Interface;
    Remaining = Urb->UrbHeader.Length - FIELD_OFFSET(struct _URB_SELECT_CONFIGURATION, Interface);

    for (n = 0; n < Cfg->bNumInterfaces; n++)
    {
        PUSB_INTERFACE_DESCRIPTOR IntfDesc;
        ULONG Count, Capacity;

        if (Remaining < FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) ||
            Intf->Length < FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) ||
            Intf->Length > Remaining)
            break;

        IntfDesc = XhciFindInterface(Cfg, Intf->InterfaceNumber, Intf->AlternateSetting);
        if (!IntfDesc)
        {
            Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            Status = STATUS_INVALID_PARAMETER;
            goto Rollback;
        }

        Count = XhciParseEndpoints(Cfg, IntfDesc, Infos, XHCI_MAX_ENDPOINTS);
        Capacity = (Intf->Length - FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes)) /
                   sizeof(USBD_PIPE_INFORMATION);

        Intf->Class = IntfDesc->bInterfaceClass;
        Intf->SubClass = IntfDesc->bInterfaceSubClass;
        Intf->Protocol = IntfDesc->bInterfaceProtocol;
        Intf->InterfaceHandle = Slot;
        Intf->NumberOfPipes = min(Count, Capacity);

        for (k = 0; k < Count; k++)
        {
            PXHCI_EP_INFO Info = &Infos[k];
            ULONG Dci = XHCI_DCI_FROM_ADDRESS(Info->Address);
            ULONG Type = Info->Attributes & USB_ENDPOINT_TYPE_MASK;
            BOOLEAN In = !!(Info->Address & USB_ENDPOINT_DIRECTION_MASK);
            ULONG MaxPacket = Info->MaxPacketRaw & 0x7FF;
            ULONG Burst = Info->MaxBurst, Esit = 0, EpType;
            PXHCI_ENDPOINT Ep;
            PULONG E;

            if (k < Capacity)
            {
                Intf->Pipes[k].MaximumPacketSize = (USHORT)MaxPacket;
                Intf->Pipes[k].EndpointAddress = Info->Address;
                Intf->Pipes[k].Interval = Info->Interval;
                Intf->Pipes[k].PipeType = (USBD_PIPE_TYPE)Type;
                Intf->Pipes[k].PipeHandle = NULL;
                Intf->Pipes[k].MaximumTransferSize = XHCI_MAX_TRANSFER;
                Intf->Pipes[k].PipeFlags = 0;
            }

            if (Dci < 2 || Dci > XHCI_MAX_ENDPOINTS)
                continue;

            /* isochronous endpoints are not supported yet: the pipe stays without a handle */
            if (Type != USB_ENDPOINT_TYPE_BULK && Type != USB_ENDPOINT_TYPE_INTERRUPT)
            {
                DPRINT1("xHCI: slot %u: endpoint %02x (transfer type %lu) not supported\n",
                        Slot->SlotId, Info->Address, Type);
                continue;
            }

            Ep = &Slot->Ep[Dci - 1];
            if (Ep->Ring.Dma.Va)
                XhciEndpointFreeRing(Ep);

            Status = XhciRingInit(&Ep->Ring);
            if (!NT_SUCCESS(Status))
            {
                Urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
                goto Rollback;
            }

            Ep->Address = Info->Address;
            Ep->Type = (UCHAR)Type;
            Ep->Interval = Info->Interval;
            Ep->MaxPacket = (USHORT)MaxPacket;

            if (Slot->Speed == XHCI_SPEED_HIGH && Type == USB_ENDPOINT_TYPE_INTERRUPT)
                Burst = (Info->MaxPacketRaw >> 11) & 3;
            if (Slot->Speed < XHCI_SPEED_HIGH)
                Burst = 0;

            if (Type == USB_ENDPOINT_TYPE_INTERRUPT)
            {
                EpType = In ? XHCI_EP_TYPE_INT_IN : XHCI_EP_TYPE_INT_OUT;
                Esit = MaxPacket * (Burst + 1);
            }
            else
            {
                EpType = In ? XHCI_EP_TYPE_BULK_IN : XHCI_EP_TYPE_BULK_OUT;
            }

            E = XHCI_CTX(Slot->InputCtx.Va, 1 + Dci, Csz);
            E[0] = XHCI_EP0_INTERVAL(XhciIntervalExponent(Slot->Speed, Type, Info->Interval));
            E[1] = XHCI_EP1_CERR(3) | XHCI_EP1_TYPE(EpType) | XHCI_EP1_MAXBURST(Burst) |
                   XHCI_EP1_MAXPKT(MaxPacket);
            XhciSetTrDequeue(&E[2], &Ep->Ring);
            E[4] = XHCI_EP4_AVG_TRB_LEN(Esit ? Esit : 1024) | XHCI_EP4_MAX_ESIT_LO(Esit);

            AddFlags |= XHCI_ADD_FLAG(Dci);
            MaxDci = max(MaxDci, Dci);

            if (k < Capacity)
                Intf->Pipes[k].PipeHandle = Ep;
        }

        Remaining -= Intf->Length;
        Intf = (PUSBD_INTERFACE_INFORMATION)((PUCHAR)Intf + Intf->Length);
    }

    Icc[XHCI_ICC_ADD] = AddFlags;
    Icc[XHCI_ICC_DROP] = 0;
    Sc[0] = (Sc[0] & ~XHCI_SLOT0_ENTRIES_MASK) |
            XHCI_SLOT0_ENTRIES(max(MaxDci, XHCI_SLOT0_GET_ENTRIES(Sc[0])));

    RtlZeroMemory(&Trb, sizeof(Trb));
    Trb.Parameter = Slot->InputCtx.Pa.QuadPart;
    Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_CONFIGURE_ENDPOINT) | XHCI_TRB_SLOT(Slot->SlotId);

    Status = XhciCommand(Fdo, &Trb, &Result);
    if (!NT_SUCCESS(Status) || Result.Code != XHCI_CC_SUCCESS)
    {
        DPRINT1("xHCI: slot %u: configure endpoint failed (%lx, code %lu)\n",
                Slot->SlotId, Status, Result.Code);
        Urb->UrbHeader.Status = (Result.Code == XHCI_CC_BANDWIDTH_ERROR) ? USBD_STATUS_NO_BANDWIDTH
                                                                         : USBD_STATUS_REQUEST_FAILED;
        Status = NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status;
        goto Rollback;
    }

    for (k = 2; k <= XHCI_MAX_ENDPOINTS; k++)
    {
        if (AddFlags & XHCI_ADD_FLAG(k))
            Slot->Ep[k - 1].Active = TRUE;
    }

    Status = XhciControlSync(Slot, 0x00, USB_REQUEST_SET_CONFIGURATION,
                             Cfg->bConfigurationValue, 0, 0, NULL, NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("xHCI: slot %u: SET_CONFIGURATION failed (%lx)\n", Slot->SlotId, Status);
        XhciDeconfigure(Slot);
        Urb->UrbHeader.Status = USBD_STATUS_REQUEST_FAILED;
        return Status;
    }

    Slot->ConfigValue = Cfg->bConfigurationValue;
    Urb->UrbSelectConfiguration.ConfigurationHandle = Slot;
    Urb->UrbHeader.Status = USBD_STATUS_SUCCESS;

    DPRINT1("xHCI: slot %u: configuration %u selected\n", Slot->SlotId, Slot->ConfigValue);
    return STATUS_SUCCESS;

Rollback:
    for (k = 1; k < XHCI_MAX_ENDPOINTS; k++)
    {
        if (!Slot->Ep[k].Active)
            XhciEndpointFreeRing(&Slot->Ep[k]);
    }
    return Status;
}

/*
 * Re-selecting the setting that SET_CONFIGURATION already programmed only has
 * to report its pipes. Moving to another alternate setting needs a Configure
 * Endpoint round trip, which is not implemented.
 */
NTSTATUS
XhciSlotSelectInterface(
    _In_ PXHCI_SLOT Slot,
    _Inout_ PURB Urb)
{
    PUSBD_INTERFACE_INFORMATION Intf = &Urb->UrbSelectInterface.Interface;
    ULONG Available = Urb->UrbHeader.Length - FIELD_OFFSET(struct _URB_SELECT_INTERFACE, Interface);
    PUSB_INTERFACE_DESCRIPTOR IntfDesc = NULL;
    XHCI_EP_INFO Infos[XHCI_MAX_ENDPOINTS];
    ULONG Count, k;

    if (Slot->ConfigValue && Slot->Config &&
        Available >= FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) &&
        Intf->Length >= FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes) &&
        Intf->Length <= Available)
    {
        IntfDesc = XhciFindInterface(Slot->Config, Intf->InterfaceNumber, Intf->AlternateSetting);
    }

    if (!IntfDesc)
    {
        Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
        return STATUS_INVALID_PARAMETER;
    }

    Count = XhciParseEndpoints(Slot->Config, IntfDesc, Infos, XHCI_MAX_ENDPOINTS);
    if (Count > (Intf->Length - FIELD_OFFSET(USBD_INTERFACE_INFORMATION, Pipes)) / sizeof(USBD_PIPE_INFORMATION))
    {
        Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
        return STATUS_INVALID_PARAMETER;
    }

    for (k = 0; k < Count; k++)
    {
        ULONG Dci = XHCI_DCI_FROM_ADDRESS(Infos[k].Address);
        PXHCI_ENDPOINT Ep = (Dci >= 2 && Dci <= XHCI_MAX_ENDPOINTS) ? &Slot->Ep[Dci - 1] : NULL;

        if (!Ep || !Ep->Active || Ep->Address != Infos[k].Address)
        {
            DPRINT1("xHCI: slot %u: interface %u alternate setting %u needs reconfiguration\n",
                    Slot->SlotId, Intf->InterfaceNumber, Intf->AlternateSetting);
            Urb->UrbHeader.Status = USBD_STATUS_NOT_SUPPORTED;
            return STATUS_NOT_IMPLEMENTED;
        }

        Intf->Pipes[k].MaximumPacketSize = Ep->MaxPacket;
        Intf->Pipes[k].EndpointAddress = Ep->Address;
        Intf->Pipes[k].Interval = Ep->Interval;
        Intf->Pipes[k].PipeType = (USBD_PIPE_TYPE)Ep->Type;
        Intf->Pipes[k].PipeHandle = Ep;
        Intf->Pipes[k].MaximumTransferSize = XHCI_MAX_TRANSFER;
        Intf->Pipes[k].PipeFlags = 0;
    }

    Intf->Class = IntfDesc->bInterfaceClass;
    Intf->SubClass = IntfDesc->bInterfaceSubClass;
    Intf->Protocol = IntfDesc->bInterfaceProtocol;
    Intf->InterfaceHandle = Slot;
    Intf->NumberOfPipes = Count;

    Urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    return STATUS_SUCCESS;
}
