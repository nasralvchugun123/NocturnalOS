/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Root hub ports: connect/disconnect handling and enumeration
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_PORT
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


#define XHCI_PORT_RESET_TIMEOUT_MS      500
#define XHCI_PORT_RESET_RECOVERY_MS     20
#define XHCI_SS_LINKUP_TIMEOUT_MS       1000
#define XHCI_ENUM_ATTEMPTS              3
#define XHCI_ENUM_RETRY_DELAY_MS        200

static
VOID
XhciPortWrite(
    _In_ PXHCI_FDO Fdo,
    _In_ ULONG Port,
    _In_ ULONG Sc,
    _In_ ULONG SetBits)
{
    XHCI_PORTSC_WR(Fdo, Port, (Sc & XHCI_PORTSC_PRESERVE_MASK) | SetBits);
}

/* Reset (hot, or warm for SuperSpeed) and wait for the reset change bit */
static
BOOLEAN
XhciPortDoReset(
    _In_ PXHCI_FDO Fdo,
    _In_ ULONG N,
    _In_ BOOLEAN Warm)
{
    ULONG Sc, i;
    ULONG Done = Warm ? XHCI_PORTSC_WRC : XHCI_PORTSC_PRC;

    Sc = XHCI_PORTSC_RD(Fdo, N);
    XhciEnumStage(Fdo, N, Warm ? "warm reset: write WPR" : "hot reset: write PR", Sc);
    XhciPortWrite(Fdo, N, Sc, Warm ? XHCI_PORTSC_WPR : XHCI_PORTSC_PR);

    for (i = 0; i < XHCI_PORT_RESET_TIMEOUT_MS; i++)
    {
        Sc = XHCI_PORTSC_RD(Fdo, N);
        if (Sc == 0xFFFFFFFF)
            break;
        if (Sc & Done)
            break;
        XhciDelayMs(1);
    }

    XhciEnumStage(Fdo, N, (Sc != 0xFFFFFFFF && (Sc & Done)) ? "reset complete" : "reset NOT complete", Sc);
    if (Sc == 0xFFFFFFFF)
        return FALSE;

    /* acknowledge both reset change bits */
    XhciPortWrite(Fdo, N, Sc, XHCI_PORTSC_PRC | XHCI_PORTSC_WRC);

    return !!(Sc & Done);
}

static
NTSTATUS
XhciPortReset(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_PORT Port,
    _In_ BOOLEAN Retry,
    _Out_ PULONG Speed)
{
    ULONG N = Port->Number;
    ULONG Sc, i;

    Sc = XHCI_PORTSC_RD(Fdo, N);
    XhciEnumStage(Fdo, N, "port reset: begin", Sc);
    if (Sc == 0xFFFFFFFF)
        return STATUS_DEVICE_REMOVED;

    if (!(Sc & XHCI_PORTSC_PP))
    {
        XhciEnumStage(Fdo, N, "port reset: powering the port", Sc);
        XhciPortWrite(Fdo, N, Sc, XHCI_PORTSC_PP);
        XhciDelayMs(50);
        Sc = XHCI_PORTSC_RD(Fdo, N);
    }

    if (!(Sc & XHCI_PORTSC_CCS))
        return STATUS_NO_SUCH_DEVICE;

    if (Port->Protocol == 3)
    {
        XhciEnumStage(Fdo, N, "port reset: SuperSpeed, waiting for U0", Sc);
        if (Retry)
            XhciPortDoReset(Fdo, N, TRUE);

        /* SuperSpeed: the link trains by itself, we only wait for U0 */
        for (i = 0; i < XHCI_SS_LINKUP_TIMEOUT_MS / 10; i++)
        {
            ULONG Pls;

            Sc = XHCI_PORTSC_RD(Fdo, N);
            if (!(Sc & XHCI_PORTSC_CCS))
                return STATUS_NO_SUCH_DEVICE;

            Pls = XHCI_PORTSC_GET_PLS(Sc);
            if ((Sc & XHCI_PORTSC_PED) && Pls == XHCI_PLS_U0)
                break;

            if (Pls == XHCI_PLS_INACTIVE || Pls == XHCI_PLS_COMPLIANCE)
                XhciPortDoReset(Fdo, N, TRUE);  /* warm reset */

            XhciDelayMs(10);
        }

        Sc = XHCI_PORTSC_RD(Fdo, N);
        if (!(Sc & XHCI_PORTSC_PED))
        {
            /* last resort: a hot reset */
            XhciPortDoReset(Fdo, N, FALSE);
        }
    }
    else
    {
        if (!XhciPortDoReset(Fdo, N, FALSE))
        {
            DPRINT1("xHCI: port %lu reset timed out\n", N);
            return STATUS_IO_TIMEOUT;
        }
    }

    XhciEnumStage(Fdo, N, "port reset: recovery delay", XHCI_PORT_RESET_RECOVERY_MS);
    XhciDelayMs(XHCI_PORT_RESET_RECOVERY_MS);

    Sc = XHCI_PORTSC_RD(Fdo, N);
    XhciEnumStage(Fdo, N, "port reset: after recovery", Sc);
    if (Sc == 0xFFFFFFFF)
        return STATUS_DEVICE_REMOVED;
    if (!(Sc & XHCI_PORTSC_CCS))
        return STATUS_NO_SUCH_DEVICE;
    if (!(Sc & XHCI_PORTSC_PED))
    {
        DPRINT1("xHCI: port %lu is not enabled after reset (PORTSC %08lx)\n", N, Sc);
        return STATUS_DEVICE_NOT_READY;
    }

    *Speed = XHCI_PORTSC_GET_SPEED(Sc);
    XhciEnumStage(Fdo, N, "port reset: enabled, speed", *Speed);
    if (!*Speed)
        return STATUS_DEVICE_NOT_READY;

    return STATUS_SUCCESS;
}

