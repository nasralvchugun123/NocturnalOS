/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller bring-up: BIOS handoff, reset, rings, start/stop
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_HARDWARE
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


VOID
XhciDelayMs(
    _In_ ULONG Milliseconds)
{
    LARGE_INTEGER Interval;

    // The scheduler tick may be coarse, and at boot the clock-driven wake up
    // must not be on the enumeration path at all: short waits are busy loops
    if (Milliseconds <= XHCI_STALL_MAX_MS || KeGetCurrentIrql() > APC_LEVEL)
    {
        ULONG i;

        // stall in 1 ms pieces: some HALs misbehave with long single stalls
        for (i = 0; i < Milliseconds; i++)
            KeStallExecutionProcessor(1000);
        return;
    }

    Interval.QuadPart = -(LONGLONG)Milliseconds * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static
BOOLEAN
XhciWaitOp(
    _In_ PXHCI_FDO Fdo,
    _In_ ULONG Offset,
    _In_ ULONG Mask,
    _In_ ULONG Value,
    _In_ ULONG TimeoutMs)
{
    ULONG Elapsed;

    for (Elapsed = 0; Elapsed <= TimeoutMs; Elapsed++)
    {
        ULONG Reg = XHCI_OP_RD32(Fdo, Offset);

        if (Reg == 0xFFFFFFFF)
            return FALSE;   // the device fell off the bus 
        if ((Reg & Mask) == Value)
            return TRUE;
        XhciDelayMs(1);
    }

    return FALSE;
}


// Extended capabilities                                                  


static
VOID
XhciBiosHandoff(
    _In_ PXHCI_FDO Fdo,
    _In_ PUCHAR ExtCap)
{
    ULONG Legsup, Ctl, i;

    Legsup = READ_REGISTER_ULONG((PULONG)ExtCap);

    if (Legsup & XHCI_USBLEGSUP_BIOS_OWNED)
    {
        DPRINT1("xHCI: BIOS owns the controller, requesting handoff\n");

        WRITE_REGISTER_ULONG((PULONG)ExtCap, Legsup | XHCI_USBLEGSUP_OS_OWNED);

        for (i = 0; i < 1000; i++)
        {
            Legsup = READ_REGISTER_ULONG((PULONG)ExtCap);
            if (!(Legsup & XHCI_USBLEGSUP_BIOS_OWNED))
                break;
            XhciDelayMs(1);
        }

        if (Legsup & XHCI_USBLEGSUP_BIOS_OWNED)
        {
            DPRINT1("xHCI: BIOS handoff timed out, taking ownership by force\n");
            WRITE_REGISTER_ULONG((PULONG)ExtCap,
                                 (Legsup & ~XHCI_USBLEGSUP_BIOS_OWNED) | XHCI_USBLEGSUP_OS_OWNED);
        }
    }

    // No SMIs from here on; the status bits are write-one-to-clear 
    Ctl = READ_REGISTER_ULONG((PULONG)(ExtCap + XHCI_USBLEGCTLSTS));
    Ctl &= ~XHCI_LEGCTLSTS_DISABLE_SMI;
    Ctl |= XHCI_LEGCTLSTS_SMI_EVENTS;
    WRITE_REGISTER_ULONG((PULONG)(ExtCap + XHCI_USBLEGCTLSTS), Ctl);
}

static
VOID
XhciParseExtendedCaps(
    _In_ PXHCI_FDO Fdo)
{
    PUCHAR Cap;
    ULONG Guard;

    if (!Fdo->ExtCapOffset)
        return;

    Cap = Fdo->CapBase + Fdo->ExtCapOffset;

    for (Guard = 0; Guard < 256; Guard++)
    {
        ULONG Dw0, Next;

        if ((ULONG)(Cap - Fdo->CapBase) + 16 > Fdo->MmioLength)
            break;

        Dw0 = READ_REGISTER_ULONG((PULONG)Cap);
        Next = XHCI_EXTCAP_NEXT(Dw0);

        switch (XHCI_EXTCAP_ID(Dw0))
        {
            case XHCI_EXTCAP_LEGACY:
                XhciBiosHandoff(Fdo, Cap);
                break;

            case XHCI_EXTCAP_PROTOCOL:
            {
                ULONG Dw2 = READ_REGISTER_ULONG((PULONG)(Cap + 8));
                ULONG Dw3 = READ_REGISTER_ULONG((PULONG)(Cap + 12));
                ULONG Major = XHCI_PROTO_REV_MAJOR(Dw0);
                ULONG First = XHCI_PROTO_PORT_OFFSET(Dw2);
                ULONG Count = XHCI_PROTO_PORT_COUNT(Dw2);
                ULONG n;

                DPRINT("xHCI: USB %lx.%02lx ports %lu-%lu, slot type %lu\n",
                       Major, XHCI_PROTO_REV_MINOR(Dw0),
                       First, First + Count - 1, XHCI_PROTO_SLOT_TYPE(Dw3));

                for (n = First; n < First + Count && n <= Fdo->MaxPorts; n++)
                {
                    if (n == 0)
                        continue;
                    Fdo->Ports[n - 1].Protocol = (UCHAR)Major;
                    Fdo->Ports[n - 1].SlotType = (UCHAR)XHCI_PROTO_SLOT_TYPE(Dw3);
                }
                break;
            }

            default:
                break;
        }

        if (!Next)
            break;
        Cap += Next << 2;
    }
}


// Polling mode                                                           


VOID
XhciEnablePolling(
    _In_ PXHCI_FDO Fdo)
{
    LARGE_INTEGER Due;

    if (Fdo->PollMode)
        return;

    DPRINT1("xHCI: switching to polling mode (every %u ms)\n", XHCI_POLL_INTERVAL_MS);

    Fdo->PollMode = TRUE;

    // no more interrupts from the controller 
    XHCI_OP_WR32(Fdo, XHCI_OP_USBCMD,
                 XHCI_OP_RD32(Fdo, XHCI_OP_USBCMD) & ~(XHCI_CMD_INTE | XHCI_CMD_HSEE));
    XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_IMAN, XHCI_IMAN_IP);

    Due.QuadPart = -(LONGLONG)XHCI_POLL_INTERVAL_MS * 10000;
    KeSetTimerEx(&Fdo->PollTimer, Due, XHCI_POLL_INTERVAL_MS, &Fdo->PollDpc);
}


