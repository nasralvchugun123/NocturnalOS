/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Interrupt handling and event ring processing
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_EVENT
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


BOOLEAN
NTAPI
XhciIsr(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID Context)
{
    PXHCI_FDO Fdo = Context;
    ULONG Sts;

    UNREFERENCED_PARAMETER(Interrupt);

    InterlockedIncrement(&Fdo->IsrCount);

    if (!Fdo->EventsActive || !Fdo->OpBase)
    {
        InterlockedIncrement(&Fdo->IsrForeign);
        return FALSE;
    }

    Sts = XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS);
    if (Sts == 0xFFFFFFFF || !(Sts & (XHCI_STS_EINT | XHCI_STS_HSE)))
    {
        InterlockedIncrement(&Fdo->IsrForeign);
        return FALSE;
    }

    /* acknowledge: USBSTS.EINT first, then the interrupter's pending bit */
    XHCI_OP_WR32(Fdo, XHCI_OP_USBSTS, Sts & XHCI_STS_RW1C_MASK);
    XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_IMAN, XHCI_IMAN_IP | XHCI_IMAN_IE);

    KeInsertQueueDpc(&Fdo->IntDpc, NULL, NULL);
    return TRUE;
}

VOID
NTAPI
XhciIntDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Arg1,
    _In_opt_ PVOID Arg2)
{
    PXHCI_FDO Fdo = Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    InterlockedIncrement(&Fdo->DpcActive);
    InterlockedIncrement(&Fdo->IntDpcCount);
    if (Fdo->EventsActive)
        XhciProcessEvents(Fdo);
    InterlockedDecrement(&Fdo->DpcActive);
}

VOID
NTAPI
XhciPollDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Arg1,
    _In_opt_ PVOID Arg2)
{
    PXHCI_FDO Fdo = Context;
    ULONG Sts;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    InterlockedIncrement(&Fdo->DpcActive);
    if (Fdo->EventsActive && Fdo->OpBase)
    {
        Sts = XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS);
        if (Sts != 0xFFFFFFFF)
        {
            if (Sts & XHCI_STS_RW1C_MASK)
                XHCI_OP_WR32(Fdo, XHCI_OP_USBSTS, Sts & XHCI_STS_RW1C_MASK);
            XhciProcessEvents(Fdo);

            /* The timer tick is far too coarse for mass storage, so watch the transfer closely */
            if (InterlockedDecrement(&Fdo->FastPollBudget) >= 0)
            {
                KeStallExecutionProcessor(XHCI_FAST_POLL_STALL_US);
                KeInsertQueueDpc(&Fdo->PollDpc, NULL, NULL);
            }
            else
            {
                InterlockedExchange(&Fdo->FastPollBudget, 0);
            }
        }
    }
    InterlockedDecrement(&Fdo->DpcActive);
}

static
VOID
XhciHandleCommandCompletion(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_TRB Event)
{
    BOOLEAN Matched = FALSE;

    /* points at the next TRB on the ring, it completes nothing */
    if (XHCI_EVT_CC(Event->Status) == XHCI_CC_COMMAND_RING_STOPPED)
        return;

    KeAcquireSpinLockAtDpcLevel(&Fdo->CmdLock);
    if (Fdo->Cmd.Pending && Fdo->Cmd.TrbPa == Event->Parameter)
    {
        Fdo->Cmd.Result.Code = XHCI_EVT_CC(Event->Status);
        Fdo->Cmd.Result.Param = XHCI_EVT_RESIDUAL(Event->Status);
        Fdo->Cmd.Result.SlotId = XHCI_EVT_SLOT(Event->Control);
        Fdo->Cmd.Pending = FALSE;
        Matched = TRUE;
    }
    KeReleaseSpinLockFromDpcLevel(&Fdo->CmdLock);

    if (Matched)
        KeSetEvent(&Fdo->Cmd.Done, IO_NO_INCREMENT, FALSE);
    else
        DPRINT1("xHCI: stray command completion (TRB %I64x, code %lu)\n",
                Event->Parameter, XHCI_EVT_CC(Event->Status));
}

