/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     TRB rings and the command ring
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_COMMAND
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


/*
 * Ring layout: TrbCount - 1 usable TRBs followed by one link TRB that points
 * back to the start of the ring and toggles the cycle state.
 * Enqueue and Dequeue are always in the range 0 .. TrbCount - 2.
 */

static
VOID
XhciRingSetupLink(
    _Inout_ PXHCI_RING Ring)
{
    PXHCI_TRB Link = &Ring->Trbs[Ring->TrbCount - 1];

    Link->Parameter = Ring->Dma.Pa.QuadPart;
    Link->Status = 0;
    Link->Control = XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TC;
}

NTSTATUS
XhciRingInit(
    _Out_ PXHCI_RING Ring)
{
    NTSTATUS Status;

    RtlZeroMemory(Ring, sizeof(*Ring));

    /* 4 KiB, page aligned: can never cross a 64 KiB boundary */
    Status = XhciDmaAlloc(&Ring->Dma, XHCI_RING_BYTES, MmCached, 0x10000);
    if (!NT_SUCCESS(Status))
        return Status;

    Ring->Trbs = Ring->Dma.Va;
    Ring->TrbCount = XHCI_RING_TRBS;
    Ring->Enqueue = 0;
    Ring->Dequeue = 0;
    Ring->Cycle = 1;
    XhciRingSetupLink(Ring);
    return STATUS_SUCCESS;
}

VOID
XhciRingReset(
    _Inout_ PXHCI_RING Ring)
{
    RtlZeroMemory(Ring->Dma.Va, Ring->Dma.Size);
    Ring->Enqueue = 0;
    Ring->Dequeue = 0;
    Ring->Cycle = 1;
    XhciRingSetupLink(Ring);
    KeMemoryBarrier();
}

VOID
XhciRingFree(
    _Inout_ PXHCI_RING Ring)
{
    XhciDmaFree(&Ring->Dma);
    RtlZeroMemory(Ring, sizeof(*Ring));
}

ULONG
XhciRingFreeSlots(
    _In_ PXHCI_RING Ring)
{
    ULONG Usable = Ring->TrbCount - 1;
    ULONG Used = (Ring->Enqueue + Usable - Ring->Dequeue) % Usable;

    /* one slot stays empty so that full and empty can be told apart */
    return Usable - Used - 1;
}

ULONGLONG
XhciRingEnqueuePa(
    _In_ PXHCI_RING Ring)
{
    return Ring->Dma.Pa.QuadPart + (ULONGLONG)Ring->Enqueue * sizeof(XHCI_TRB);
}

/*
 * Queues one TD (Count TRBs). The cycle bit of the first TRB is written last,
 * so the controller never sees a half-built TD. The caller holds the lock of
 * the ring and rings the doorbell afterwards.
 */
BOOLEAN
XhciRingEnqueue(
    _Inout_ PXHCI_RING Ring,
    _In_reads_(Count) const XHCI_TRB *Trbs,
    _In_ ULONG Count,
    _Out_writes_opt_(Count) ULONGLONG *PaOut)
{
    ULONG Usable = Ring->TrbCount - 1;
    ULONG StartIndex = Ring->Enqueue;
    ULONG StartCycle = Ring->Cycle;
    ULONG i;

    if (Count == 0 || XhciRingFreeSlots(Ring) < Count)
        return FALSE;

    for (i = 0; i < Count; i++)
    {
        volatile XHCI_TRB *Dst = &Ring->Trbs[Ring->Enqueue];
        ULONG Control = Trbs[i].Control & ~XHCI_TRB_CYCLE;

        if (PaOut)
            PaOut[i] = XhciRingEnqueuePa(Ring);

        Dst->Parameter = Trbs[i].Parameter;
        Dst->Status = Trbs[i].Status;

        /* the first TRB is published last, with the cycle bit inverted for now */
        Control |= (i == 0) ? (Ring->Cycle ^ 1) : Ring->Cycle;
        Dst->Control = Control;

        Ring->Enqueue++;
        if (Ring->Enqueue == Usable)
        {
            volatile XHCI_TRB *Link = &Ring->Trbs[Usable];

            Link->Control = (Link->Control & ~XHCI_TRB_CYCLE) | Ring->Cycle;
            Ring->Enqueue = 0;
            Ring->Cycle ^= 1;
        }
    }

    KeMemoryBarrier();

    {
        volatile XHCI_TRB *First = &Ring->Trbs[StartIndex];
        First->Control = (First->Control & ~XHCI_TRB_CYCLE) | StartCycle;
    }

    KeMemoryBarrier();
    return TRUE;
}

/* Marks everything up to and including the TRB at Pa as consumed */
VOID
XhciRingSetDequeueAfter(
    _Inout_ PXHCI_RING Ring,
    _In_ ULONGLONG Pa)
{
    ULONG Usable = Ring->TrbCount - 1;
    ULONGLONG Offset;
    ULONG Index;

    if (Pa < (ULONGLONG)Ring->Dma.Pa.QuadPart)
        return;

    Offset = Pa - Ring->Dma.Pa.QuadPart;
    Index = (ULONG)(Offset / sizeof(XHCI_TRB));
    if (Index >= Usable)
        return;

    Ring->Dequeue = (Index + 1) % Usable;
}