// Start / stop                                                           


static
NTSTATUS
XhciHaltController(
    _In_ PXHCI_FDO Fdo)
{
    ULONG Cmd = XHCI_OP_RD32(Fdo, XHCI_OP_USBCMD);

    if (!(XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS) & XHCI_STS_HCH))
    {
        XHCI_OP_WR32(Fdo, XHCI_OP_USBCMD, Cmd & ~(XHCI_CMD_RS | XHCI_CMD_INTE | XHCI_CMD_HSEE));

        if (!XhciWaitOp(Fdo, XHCI_OP_USBSTS, XHCI_STS_HCH, XHCI_STS_HCH, 500))
        {
            DPRINT1("xHCI: controller did not halt\n");
            return STATUS_IO_TIMEOUT;
        }
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
XhciResetController(
    _In_ PXHCI_FDO Fdo)
{
    NTSTATUS Status;

    Status = XhciHaltController(Fdo);
    if (!NT_SUCCESS(Status))
        return Status;

    XHCI_OP_WR32(Fdo, XHCI_OP_USBCMD, XHCI_OP_RD32(Fdo, XHCI_OP_USBCMD) | XHCI_CMD_HCRST);

    // some controllers need a moment before the reset bit becomes readable 
    XhciDelayMs(2);

    if (!XhciWaitOp(Fdo, XHCI_OP_USBCMD, XHCI_CMD_HCRST, 0, 2000) ||
        !XhciWaitOp(Fdo, XHCI_OP_USBSTS, XHCI_STS_CNR, 0, 2000))
    {
        DPRINT1("xHCI: controller reset timed out\n");
        return STATUS_IO_TIMEOUT;
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
XhciAllocateStructures(
    _In_ PXHCI_FDO Fdo)
{
    NTSTATUS Status;
    ULONG i, PageSizeReg;

    // Device Context Base Address Array 
    Status = XhciDmaAlloc(&Fdo->Dcbaa, PAGE_SIZE, MmCached, 0);
    if (!NT_SUCCESS(Status))
        return Status;

    // Scratchpad buffers 
    PageSizeReg = XHCI_OP_RD32(Fdo, XHCI_OP_PAGESIZE) & 0xFFFF;
    Fdo->PageSize = 0x1000;
    for (i = 0; i < 16; i++)
    {
        if (PageSizeReg & (1UL << i))
        {
            Fdo->PageSize = 0x1000UL << i;
            break;
        }
    }

    if (Fdo->ScratchCount)
    {
        PULONGLONG Array;

        Status = XhciDmaAlloc(&Fdo->ScratchArray,
                              ROUND_TO_PAGES(Fdo->ScratchCount * sizeof(ULONGLONG)),
                              MmCached, 0);
        if (!NT_SUCCESS(Status))
            return Status;

        Fdo->ScratchPages = ExAllocatePoolWithTag(NonPagedPool,
                                                  Fdo->ScratchCount * sizeof(XHCI_DMA),
                                                  XHCI_TAG);
        if (!Fdo->ScratchPages)
            return STATUS_INSUFFICIENT_RESOURCES;
        RtlZeroMemory(Fdo->ScratchPages, Fdo->ScratchCount * sizeof(XHCI_DMA));

        Array = Fdo->ScratchArray.Va;
        for (i = 0; i < Fdo->ScratchCount; i++)
        {
            Status = XhciDmaAlloc(&Fdo->ScratchPages[i], Fdo->PageSize, MmCached, Fdo->PageSize);
            if (!NT_SUCCESS(Status))
                return Status;
            Array[i] = Fdo->ScratchPages[i].Pa.QuadPart;
        }

        ((PULONGLONG)Fdo->Dcbaa.Va)[0] = Fdo->ScratchArray.Pa.QuadPart;
    }

    // Rings 
    Status = XhciRingInit(&Fdo->CmdRing);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = XhciDmaAlloc(&Fdo->EvtRing.TrbDma, XHCI_RING_BYTES, MmCached, 0x10000);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = XhciDmaAlloc(&Fdo->EvtRing.ErstDma, PAGE_SIZE, MmCached, 0x10000);
    if (!NT_SUCCESS(Status))
        return Status;

    Fdo->EvtRing.Trbs = Fdo->EvtRing.TrbDma.Va;
    Fdo->EvtRing.TrbCount = XHCI_RING_TRBS;
    Fdo->EvtRing.Dequeue = 0;
    Fdo->EvtRing.Cycle = 1;

    ((PXHCI_ERST_ENTRY)Fdo->EvtRing.ErstDma.Va)->BaseAddress = Fdo->EvtRing.TrbDma.Pa.QuadPart;
    ((PXHCI_ERST_ENTRY)Fdo->EvtRing.ErstDma.Va)->Size = XHCI_RING_TRBS;

    XhciBouncePoolInit(Fdo);

    return STATUS_SUCCESS;
}

NTSTATUS
XhciHwStart(
    _In_ PXHCI_FDO Fdo)
{
    NTSTATUS Status;
    ULONG Hcs1, Hcs2, Dboff, Rtsoff, i;
    ULONG CapHeader, PortSc, Connected = 0;
    XHCI_TRB Trb;
    XHCI_CMD_RESULT Result;

    PAGED_CODE();

    Fdo->CapBase = MmMapIoSpace(Fdo->MmioPhys, Fdo->MmioLength, MmNonCached);
    if (!Fdo->CapBase)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    DPRINT("xHCI: MMIO phys=%I64x length=%lx base=%p\n",
           Fdo->MmioPhys.QuadPart,
           Fdo->MmioLength,
           Fdo->CapBase);

    CapHeader = READ_REGISTER_ULONG((PULONG)Fdo->CapBase);
    Fdo->CapLength = (UCHAR)(CapHeader & 0xFF);
    Fdo->HciVersion = (USHORT)(CapHeader >> 16);

    DPRINT("xHCI: CAPHDR32=%08lx CAPLENGTH=%02x HCIVERSION=%04x\n",
           CapHeader,
           Fdo->CapLength,
           Fdo->HciVersion);

    if (Fdo->CapLength < 0x20 || Fdo->HciVersion == 0 || Fdo->HciVersion == 0xFFFF)
    {
        DPRINT1("xHCI: bad capability registers (CAPLENGTH %x, HCIVERSION %x)\n",
                Fdo->CapLength, Fdo->HciVersion);
        Status = STATUS_DEVICE_HARDWARE_ERROR;
        goto Fail;
    }

    Hcs1 = XHCI_CAP_RD32(Fdo, XHCI_CAP_HCSPARAMS1);
    Hcs2 = XHCI_CAP_RD32(Fdo, XHCI_CAP_HCSPARAMS2);
    Fdo->HccParams1 = XHCI_CAP_RD32(Fdo, XHCI_CAP_HCCPARAMS1);
    Dboff = XHCI_CAP_RD32(Fdo, XHCI_CAP_DBOFF) & XHCI_DBOFF_MASK;
    Rtsoff = XHCI_CAP_RD32(Fdo, XHCI_CAP_RTSOFF) & XHCI_RTSOFF_MASK;

    DPRINT("xHCI: CAP regs HCSPARAMS1=%08lx HCSPARAMS2=%08lx HCCPARAMS1=%08lx DBOFF=%08lx RTSOFF=%08lx\n",
           Hcs1, Hcs2, Fdo->HccParams1, Dboff, Rtsoff);

    Fdo->MaxSlots = XHCI_HCS1_MAX_SLOTS(Hcs1);
    Fdo->MaxIntrs = XHCI_HCS1_MAX_INTRS(Hcs1);
    Fdo->MaxPorts = XHCI_HCS1_MAX_PORTS(Hcs1);
    Fdo->ScratchCount = XHCI_HCS2_MAX_SCRATCH(Hcs2);
    Fdo->Ac64 = !!(Fdo->HccParams1 & XHCI_HCC1_AC64);
    Fdo->ContextSize = (Fdo->HccParams1 & XHCI_HCC1_CSZ) ? 64 : 32;
    Fdo->ExtCapOffset = XHCI_HCC1_XECP(Fdo->HccParams1) << 2;

    Fdo->OpBase = Fdo->CapBase + Fdo->CapLength;
    Fdo->RtBase = Fdo->CapBase + Rtsoff;
    Fdo->DbBase = Fdo->CapBase + Dboff;

    DPRINT1("xHCI %04x:%04x v%x.%02x mmio %I64x ports %lu ctx %lu sp %lu hcc %08lx irq %lu\n",
            Fdo->VendorId, Fdo->DeviceId,
            Fdo->HciVersion >> 8, Fdo->HciVersion & 0xFF,
            Fdo->MmioPhys.QuadPart, Fdo->MaxPorts, Fdo->ContextSize, Fdo->ScratchCount,
            Fdo->HccParams1, Fdo->HasInterrupt ? Fdo->IntVector : 0);

    if (!Fdo->MaxSlots || !Fdo->MaxPorts || !Fdo->MaxIntrs ||
        Fdo->CapLength + XHCI_OP_PORT_BASE + 0x10UL * Fdo->MaxPorts > Fdo->MmioLength ||
        Rtsoff + XHCI_IR0 + 0x20 > Fdo->MmioLength ||
        Dboff + 4UL * (Fdo->MaxSlots + 1) > Fdo->MmioLength)
    {
        DPRINT1("xHCI: register layout does not fit into the BAR\n");
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Fail;
    }

    Fdo->SlotsEnabled = min(Fdo->MaxSlots, 255);

    Fdo->Ports = ExAllocatePoolWithTag(NonPagedPool, Fdo->MaxPorts * sizeof(XHCI_PORT), XHCI_TAG);
    if (!Fdo->Ports)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }
    RtlZeroMemory(Fdo->Ports, Fdo->MaxPorts * sizeof(XHCI_PORT));

    Fdo->Slots = ExAllocatePoolWithTag(NonPagedPool, (Fdo->SlotsEnabled + 1) * sizeof(PXHCI_SLOT), XHCI_TAG);
    if (!Fdo->Slots)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }
    RtlZeroMemory(Fdo->Slots, (Fdo->SlotsEnabled + 1) * sizeof(PXHCI_SLOT));
    for (i = 0; i < Fdo->MaxPorts; i++)
    {
        Fdo->Ports[i].Number = (UCHAR)(i + 1);
        Fdo->Ports[i].Protocol = 2;     // until a protocol capability says otherwise 
    }

    // The BIOS may still own the controller: this must come before the reset 
    XhciParseExtendedCaps(Fdo);

    Status = XhciResetController(Fdo);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Status = XhciAllocateStructures(Fdo);
    if (!NT_SUCCESS(Status))
        goto Fail;

    XHCI_OP_WR32(Fdo, XHCI_OP_CONFIG, XHCI_CONFIG_MAXSLOTSEN(Fdo->SlotsEnabled));
    XHCI_OP_WR64(Fdo, XHCI_OP_DCBAAP, Fdo->Dcbaa.Pa.QuadPart);
    XHCI_OP_WR64(Fdo, XHCI_OP_CRCR, (Fdo->CmdRing.Dma.Pa.QuadPart & ~0x3FULL) | XHCI_CRCR_RCS);

    XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_ERSTSZ, 1);
    XHCI_RT_WR64(Fdo, XHCI_IR0 + XHCI_IR_ERSTBA, Fdo->EvtRing.ErstDma.Pa.QuadPart);
    XHCI_RT_WR64(Fdo, XHCI_IR0 + XHCI_IR_ERDP, Fdo->EvtRing.TrbDma.Pa.QuadPart);
    XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_IMOD, 160);

    Fdo->EventsActive = TRUE;
    Fdo->PumpAllowed = FALSE;
    Fdo->LostIrqCount = 0;
    XhciWatchdogStart(Fdo);

    if (Fdo->HasInterrupt && !Fdo->ForcePolling)
    {
        XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_IMAN, XHCI_IMAN_IP | XHCI_IMAN_IE);
        XHCI_OP_WR32(Fdo, XHCI_OP_USBCMD, XHCI_CMD_RS | XHCI_CMD_INTE | XHCI_CMD_HSEE);
    }
    else
    {
        XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_IMAN, XHCI_IMAN_IP);
        XHCI_OP_WR32(Fdo, XHCI_OP_USBCMD, XHCI_CMD_RS);
        XhciEnablePolling(Fdo);
    }

    if (!XhciWaitOp(Fdo, XHCI_OP_USBSTS, XHCI_STS_HCH, 0, 500))
    {
        DPRINT1("xHCI: controller does not start running\n");
        Status = STATUS_IO_TIMEOUT;
        goto Fail;
    }

    // Self test: a No-Op command exercises the command ring, the event ring and the IRQ.
    // Waits must not poll the ring here, or a dead IRQ would go unnoticed
    XhciEnumStage(Fdo, 0, "self test: No-Op command", Fdo->PollMode);
    RtlZeroMemory(&Trb, sizeof(Trb));
    Trb.Control = XHCI_TRB_TYPE(XHCI_TRB_NOOP_CMD);
    Status = XhciCommandTimeout(Fdo, &Trb, &Result, 300);

    if (Status == STATUS_IO_TIMEOUT && !Fdo->PollMode)
    {
        DPRINT1("xHCI: no interrupt delivered, falling back to polling\n");
        XhciEnablePolling(Fdo);
        Status = XhciCommandTimeout(Fdo, &Trb, &Result, 1000);
    }

    if (!NT_SUCCESS(Status) || Result.Code != XHCI_CC_SUCCESS)
    {
        DPRINT1("xHCI: No-Op failed (%lx, code %lu) USBSTS %08lx USBCMD %08lx\n",
                Status, Result.Code,
                XHCI_OP_RD32(Fdo, XHCI_OP_USBSTS), XHCI_OP_RD32(Fdo, XHCI_OP_USBCMD));
        Status = NT_SUCCESS(Status) ? STATUS_DEVICE_HARDWARE_ERROR : Status;
        goto Fail;
    }

    DPRINT1("xHCI: self test passed (%s), isr %ld dpc %ld events %ld\n",
            Fdo->PollMode ? "polling" : "interrupt",
            Fdo->IsrCount, Fdo->IntDpcCount, Fdo->EventCount);
    Fdo->PumpAllowed = TRUE;
    XhciEnumStage(Fdo, 0, "self test passed", 0);

    /* Without port power control every port is powered already */
    if (Fdo->HccParams1 & XHCI_HCC1_PPC)
    {
        for (i = 1; i <= Fdo->MaxPorts; i++)
        {
            PortSc = XHCI_PORTSC_RD(Fdo, i);
            if (!(PortSc & XHCI_PORTSC_PP))
                XHCI_PORTSC_WR(Fdo, i, (PortSc & XHCI_PORTSC_PRESERVE_MASK) | XHCI_PORTSC_PP);
        }

        XhciDelayMs(100);
    }

    for (i = 1; i <= Fdo->MaxPorts; i++)
    {
        PortSc = XHCI_PORTSC_RD(Fdo, i);
        DPRINT("xHCI: PORTSC[%lu]=%08lx\n", i, PortSc);

        if ((PortSc & XHCI_PORTSC_CCS) && i <= 32)
            Connected |= 1UL << (i - 1);
    }

    DPRINT1("xHCI: running (%s), connected ports %08lx\n",
            Fdo->PollMode ? "polling" : "interrupt", Connected);

    // devices that were plugged in before we came up 
    Fdo->Started = TRUE;
    XhciRequestWork(Fdo);
    return STATUS_SUCCESS;