static
VOID
XhciHandleEvent(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_TRB Event,
    _Inout_ PLIST_ENTRY DoneList)
{
    switch (XHCI_TRB_GET_TYPE(Event->Control))
    {
        case XHCI_TRB_EV_CMD_COMPLETION:
            XhciHandleCommandCompletion(Fdo, Event);
            break;

        case XHCI_TRB_EV_TRANSFER:
            XhciHandleTransferEvent(Fdo, Event, DoneList);
            break;

        case XHCI_TRB_EV_PORT_STATUS:
            DPRINT("xHCI: port %lu status change\n", XHCI_EVT_PORT(Event->Parameter));
            XhciRequestWork(Fdo);
            break;

        case XHCI_TRB_EV_HOST_CONTROLLER:
            DPRINT1("xHCI: host controller event, code %lu\n", XHCI_EVT_CC(Event->Status));
            break;

        default:
            DPRINT("xHCI: unhandled event type %lu\n", XHCI_TRB_GET_TYPE(Event->Control));
            break;
    }
}

/*
 * Drains the event ring. Completed transfers are collected on a local list
 * and finished after the lock is dropped, because completing an IRP may run
 * arbitrary driver code that submits new transfers.
 */
VOID
XhciProcessEvents(
    _In_ PXHCI_FDO Fdo)
{
    PXHCI_EVENT_RING Er = &Fdo->EvtRing;
    LIST_ENTRY DoneList;

    InitializeListHead(&DoneList);

    KeAcquireSpinLockAtDpcLevel(&Fdo->EvtLock);

    for (;;)
    {
        for (;;)
        {
            volatile XHCI_TRB *Trb = &Er->Trbs[Er->Dequeue];
            XHCI_TRB Event;
            ULONG Control = Trb->Control;

            if ((Control & XHCI_TRB_CYCLE) != Er->Cycle)
                break;

            KeMemoryBarrier();

            Event.Parameter = Trb->Parameter;
            Event.Status = Trb->Status;
            Event.Control = Control;

            Er->Dequeue++;
            if (Er->Dequeue == Er->TrbCount)
            {
                Er->Dequeue = 0;
                Er->Cycle ^= 1;
            }

            InterlockedIncrement(&Fdo->EventCount);
            XhciHandleEvent(Fdo, &Event, &DoneList);
        }

        /* tell the controller how far we got and clear Event Handler Busy */
        XHCI_RT_WR64(Fdo, XHCI_IR0 + XHCI_IR_ERDP,
                     ((Er->TrbDma.Pa.QuadPart + (ULONGLONG)Er->Dequeue * sizeof(XHCI_TRB)) &
                      XHCI_ERDP_PTR_MASK) | XHCI_ERDP_EHB);

        /* an event may have slipped in while we were writing ERDP */
        if ((Er->Trbs[Er->Dequeue].Control & XHCI_TRB_CYCLE) != Er->Cycle)
            break;
    }

    KeReleaseSpinLockFromDpcLevel(&Fdo->EvtLock);

    while (!IsListEmpty(&DoneList))
    {
        PXHCI_TRANSFER Tr = CONTAINING_RECORD(RemoveHeadList(&DoneList), XHCI_TRANSFER, Link);
        XhciFinishTransfer(Tr);
    }
}

/* ---------------------------------------------------------------------- */
/* Polling the event ring from a thread                                   */
/* ---------------------------------------------------------------------- */

/*
 * Does what the ISR and its DPC would do. Returns TRUE when the interrupter
 * had an interrupt pending that nobody serviced yet: either the MSI is still
 * on its way, or it got lost. Callable at <= DISPATCH_LEVEL.
 */
BOOLEAN
XhciPumpEvents(
    _In_ PXHCI_FDO Fdo)
{
    PXHCI_EVENT_RING Er = &Fdo->EvtRing;
    BOOLEAN HadPending = FALSE;
    BOOLEAN HaveEvent;
    ULONG Iman, Sts;
    KIRQL OldIrql;

    if (!Fdo->EventsActive || !Fdo->OpBase || Fdo->Removed || !Er->Trbs)
        return FALSE;

    /* only a hint: the real check happens under EvtLock */
    HaveEvent = ((Er->Trbs[Er->Dequeue].Control & XHCI_TRB_CYCLE) == Er->Cycle);

    Iman = XHCI_RT_RD32(Fdo, XHCI_IR0 + XHCI_IR_IMAN);
    if (Iman != 0xFFFFFFFF && (Iman & XHCI_IMAN_IP))
    {
        HadPending = TRUE;

        /* clear what the ISR would have cleared, or no MSI ever comes again */
        Sts = XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS);
        if (Sts != 0xFFFFFFFF && (Sts & XHCI_STS_RW1C_MASK))
            XHCI_OP_WR32(Fdo, XHCI_OP_USBSTS, Sts & XHCI_STS_RW1C_MASK);
        XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_IMAN, XHCI_IMAN_IP | (Iman & XHCI_IMAN_IE));
    }

    if (!HaveEvent && !HadPending)
        return FALSE;

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    InterlockedIncrement(&Fdo->DpcActive);
    if (Fdo->EventsActive)
        XhciProcessEvents(Fdo);
    InterlockedDecrement(&Fdo->DpcActive);
    KeLowerIrql(OldIrql);

    return HadPending;
}