static
VOID
XhciHandlePort(
    _In_ PXHCI_FDO Fdo,
    _In_ ULONG N)
{
    PXHCI_PORT Port = &Fdo->Ports[N - 1];
    ULONG Sc, Speed = 0;
    BOOLEAN Connected, ConnectChange, Invalidate = FALSE;
    PXHCI_SLOT Slot = NULL;
    NTSTATUS Status = STATUS_NO_SUCH_DEVICE;
    ULONG Attempt;

    Sc = XHCI_PORTSC_RD(Fdo, N);
    if (Sc == 0xFFFFFFFF)
        return;

    if (Sc & XHCI_PORTSC_CHANGE_BITS)
        XhciPortWrite(Fdo, N, Sc, Sc & XHCI_PORTSC_CHANGE_BITS);

    Connected = !!(Sc & XHCI_PORTSC_CCS);
    ConnectChange = !!(Sc & XHCI_PORTSC_CSC);

    if (ConnectChange)
        Port->Failed = FALSE;

    /* gone, or gone and back again between two looks */
    if (Port->Slot && (!Connected || ConnectChange))
    {
        DPRINT1("xHCI: port %lu: device removed\n", N);
        XhciEnumStage(Fdo, N, "device removed, destroying slot", Port->Slot->SlotId);
        XhciSlotDestroy(Port->Slot);
        Port->Slot = NULL;
        Invalidate = TRUE;
    }

    if (!Connected)
    {
        Port->Failed = FALSE;
    }
    else if (!Port->Slot && !Port->Failed)
    {
        DPRINT1("xHCI: port %lu: device connected (USB%u port, PORTSC %08lx)\n",
                N, Port->Protocol, Sc);
        XhciEnumStage(Fdo, N, "device connected", Sc);

        /* Real devices do not always answer the first time around */
        for (Attempt = 0; Attempt < XHCI_ENUM_ATTEMPTS && Fdo->Started && !Fdo->Removed; Attempt++)
        {
            if (Attempt)
            {
                DPRINT1("xHCI: port %lu: retrying after %lx\n", N, Status);
                XhciEnumStage(Fdo, N, "retry delay", XHCI_ENUM_RETRY_DELAY_MS);
                XhciDelayMs(XHCI_ENUM_RETRY_DELAY_MS);
            }

            XhciEnumStage(Fdo, N, "enumeration attempt", Attempt);
            Status = XhciPortReset(Fdo, Port, Attempt != 0, &Speed);
            XhciEnumStage(Fdo, N, "port reset returned", Status);
            if (NT_SUCCESS(Status))
            {
                Status = XhciSlotCreate(Fdo, Port, Speed, &Slot);
                XhciEnumStage(Fdo, N, "slot create returned", Status);
            }

            if (NT_SUCCESS(Status) || Status == STATUS_NO_SUCH_DEVICE || Status == STATUS_DEVICE_REMOVED)
                break;
        }

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("xHCI: port %lu: enumeration failed (%lx)\n", N, Status);
            Port->Failed = TRUE;
        }
        else
        {
            if (Slot->DevDesc.bDeviceClass == USB_DEVICE_CLASS_HUB)
            {
                DPRINT1("xHCI: port %lu: external hubs are not supported yet\n", N);
            }
            else
            {
                XhciEnumStage(Fdo, N, "creating child PDO", Slot->SlotId);
                Status = XhciCreateChildPdo(Fdo, Slot);
                if (!NT_SUCCESS(Status))
                    DPRINT1("xHCI: port %lu: cannot create a device object (%lx)\n", N, Status);
            }

            Invalidate = TRUE;
        }
    }

    if (Invalidate)
    {
        XhciEnumStage(Fdo, N, "invalidating bus relations", 0);
        IoInvalidateDeviceRelations(Fdo->PhysicalDevice, BusRelations);
    }

    XhciEnumStage(Fdo, N, "port handled", Port->Slot ? Port->Slot->SlotId : 0);
}

