/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     URB dispatching for child devices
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


/* Request type bits */
#define XHCI_REQ_STANDARD       0x00
#define XHCI_REQ_CLASS          0x20
#define XHCI_REQ_VENDOR         0x40
#define XHCI_REQ_DEVICE_TO_HOST 0x80

typedef struct _XHCI_URB_REQUEST_MAP
{
    USHORT Function;
    UCHAR Type;         /* standard / class / vendor */
    UCHAR Recipient;    /* device, interface, endpoint, other */
} XHCI_URB_REQUEST_MAP;

static const XHCI_URB_REQUEST_MAP XhciVendorClassMap[] =
{
    { URB_FUNCTION_VENDOR_DEVICE,       XHCI_REQ_VENDOR, 0 },
    { URB_FUNCTION_VENDOR_INTERFACE,    XHCI_REQ_VENDOR, 1 },
    { URB_FUNCTION_VENDOR_ENDPOINT,     XHCI_REQ_VENDOR, 2 },
    { URB_FUNCTION_VENDOR_OTHER,        XHCI_REQ_VENDOR, 3 },
    { URB_FUNCTION_CLASS_DEVICE,        XHCI_REQ_CLASS,  0 },
    { URB_FUNCTION_CLASS_INTERFACE,     XHCI_REQ_CLASS,  1 },
    { URB_FUNCTION_CLASS_ENDPOINT,      XHCI_REQ_CLASS,  2 },
    { URB_FUNCTION_CLASS_OTHER,         XHCI_REQ_CLASS,  3 },
};

static const XHCI_URB_REQUEST_MAP XhciStatusMap[] =
{
    { URB_FUNCTION_GET_STATUS_FROM_DEVICE,      XHCI_REQ_STANDARD, 0 },
    { URB_FUNCTION_GET_STATUS_FROM_INTERFACE,   XHCI_REQ_STANDARD, 1 },
    { URB_FUNCTION_GET_STATUS_FROM_ENDPOINT,    XHCI_REQ_STANDARD, 2 },
    { URB_FUNCTION_GET_STATUS_FROM_OTHER,       XHCI_REQ_STANDARD, 3 },
};

static const XHCI_URB_REQUEST_MAP XhciSetFeatureMap[] =
{
    { URB_FUNCTION_SET_FEATURE_TO_DEVICE,       XHCI_REQ_STANDARD, 0 },
    { URB_FUNCTION_SET_FEATURE_TO_INTERFACE,    XHCI_REQ_STANDARD, 1 },
    { URB_FUNCTION_SET_FEATURE_TO_ENDPOINT,     XHCI_REQ_STANDARD, 2 },
    { URB_FUNCTION_SET_FEATURE_TO_OTHER,        XHCI_REQ_STANDARD, 3 },
};

static const XHCI_URB_REQUEST_MAP XhciClearFeatureMap[] =
{
    { URB_FUNCTION_CLEAR_FEATURE_TO_DEVICE,     XHCI_REQ_STANDARD, 0 },
    { URB_FUNCTION_CLEAR_FEATURE_TO_INTERFACE,  XHCI_REQ_STANDARD, 1 },
    { URB_FUNCTION_CLEAR_FEATURE_TO_ENDPOINT,   XHCI_REQ_STANDARD, 2 },
    { URB_FUNCTION_CLEAR_FEATURE_TO_OTHER,      XHCI_REQ_STANDARD, 3 },
};

static
const XHCI_URB_REQUEST_MAP *
XhciLookupMap(
    _In_reads_(Count) const XHCI_URB_REQUEST_MAP *Map,
    _In_ ULONG Count,
    _In_ USHORT Function)
{
    ULONG i;

    for (i = 0; i < Count; i++)
    {
        if (Map[i].Function == Function)
            return &Map[i];
    }

    return NULL;
}

#define XHCI_LOOKUP(map, func)  XhciLookupMap((map), RTL_NUMBER_OF(map), (func))

static
PVOID
XhciUrbBuffer(
    _In_opt_ PVOID Buffer,
    _In_opt_ PMDL Mdl)
{
    if (Buffer)
        return Buffer;
    if (Mdl)
        return MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
    return NULL;
}