/*
 * Waits for an event signalled from the event ring. The first few
 * milliseconds are a busy poll of the ring, so enumeration works even when
 * neither the clock nor the interrupt is delivered. After that the wait is
 * cut into slices with a poll in between, which also recovers lost MSIs.
 */
NTSTATUS
XhciWaitEvent(
    _In_ PXHCI_FDO Fdo,
    _In_ PKEVENT Event,
    _In_ ULONG TimeoutMs)
{
    LARGE_INTEGER Slice;
    ULONG Waited = 0, i;

    if (!Fdo->PumpAllowed)
    {
        Slice.QuadPart = -(LONGLONG)TimeoutMs * 10000;
        return (KeWaitForSingleObject(Event, Executive, KernelMode, FALSE, &Slice) == STATUS_TIMEOUT)
               ? STATUS_TIMEOUT : STATUS_SUCCESS;
    }

    for (i = 0; i < XHCI_SPIN_WAIT_US / XHCI_SPIN_STEP_US; i++)
    {
        if (KeReadStateEvent(Event))
            return STATUS_SUCCESS;
        XhciPumpEvents(Fdo);
        if (KeReadStateEvent(Event))
            return STATUS_SUCCESS;
        KeStallExecutionProcessor(XHCI_SPIN_STEP_US);
    }

    Slice.QuadPart = -(LONGLONG)XHCI_WAIT_SLICE_MS * 10000;
    while (Waited < TimeoutMs)
    {
        if (KeWaitForSingleObject(Event, Executive, KernelMode, FALSE, &Slice) != STATUS_TIMEOUT)
            return STATUS_SUCCESS;

        Waited += XHCI_WAIT_SLICE_MS;

        if (XhciPumpEvents(Fdo) && KeReadStateEvent(Event))
        {
            /* the controller raised the interrupt long ago and nobody came */
            InterlockedIncrement(&Fdo->PumpRecovered);
            DPRINT1("xHCI: lost interrupt recovered by polling after %lu ms (IMAN.IP was set)\n", Waited);

            if (InterlockedIncrement(&Fdo->LostIrqCount) >= XHCI_LOST_IRQ_LIMIT &&
                !Fdo->PollMode && KeGetCurrentIrql() == PASSIVE_LEVEL)
            {
                DPRINT1("xHCI: interrupts are lost too often, switching to polling\n");
                XhciEnablePolling(Fdo);
            }
            return STATUS_SUCCESS;
        }

        if (KeReadStateEvent(Event))
            return STATUS_SUCCESS;
    }

    return STATUS_TIMEOUT;
}

/* ---------------------------------------------------------------------- */
/* Enumeration breadcrumbs and the watchdog                               */
/* ---------------------------------------------------------------------- */

VOID
XhciEnumStage(
    _In_ PXHCI_FDO Fdo,
    _In_ ULONG Port,
    _In_z_ PCSTR Stage,
    _In_ ULONG Arg)
{
    if (Port)
        Fdo->EnumStagePort = Port;
    Fdo->EnumStageArg = Arg;
    Fdo->EnumStageTime = KeQueryInterruptTime();
    Fdo->EnumStage = Stage;
    InterlockedIncrement(&Fdo->EnumStageSeq);

#if XHCI_ENUM_TRACE
    DPRINT1("xHCI[%04x] port %lu: %s (%lx)\n", Fdo->DeviceId, Fdo->EnumStagePort, Stage, Arg);
#endif
}