Fail:
    XhciHwStop(Fdo);
    return Status;
}

VOID
XhciHwStop(
    _In_ PXHCI_FDO Fdo)
{
    ULONG i;

    PAGED_CODE();

    Fdo->Started = FALSE;

    // Devices have to be disabled while the controller still answers commands 
    if (Fdo->Slots && Fdo->OpBase)
    {
        for (i = 1; i <= Fdo->SlotsEnabled; i++)
        {
            if (Fdo->Slots[i])
                XhciSlotDestroy(Fdo->Slots[i]);
        }
    }

    if (Fdo->OpBase && !Fdo->Removed)
    {
        XHCI_OP_WR32(Fdo, XHCI_OP_USBCMD,
                     XHCI_OP_RD32(Fdo, XHCI_OP_USBCMD) & ~(XHCI_CMD_RS | XHCI_CMD_INTE | XHCI_CMD_HSEE));
        XhciWaitOp(Fdo, XHCI_OP_USBSTS, XHCI_STS_HCH, XHCI_STS_HCH, 100);
        XHCI_RT_WR32(Fdo, XHCI_IR0 + XHCI_IR_IMAN, XHCI_IMAN_IP);
        XHCI_OP_WR32(Fdo, XHCI_OP_USBSTS, XHCI_STS_RW1C_MASK);
    }

    Fdo->PumpAllowed = FALSE;
    Fdo->EventsActive = FALSE;

    XhciWatchdogStop(Fdo);
    KeCancelTimer(&Fdo->PollTimer);

    if (Fdo->Interrupt)
    {
        IoDisconnectInterrupt(Fdo->Interrupt);
        Fdo->Interrupt = NULL;
    }
    XhciDisconnectMessageInterrupt(Fdo);

    KeRemoveQueueDpc(&Fdo->IntDpc);
    KeRemoveQueueDpc(&Fdo->PollDpc);
    while (Fdo->DpcActive)
        XhciDelayMs(1);

    if (Fdo->ScratchPages)
    {
        for (i = 0; i < Fdo->ScratchCount; i++)
            XhciDmaFree(&Fdo->ScratchPages[i]);
        ExFreePoolWithTag(Fdo->ScratchPages, XHCI_TAG);
        Fdo->ScratchPages = NULL;
    }

    XhciBouncePoolFree(Fdo);
    XhciDmaFree(&Fdo->ScratchArray);
    XhciDmaFree(&Fdo->Dcbaa);
    XhciRingFree(&Fdo->CmdRing);
    XhciDmaFree(&Fdo->EvtRing.TrbDma);
    XhciDmaFree(&Fdo->EvtRing.ErstDma);
    RtlZeroMemory(&Fdo->EvtRing, sizeof(Fdo->EvtRing));

    if (Fdo->Ports)
    {
        ExFreePoolWithTag(Fdo->Ports, XHCI_TAG);
        Fdo->Ports = NULL;
    }

    if (Fdo->Slots)
    {
        ExFreePoolWithTag(Fdo->Slots, XHCI_TAG);
        Fdo->Slots = NULL;
    }

    if (Fdo->CapBase)
    {
        MmUnmapIoSpace(Fdo->CapBase, Fdo->MmioLength);
        Fdo->CapBase = Fdo->OpBase = Fdo->RtBase = Fdo->DbBase = NULL;
    }

    Fdo->PollMode = FALSE;
}