static
PXHCI_ENDPOINT
XhciValidatePipe(
    _In_ PXHCI_SLOT Slot,
    _In_opt_ PVOID PipeHandle)
{
    PUCHAR Base = (PUCHAR)&Slot->Ep[0];
    PUCHAR Pipe = PipeHandle;

    if (!Pipe)
        return &Slot->Ep[0];    /* the default pipe */

    if (Pipe < Base || Pipe >= Base + sizeof(Slot->Ep) ||
        ((Pipe - Base) % sizeof(XHCI_ENDPOINT)) != 0)
        return NULL;

    return ((PXHCI_ENDPOINT)Pipe)->Active ? (PXHCI_ENDPOINT)Pipe : NULL;
}

/* Control transfer on the default pipe, completed through the IRP */
static
NTSTATUS
XhciUrbControl(
    _In_ PXHCI_SLOT Slot,
    _In_ PIRP Irp,
    _Inout_ PURB Urb,
    _In_ UCHAR RequestType,
    _In_ UCHAR Request,
    _In_ USHORT Value,
    _In_ USHORT Index,
    _In_ ULONG Length,
    _In_opt_ PVOID Buffer,
    _In_opt_ PMDL Mdl,
    _In_ PULONG UrbLength)
{
    PXHCI_TRANSFER Tr;
    PVOID Va = NULL;
    NTSTATUS Status;

    if (Length > 0xFFFF)
    {
        Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
        return STATUS_INVALID_PARAMETER;
    }

    if (Length)
    {
        Va = XhciUrbBuffer(Buffer, Mdl);
        if (!Va)
        {
            Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }
    }

    Tr = XhciTransferAlloc(&Slot->Ep[0]);
    if (!Tr)
    {
        Urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Tr->IsControl = TRUE;
    Tr->Urb = Urb;
    Tr->UrbLength = UrbLength;
    Tr->Setup[0] = RequestType;
    Tr->Setup[1] = Request;
    Tr->Setup[2] = (UCHAR)(Value & 0xFF);
    Tr->Setup[3] = (UCHAR)(Value >> 8);
    Tr->Setup[4] = (UCHAR)(Index & 0xFF);
    Tr->Setup[5] = (UCHAR)(Index >> 8);
    Tr->Setup[6] = (UCHAR)(Length & 0xFF);
    Tr->Setup[7] = (UCHAR)(Length >> 8);

    Status = XhciTransferSetupBuffer(Tr, Va, Length, !!(RequestType & XHCI_REQ_DEVICE_TO_HOST));
    if (!NT_SUCCESS(Status))
    {
        XhciTransferFree(Tr);
        Urb->UrbHeader.Status = (Status == STATUS_INVALID_PARAMETER) ? USBD_STATUS_INVALID_PARAMETER
                                                                      : USBD_STATUS_INSUFFICIENT_RESOURCES;
        return Status;
    }

    return XhciTransferStartIrp(Tr, Irp);
}

static
NTSTATUS
XhciUrbGetDescriptor(
    _In_ PXHCI_SLOT Slot,
    _In_ PIRP Irp,
    _Inout_ PURB Urb,
    _In_ UCHAR RequestType)
{
    struct _URB_CONTROL_DESCRIPTOR_REQUEST *Req = &Urb->UrbControlDescriptorRequest;
    PVOID Va;
    ULONG Size = 0, Len;
    PVOID Source = NULL;

    /* the device and the first configuration descriptor were read during enumeration */
    if (RequestType == (XHCI_REQ_DEVICE_TO_HOST | 0) && Req->Index == 0)
    {
        if (Req->DescriptorType == USB_DEVICE_DESCRIPTOR_TYPE)
        {
            Source = &Slot->DevDesc;
            Size = sizeof(Slot->DevDesc);
        }
        else if (Req->DescriptorType == USB_CONFIGURATION_DESCRIPTOR_TYPE && Slot->Config)
        {
            Source = Slot->Config;
            Size = Slot->Config->wTotalLength;
        }
    }

    if (Source)
    {
        Va = XhciUrbBuffer(Req->TransferBuffer, Req->TransferBufferMDL);
        if (!Va && Req->TransferBufferLength)
        {
            Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }

        Len = min(Req->TransferBufferLength, Size);
        if (Len)
            RtlCopyMemory(Va, Source, Len);
        Req->TransferBufferLength = Len;
        Urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }

    return XhciUrbControl(Slot, Irp, Urb, RequestType, USB_REQUEST_GET_DESCRIPTOR,
                          (USHORT)((Req->DescriptorType << 8) | Req->Index), Req->LanguageId,
                          Req->TransferBufferLength, Req->TransferBuffer, Req->TransferBufferMDL,
                          &Req->TransferBufferLength);
}

static
NTSTATUS
XhciUrbBulkOrInterrupt(
    _In_ PXHCI_SLOT Slot,
    _In_ PIRP Irp,
    _Inout_ PURB Urb)
{
    struct _URB_BULK_OR_INTERRUPT_TRANSFER *Req = &Urb->UrbBulkOrInterruptTransfer;
    PXHCI_ENDPOINT Ep = XhciValidatePipe(Slot, Req->PipeHandle);
    PXHCI_TRANSFER Tr;
    PVOID Va = NULL;
    NTSTATUS Status;

    if (!Ep || Ep == &Slot->Ep[0])
    {
        Urb->UrbHeader.Status = USBD_STATUS_INVALID_PIPE_HANDLE;
        return STATUS_INVALID_PARAMETER;
    }

    if (Req->TransferBufferLength > XHCI_MAX_TRANSFER)
    {
        /* TODO: split big requests into several TDs; class drivers honour MaximumTransferSize */
        Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
        return STATUS_INVALID_PARAMETER;
    }

    if (Req->TransferBufferLength)
    {
        Va = XhciUrbBuffer(Req->TransferBuffer, Req->TransferBufferMDL);
        if (!Va)
        {
            Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
            return STATUS_INVALID_PARAMETER;
        }
    }

    Tr = XhciTransferAlloc(Ep);
    if (!Tr)
    {
        Urb->UrbHeader.Status = USBD_STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Tr->Urb = Urb;
    Tr->UrbLength = &Req->TransferBufferLength;

    /* the endpoint address decides the direction, not the caller's flags */
    Status = XhciTransferSetupBuffer(Tr, Va, Req->TransferBufferLength, !!(Ep->Address & 0x80));
    if (!NT_SUCCESS(Status))
    {
        XhciTransferFree(Tr);
        Urb->UrbHeader.Status = (Status == STATUS_INVALID_PARAMETER) ? USBD_STATUS_INVALID_PARAMETER
                                                                      : USBD_STATUS_INSUFFICIENT_RESOURCES;
        return Status;
    }

    return XhciTransferStartIrp(Tr, Irp);
}

static
NTSTATUS
XhciUrbPipeRequest(
    _In_ PXHCI_SLOT Slot,
    _Inout_ PURB Urb)
{
    PXHCI_ENDPOINT Ep = XhciValidatePipe(Slot, Urb->UrbPipeRequest.PipeHandle);

    if (!Ep)
    {
        Urb->UrbHeader.Status = USBD_STATUS_INVALID_PIPE_HANDLE;
        return STATUS_INVALID_PARAMETER;
    }

    if (KeGetCurrentIrql() == PASSIVE_LEVEL)
    {
        XhciEndpointFlush(Ep, USBD_STATUS_CANCELED);
    }
    else
    {
        Ep->FlushRequested = TRUE;
        XhciRequestWork(Slot->Fdo);
    }

    Urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
    return STATUS_SUCCESS;
}

/*
 * Handles IOCTL_INTERNAL_USB_SUBMIT_URB for a child device. Returns
 * STATUS_PENDING when the IRP was queued, anything else means "complete it".
 */
NTSTATUS
XhciSubmitUrb(
    _In_ PXHCI_PDO Pdo,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PURB Urb = IoStack->Parameters.Others.Argument1;
    PXHCI_SLOT Slot = Pdo->Slot;
    const XHCI_URB_REQUEST_MAP *Map;

    if (!Urb)
        return STATUS_INVALID_PARAMETER;

    if (!Pdo->Present || !Slot || Slot->Dead)
    {
        Urb->UrbHeader.Status = USBD_STATUS_DEVICE_GONE;
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    switch (Urb->UrbHeader.Function)
    {
        case URB_FUNCTION_SELECT_CONFIGURATION:
            if (KeGetCurrentIrql() != PASSIVE_LEVEL)
            {
                Urb->UrbHeader.Status = USBD_STATUS_INVALID_PARAMETER;
                return STATUS_INVALID_DEVICE_REQUEST;
            }
            return XhciSlotSelectConfiguration(Slot, Urb);

        case URB_FUNCTION_SELECT_INTERFACE:
            return XhciSlotSelectInterface(Slot, Urb);

        case URB_FUNCTION_GET_DESCRIPTOR_FROM_DEVICE:
            return XhciUrbGetDescriptor(Slot, Irp, Urb, XHCI_REQ_DEVICE_TO_HOST | 0);
        case URB_FUNCTION_GET_DESCRIPTOR_FROM_INTERFACE:
            return XhciUrbGetDescriptor(Slot, Irp, Urb, XHCI_REQ_DEVICE_TO_HOST | 1);
        case URB_FUNCTION_GET_DESCRIPTOR_FROM_ENDPOINT:
            return XhciUrbGetDescriptor(Slot, Irp, Urb, XHCI_REQ_DEVICE_TO_HOST | 2);

        case URB_FUNCTION_CONTROL_TRANSFER:
        {
            struct _URB_CONTROL_TRANSFER *Req = &Urb->UrbControlTransfer;

            return XhciUrbControl(Slot, Irp, Urb, Req->SetupPacket[0], Req->SetupPacket[1],
                                  (USHORT)(Req->SetupPacket[2] | (Req->SetupPacket[3] << 8)),
                                  (USHORT)(Req->SetupPacket[4] | (Req->SetupPacket[5] << 8)),
                                  Req->TransferBufferLength, Req->TransferBuffer,
                                  Req->TransferBufferMDL, &Req->TransferBufferLength);
        }

        case URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER:
            return XhciUrbBulkOrInterrupt(Slot, Irp, Urb);

        case URB_FUNCTION_ABORT_PIPE:
        case URB_FUNCTION_RESET_PIPE:
            return XhciUrbPipeRequest(Slot, Urb);

        case URB_FUNCTION_GET_CURRENT_FRAME_NUMBER:
            Urb->UrbGetCurrentFrameNumber.FrameNumber =
                XHCI_RT_RD32(Pdo->Fdo, XHCI_RT_MFINDEX) >> 3;
            Urb->UrbHeader.Status = USBD_STATUS_SUCCESS;
            return STATUS_SUCCESS;

        case URB_FUNCTION_ISOCH_TRANSFER:
            Urb->UrbHeader.Status = USBD_STATUS_NOT_SUPPORTED;
            return STATUS_NOT_SUPPORTED;

        default:
            break;
    }

    Map = XHCI_LOOKUP(XhciVendorClassMap, Urb->UrbHeader.Function);
    if (Map)
    {
        struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST *Req = &Urb->UrbControlVendorClassRequest;
        UCHAR Type = Map->Type | Map->Recipient |
                     ((Req->TransferFlags & USBD_TRANSFER_DIRECTION_IN) ? XHCI_REQ_DEVICE_TO_HOST : 0);

        return XhciUrbControl(Slot, Irp, Urb, Type, Req->Request, Req->Value, Req->Index,
                              Req->TransferBufferLength, Req->TransferBuffer,
                              Req->TransferBufferMDL, &Req->TransferBufferLength);
    }

    Map = XHCI_LOOKUP(XhciStatusMap, Urb->UrbHeader.Function);
    if (Map)
    {
        struct _URB_CONTROL_GET_STATUS_REQUEST *Req = &Urb->UrbControlGetStatusRequest;

        return XhciUrbControl(Slot, Irp, Urb, XHCI_REQ_DEVICE_TO_HOST | Map->Recipient,
                              USB_REQUEST_GET_STATUS, 0, Req->Index, Req->TransferBufferLength,
                              Req->TransferBuffer, Req->TransferBufferMDL, &Req->TransferBufferLength);
    }

    Map = XHCI_LOOKUP(XhciSetFeatureMap, Urb->UrbHeader.Function);
    if (!Map)
        Map = XHCI_LOOKUP(XhciClearFeatureMap, Urb->UrbHeader.Function);
    if (Map)
    {
        struct _URB_CONTROL_FEATURE_REQUEST *Req = &Urb->UrbControlFeatureRequest;
        BOOLEAN Set = (Map >= XhciSetFeatureMap && Map < XhciSetFeatureMap + RTL_NUMBER_OF(XhciSetFeatureMap));

        return XhciUrbControl(Slot, Irp, Urb, Map->Recipient,
                              Set ? USB_REQUEST_SET_FEATURE : USB_REQUEST_CLEAR_FEATURE,
                              Req->FeatureSelector, Req->Index, 0, NULL, NULL, NULL);
    }

    DPRINT1("xHCI: unsupported URB function %x\n", Urb->UrbHeader.Function);
    Urb->UrbHeader.Status = USBD_STATUS_INVALID_URB_FUNCTION;
    return STATUS_INVALID_PARAMETER;
}