VOID
NTAPI
XhciWatchdogDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Arg1,
    _In_opt_ PVOID Arg2)
{
    PXHCI_FDO Fdo = Context;
    PKTHREAD Current = KeGetCurrentThread();
    PKTHREAD Worker;
    LONG Tick, Seq, Isr, IsrDelta;
    ULONG Elapsed, Sts = 0, Iman = 0, PortSc = 0, Crcr = 0, Port;
    PCSTR Stage;
    BOOLEAN Stuck, Heartbeat, Storm;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    InterlockedIncrement(&Fdo->DpcActive);

    if (!Fdo->EventsActive || !Fdo->OpBase || Fdo->Removed)
        goto Done;

    Tick = InterlockedIncrement(&Fdo->WatchdogTicks);
    Seq = Fdo->EnumStageSeq;
    Stage = Fdo->EnumStage;
    Port = Fdo->EnumStagePort;
    Worker = Fdo->WorkThread;
    Elapsed = (ULONG)((KeQueryInterruptTime() - Fdo->EnumStageTime) / 10000);

    Isr = Fdo->IsrCount;
    IsrDelta = Isr - Fdo->WatchdogLastIsr;
    Fdo->WatchdogLastIsr = Isr;

    Stuck = Fdo->WorkRunning && Stage && Seq == Fdo->WatchdogLastSeq && Elapsed >= XHCI_WATCHDOG_STUCK_MS;
    Heartbeat = (Tick == 1) || (Tick <= XHCI_WATCHDOG_BOOT_TICKS && (Tick % 5) == 0);
    Storm = (IsrDelta > (LONG)XHCI_STORM_PER_SECOND);
    Fdo->WatchdogLastSeq = Seq;

    if (!Stuck)
        Fdo->WatchdogReports = 0;

    /* a stuck stage is reported ten times, then every tenth second */
    if (Stuck && ++Fdo->WatchdogReports > 10 && (Fdo->WatchdogReports % 10) != 0)
        Stuck = FALSE;

    if (!Stuck && !Heartbeat && !Storm)
        goto Done;

    Sts = XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS);
    Iman = XHCI_RT_RD32(Fdo, XHCI_IR0 + XHCI_IR_IMAN);
    Crcr = XHCI_OP_RD32(Fdo, XHCI_OP_CRCR);
    if (Port >= 1 && Port <= Fdo->MaxPorts)
        PortSc = XHCI_PORTSC_RD(Fdo, Port);

    if (Storm)
        DPRINT1("xHCI[%04x] watchdog: INTERRUPT STORM, %ld ISR calls in the last second (foreign %ld)\n",
                Fdo->DeviceId, IsrDelta, Fdo->IsrForeign);

    DPRINT1("xHCI[%04x] watchdog t=%ld %s: stage '%s' port %lu arg %lx for %lu ms, work %ld/%ld\n",
            Fdo->DeviceId, Tick, Stuck ? "STUCK" : "alive",
            Stage ? Stage : "-", Port, Fdo->EnumStageArg, Elapsed,
            Fdo->WorkRunning, Fdo->WorkRequested);

    DPRINT1("xHCI[%04x]   isr %ld (+%ld, foreign %ld) dpc %ld events %ld pumped %ld lost %ld poll %u\n",
            Fdo->DeviceId, Isr, IsrDelta, Fdo->IsrForeign, Fdo->IntDpcCount, Fdo->EventCount,
            Fdo->PumpRecovered, Fdo->LostIrqCount, Fdo->PollMode);

    DPRINT1("xHCI[%04x]   USBSTS %08lx IMAN %08lx CRCR %08lx PORTSC %08lx cmd pending %u\n",
            Fdo->DeviceId, Sts, Iman, Crcr, PortSc, Fdo->Cmd.Pending);

    DPRINT1("xHCI[%04x]   cpu thread %p pri %ld, worker %p pri %ld\n",
            Fdo->DeviceId, Current, Current ? (LONG)KeQueryPriorityThread(Current) : -1,
            Worker, Worker ? (LONG)KeQueryPriorityThread(Worker) : -1);

Done:
    InterlockedDecrement(&Fdo->DpcActive);
}

VOID
XhciWatchdogStart(
    _In_ PXHCI_FDO Fdo)
{
    LARGE_INTEGER Due;

    Fdo->WatchdogTicks = 0;
    Fdo->WatchdogLastSeq = -1;
    Fdo->WatchdogLastIsr = Fdo->IsrCount;
    Fdo->WatchdogReports = 0;

    Due.QuadPart = -(LONGLONG)XHCI_WATCHDOG_PERIOD_MS * 10000;
    KeSetTimerEx(&Fdo->WatchdogTimer, Due, XHCI_WATCHDOG_PERIOD_MS, &Fdo->WatchdogDpc);
}

VOID
XhciWatchdogStop(
    _In_ PXHCI_FDO Fdo)
{
    KeCancelTimer(&Fdo->WatchdogTimer);
    KeRemoveQueueDpc(&Fdo->WatchdogDpc);
}