VOID
XhciScanPorts(
    _In_ PXHCI_FDO Fdo)
{
    ULONG n;

    for (n = 1; n <= Fdo->MaxPorts; n++)
    {
        if (!Fdo->Started || Fdo->Removed)
            return;
        XhciHandlePort(Fdo, n);
    }
}

static
VOID
NTAPI
XhciWorkRoutine(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_opt_ PVOID Context)
{
    PXHCI_FDO Fdo = Context;
    KPRIORITY OldPriority;

    UNREFERENCED_PARAMETER(DeviceObject);

    /* At boot the init thread runs at HIGH_PRIORITY and plain delayed workers
     * can starve behind anything busy: enumerate at real-time priority and
     * give the shared worker thread its priority back afterwards */
    Fdo->WorkThread = KeGetCurrentThread();
    OldPriority = KeSetPriorityThread(Fdo->WorkThread, LOW_REALTIME_PRIORITY);
    XhciEnumStage(Fdo, 0, "worker: begin", (ULONG)OldPriority);

    while (InterlockedExchange(&Fdo->WorkRequested, 0))
    {
        if (!Fdo->Started || Fdo->Removed)
            break;

        XhciEnumStage(Fdo, 0, "worker: flush requested endpoints", 0);
        XhciFlushRequestedEndpoints(Fdo);
        XhciEnumStage(Fdo, 0, "worker: scan ports", Fdo->MaxPorts);
        XhciScanPorts(Fdo);
    }

    XhciEnumStage(Fdo, 0, "worker: idle", 0);
    Fdo->EnumStage = NULL;
    KeSetPriorityThread(Fdo->WorkThread, OldPriority);
    Fdo->WorkThread = NULL;

    InterlockedExchange(&Fdo->WorkRunning, 0);

    /* a request that arrived while we were finishing up */
    if (Fdo->WorkRequested)
        XhciRequestWork(Fdo);

    IoReleaseRemoveLock(&Fdo->RemoveLock, Fdo->WorkItem);
}

VOID
XhciRequestWork(
    _In_ PXHCI_FDO Fdo)
{
    if (Fdo->Removed || !Fdo->WorkItem)
        return;

    InterlockedExchange(&Fdo->WorkRequested, 1);

    if (InterlockedCompareExchange(&Fdo->WorkRunning, 1, 0) == 0)
    {
        if (NT_SUCCESS(IoAcquireRemoveLock(&Fdo->RemoveLock, Fdo->WorkItem)))
            IoQueueWorkItem(Fdo->WorkItem, XhciWorkRoutine, DelayedWorkQueue, Fdo);
        else
            InterlockedExchange(&Fdo->WorkRunning, 0);
    }
}