/*
 * Runs one command and waits for its completion event. Commands are
 * serialised, so a single "pending" slot is enough. PASSIVE_LEVEL only.
 */
NTSTATUS
XhciCommandTimeout(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_TRB Trb,
    _Out_ PXHCI_CMD_RESULT Result,
    _In_ ULONG TimeoutMs)
{
    ULONGLONG Pa = 0;
    KIRQL OldIrql;
    BOOLEAN Queued;
    NTSTATUS Status;

    PAGED_CODE();

    RtlZeroMemory(Result, sizeof(*Result));

    if (Fdo->Removed)
        return STATUS_DEVICE_REMOVED;

    ExAcquireFastMutex(&Fdo->CmdMutex);

    KeInitializeEvent(&Fdo->Cmd.Done, NotificationEvent, FALSE);

    KeAcquireSpinLock(&Fdo->CmdLock, &OldIrql);
    Queued = XhciRingEnqueue(&Fdo->CmdRing, Trb, 1, &Pa);
    if (Queued)
    {
        Fdo->Cmd.TrbPa = Pa;
        Fdo->Cmd.Pending = TRUE;
        /* the command ring never holds more than one command: consume it */
        XhciRingSetDequeueAfter(&Fdo->CmdRing, Pa);
    }
    KeReleaseSpinLock(&Fdo->CmdLock, OldIrql);

    if (!Queued)
    {
        ExReleaseFastMutex(&Fdo->CmdMutex);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

#if XHCI_ENUM_TRACE
    DPRINT1("xHCI[%04x]   cmd %lu -> ring %I64x\n", Fdo->DeviceId, XHCI_TRB_GET_TYPE(Trb->Control), Pa);
#endif

    XHCI_DB_WR32(Fdo, XHCI_DB_CMD, 0);

    Status = XhciWaitEvent(Fdo, &Fdo->Cmd.Done, TimeoutMs);
    if (Status == STATUS_TIMEOUT)
    {
        ULONG Retry;
        PXHCI_TRB Stale;

        DPRINT1("xHCI: command type %lu timed out, aborting (USBSTS %08lx IMAN %08lx CRCR %08lx)\n",
                XHCI_TRB_GET_TYPE(Trb->Control),
                XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS),
                XHCI_RT_RD32(Fdo, XHCI_IR0 + XHCI_IR_IMAN),
                XHCI_OP_RD32(Fdo, XHCI_OP_CRCR));

        /* only the low dword: CA is the one bit that counts while the ring runs */
        if (XHCI_OP_RD32(Fdo, XHCI_OP_CRCR) & XHCI_CRCR_CRR)
        {
            XHCI_OP_WR32(Fdo, XHCI_OP_CRCR,
                         (ULONG)(Fdo->CmdRing.Dma.Pa.QuadPart & ~0x3FULL) | XHCI_CRCR_CA);

            for (Retry = 0; Retry < 500; Retry++)
            {
                if (!(XHCI_OP_RD32(Fdo, XHCI_OP_CRCR) & XHCI_CRCR_CRR))
                    break;
                KeStallExecutionProcessor(1000);
            }
        }

        /* the ring resumes at the controller's own dequeue pointer: CRCR needs 64 byte
         * alignment and TRBs are 16, so it cannot be pointed at the enqueue position.
         * An unconsumed command must not run on restart */
        KeAcquireSpinLock(&Fdo->CmdLock, &OldIrql);
        Fdo->Cmd.Pending = FALSE;
        Stale = &Fdo->CmdRing.Trbs[(Fdo->Cmd.TrbPa - Fdo->CmdRing.Dma.Pa.QuadPart) / sizeof(XHCI_TRB)];
        Stale->Control = (Stale->Control & XHCI_TRB_CYCLE) | XHCI_TRB_TYPE(XHCI_TRB_NOOP_CMD);
        KeReleaseSpinLock(&Fdo->CmdLock, OldIrql);

        ExReleaseFastMutex(&Fdo->CmdMutex);
        return STATUS_IO_TIMEOUT;
    }

    *Result = Fdo->Cmd.Result;
    ExReleaseFastMutex(&Fdo->CmdMutex);

#if XHCI_ENUM_TRACE
    DPRINT1("xHCI[%04x]   cmd %lu <- code %lu slot %lu\n", Fdo->DeviceId,
            XHCI_TRB_GET_TYPE(Trb->Control), Result->Code, Result->SlotId);
#endif
    return STATUS_SUCCESS;
}

NTSTATUS
XhciCommand(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_TRB Trb,
    _Out_ PXHCI_CMD_RESULT Result)
{
    return XhciCommandTimeout(Fdo, Trb, Result, XHCI_CMD_TIMEOUT_MS);
}
