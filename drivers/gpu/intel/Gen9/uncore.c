/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Register waits, forcewake and interrupts
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "gen9.h"

#define NDEBUG
#include <debug.h>

BOOLEAN
Gen9WaitFor(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Register,
    _In_ ULONG Mask,
    _In_ ULONG Value,
    _In_ ULONG TimeoutUs)
{
    ULONG Waited = 0;

    for (;;)
    {
        if ((Gen9Read(Adapter, Register) & Mask) == Value)
            return TRUE;
        if (Waited >= TimeoutUs)
            return FALSE;

        KeStallExecutionProcessor(2);
        Waited += 2;
    }
}

/* FORCEWAKE ******************************************************************/

typedef struct _GEN9_FW_DOMAIN
{
    ULONG Set;
    ULONG Ack;
    PCSTR Name;
} GEN9_FW_DOMAIN;

static const GEN9_FW_DOMAIN Gen9FwDomains[] =
{
    { GEN9_FORCEWAKE_RENDER, GEN9_FORCEWAKE_ACK_RENDER, "render" },
    { GEN9_FORCEWAKE_GT,     GEN9_FORCEWAKE_ACK_GT,     "gt" },
    { GEN9_FORCEWAKE_MEDIA,  GEN9_FORCEWAKE_ACK_MEDIA,  "media" },
};

/*
 * WaRsForcewakeAddDelayForAck (skl, kbl, cfl): a wake request of the driver
 * can collide with one of the hardware itself, then the ack never comes.
 * Toggling the fallback bit kicks the state machine, the original ack
 * usually arrives along with the fallback one.
 */
static
BOOLEAN
Gen9FwWaitAck(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ const GEN9_FW_DOMAIN *Domain,
    _In_ BOOLEAN Set)
{
    const ULONG Value = Set ? GEN9_FORCEWAKE_KERNEL : 0;
    ULONG Pass;

    if (Gen9WaitFor(Adapter, Domain->Ack, GEN9_FORCEWAKE_KERNEL, Value, GEN9_FORCEWAKE_ACK_TIMEOUT_US))
        return TRUE;

    for (Pass = 1; Pass <= 10; Pass++)
    {
        BOOLEAN Ok;

        Gen9WaitFor(Adapter, Domain->Ack, GEN9_FORCEWAKE_KERNEL_FALLBACK, 0, GEN9_FORCEWAKE_ACK_TIMEOUT_US);
        Gen9Write(Adapter, Domain->Set, GEN9_MASKED_ENABLE(GEN9_FORCEWAKE_KERNEL_FALLBACK));
        KeStallExecutionProcessor(10 * Pass);
        Gen9WaitFor(Adapter, Domain->Ack, GEN9_FORCEWAKE_KERNEL_FALLBACK,
                    GEN9_FORCEWAKE_KERNEL_FALLBACK, GEN9_FORCEWAKE_ACK_TIMEOUT_US);
        Ok = (Gen9Read(Adapter, Domain->Ack) & GEN9_FORCEWAKE_KERNEL) == Value;
        Gen9Write(Adapter, Domain->Set, GEN9_MASKED_DISABLE(GEN9_FORCEWAKE_KERNEL_FALLBACK));

        if (Ok)
        {
            DPRINT1("Gen9: forcewake %s acked after %lu fallback pass(es)\n", Domain->Name, Pass);
            return TRUE;
        }
    }

    return FALSE;
}

NTSTATUS
Gen9ForcewakeGet(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Gen9FwDomains); i++)
    {
        const GEN9_FW_DOMAIN *Domain = &Gen9FwDomains[i];

        /*
         * What an earlier owner of the kernel bits left set (a driver that
         * went down without putting them back) goes first, then its ack has
         * to clear: fw_domain_reset of i915. The bits of other agents stay.
         */
        Gen9Write(Adapter, Domain->Set,
                  GEN9_MASKED_DISABLE(GEN9_FORCEWAKE_KERNEL | GEN9_FORCEWAKE_KERNEL_FALLBACK));
        if (!Gen9FwWaitAck(Adapter, Domain, FALSE))
            DPRINT1("Gen9: forcewake %s: the old ack does not clear\n", Domain->Name);

        Gen9Write(Adapter, Domain->Set, GEN9_MASKED_ENABLE(GEN9_FORCEWAKE_KERNEL));

        if (!Gen9FwWaitAck(Adapter, Domain, TRUE))
        {
            DPRINT1("Gen9: forcewake %s: no ack, the GT does not wake up\n", Domain->Name);
            while (i--)
                Gen9Write(Adapter, Gen9FwDomains[i].Set, GEN9_MASKED_DISABLE(GEN9_FORCEWAKE_KERNEL));
            Gen9Write(Adapter, Domain->Set, GEN9_MASKED_DISABLE(GEN9_FORCEWAKE_KERNEL));
            return STATUS_IO_TIMEOUT;
        }
    }

    Adapter->Forcewake = TRUE;
    return STATUS_SUCCESS;
}

VOID
Gen9ForcewakePut(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG i;

    if (!Adapter->Forcewake)
        return;

    for (i = 0; i < RTL_NUMBER_OF(Gen9FwDomains); i++)
        Gen9Write(Adapter, Gen9FwDomains[i].Set, GEN9_MASKED_DISABLE(GEN9_FORCEWAKE_KERNEL));

    Adapter->Forcewake = FALSE;
}

/* INTERRUPTS *****************************************************************/

static
VOID
Gen9IrqResetBank(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Bank)
{
    /* Mask, disable, then clear twice: IIR queues up to two events */
    Gen9Write(Adapter, GEN9_GT_IMR(Bank), 0xFFFFFFFF);
    (VOID)Gen9Read(Adapter, GEN9_GT_IMR(Bank));
    Gen9Write(Adapter, GEN9_GT_IER(Bank), 0);
    Gen9Write(Adapter, GEN9_GT_IIR(Bank), 0xFFFFFFFF);
    (VOID)Gen9Read(Adapter, GEN9_GT_IIR(Bank));
    Gen9Write(Adapter, GEN9_GT_IIR(Bank), 0xFFFFFFFF);
    (VOID)Gen9Read(Adapter, GEN9_GT_IIR(Bank));
}

/* Everything of the GT off. The display interrupts are not ours to touch */
VOID
Gen9IrqReset(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG Bank;

    Gen9Write(Adapter, GEN9_MASTER_IRQ, 0);
    (VOID)Gen9Read(Adapter, GEN9_MASTER_IRQ);

    for (Bank = 0; Bank < 4; Bank++)
        Gen9IrqResetBank(Adapter, Bank);
}

VOID
Gen9IrqEnable(
    _In_ PGEN9_ADAPTER Adapter)
{
    const ULONG Bank0 = (GEN9_ENGINE_IRQS << GEN9_RCS_IRQ_SHIFT) |
                        (GEN9_ENGINE_IRQS << GEN9_BCS_IRQ_SHIFT);

    Gen9Write(Adapter, GEN9_GT_IIR(0), 0xFFFFFFFF);
    Gen9Write(Adapter, GEN9_GT_IER(0), Bank0);
    Gen9Write(Adapter, GEN9_GT_IMR(0), ~Bank0);
    (VOID)Gen9Read(Adapter, GEN9_GT_IMR(0));

    if (Adapter->IrqMode != Gen9IrqPolling)
    {
        Gen9Write(Adapter, GEN9_MASTER_IRQ, GEN9_MASTER_IRQ_CONTROL);
        (VOID)Gen9Read(Adapter, GEN9_MASTER_IRQ);
    }
}

/* At DIRQL from the interrupt, at DISPATCH_LEVEL from the simulator */
BOOLEAN
Gen9IsrBody(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG Master, Iir, Bank;
    ULONG i;

    Master = Gen9Read(Adapter, GEN9_MASTER_IRQ);
    if (Master == 0xFFFFFFFF)
        return FALSE;

    Master &= ~GEN9_MASTER_IRQ_CONTROL;
    if (!Master)
        return FALSE;

    /* Off while the banks are looked at, like the hardware wants it */
    Gen9Write(Adapter, GEN9_MASTER_IRQ, 0);

    if (Master & (GEN9_MASTER_GT_RCS | GEN9_MASTER_GT_BCS))
    {
        Iir = Gen9Read(Adapter, GEN9_GT_IIR(0));
        if (Iir)
        {
            Gen9Write(Adapter, GEN9_GT_IIR(0), Iir);
            InterlockedOr(&Adapter->PendingIir, (LONG)Iir);

            for (i = 0; i < GEN9_ENGINE_COUNT; i++)
            {
                PGEN9_ENGINE Engine = &Adapter->Engine[i];
                ULONG Eir;

                if (!((Iir >> Engine->IrqShift) & GEN9_GT_CS_MASTER_ERROR_INTERRUPT))
                    continue;

                /* The upper half enables, only the lower one reports. Masked until the reset */
                Eir = Gen9Read(Adapter, GEN9_RING_EIR(Engine->Base)) & 0xFFFF;
                if (Eir)
                {
                    Gen9Write(Adapter, GEN9_RING_EMR(Engine->Base), 0xFFFFFFFF);
                    Gen9Write(Adapter, GEN9_RING_EIR(Engine->Base), Eir);
                    InterlockedExchange(&Engine->LastError, (LONG)Eir);
                    InterlockedExchange(&Engine->ErrorPending, 1);
                }
            }
        }
    }

    /* Nothing else was enabled: whatever shows up gets acknowledged */
    for (Bank = 1; Bank < 4; Bank++)
    {
        static const ULONG BankBits[4] =
        {
            0,
            GEN9_MASTER_GT_VCS0 | GEN9_MASTER_GT_VCS1,
            GEN9_MASTER_GT_PM | GEN9_MASTER_GT_GUC,
            GEN9_MASTER_GT_VECS
        };

        if (Master & BankBits[Bank])
        {
            Iir = Gen9Read(Adapter, GEN9_GT_IIR(Bank));
            if (Iir)
                Gen9Write(Adapter, GEN9_GT_IIR(Bank), Iir);
        }
    }

    if (Master & ~GEN9_MASTER_GT_ALL)
    {
        /*
         * Display or PCU sources that someone else enabled. Not knowing them,
         * the driver cannot quiet them: the master bit stays off and the
         * engines are polled from now on.
         */
        InterlockedExchange(&Adapter->ForeignIrq, (LONG)Master);
    }
    else
    {
        Gen9Write(Adapter, GEN9_MASTER_IRQ, GEN9_MASTER_IRQ_CONTROL);
    }

    KeInsertQueueDpc(&Adapter->IrqDpc, NULL, NULL);
    return TRUE;
}

static
BOOLEAN
NTAPI
Gen9Isr(
    _In_ PKINTERRUPT Interrupt,
    _In_ PVOID ServiceContext)
{
    UNREFERENCED_PARAMETER(Interrupt);

    return Gen9IsrBody((PGEN9_ADAPTER)ServiceContext);
}

VOID
NTAPI
Gen9IrqDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PGEN9_ADAPTER Adapter = DeferredContext;
    LONG Foreign;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InterlockedExchange(&Adapter->PendingIir, 0);

    Foreign = InterlockedExchange(&Adapter->ForeignIrq, 0);
    if (Foreign && Adapter->IrqMode != Gen9IrqPolling)
    {
        DPRINT1("Gen9: interrupt sources outside the GT (master 0x%08lx), polling from now on\n", Foreign);
        Adapter->IrqMode = Gen9IrqPolling;
    }

    /* The status page and the CSB tell the whole story, the IIR bits are only the doorbell */
    Gen9EnginesService(Adapter);
}

VOID
NTAPI
Gen9PollDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PGEN9_ADAPTER Adapter = DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    /* Polling mode, and a safety net for a lost interrupt in the other ones */
    Gen9EnginesService(Adapter);
}

#ifdef _M_AMD64
#include <drivers/pcimsi.h>

NTHALAPI ULONG NTAPI HalAllocateMessageVector(PKIRQL Irql, PKAFFINITY Affinity,
                                              PULONG MessageAddress, PULONG MessageData);
NTHALAPI VOID NTAPI HalFreeMessageVector(ULONG Vector);

static
ULONG
NTAPI
Gen9PciRead(
    _In_ PVOID Context,
    _Inout_ PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    PBUS_INTERFACE_STANDARD Bus = Context;

    return Bus->GetBusData(Bus->Context, PCI_WHICHSPACE_CONFIG, Buffer, Offset, Length);
}

static
ULONG
NTAPI
Gen9PciWrite(
    _In_ PVOID Context,
    _Inout_ PVOID Buffer,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    PBUS_INTERFACE_STANDARD Bus = Context;

    return Bus->SetBusData(Bus->Context, PCI_WHICHSPACE_CONFIG, Buffer, Offset, Length);
}

static
BOOLEAN
Gen9ConnectMessage(
    _In_ PGEN9_ADAPTER Adapter)
{
    BUS_INTERFACE_STANDARD Bus;
    ULONG Vector, Address, Data, Kind;
    KAFFINITY Affinity;
    KIRQL Irql;
    NTSTATUS Status;

    RtlZeroMemory(&Bus, sizeof(Bus));
    if (!NT_SUCCESS(Gen9QueryBusInterface(Adapter, &Bus)))
        return FALSE;

    Vector = HalAllocateMessageVector(&Irql, &Affinity, &Address, &Data);
    if (!Vector)
        goto Done;

    Status = IoConnectInterrupt(&Adapter->Interrupt, Gen9Isr, Adapter, NULL, Vector,
                                Irql, Irql, Latched, FALSE, Affinity, FALSE);
    if (!NT_SUCCESS(Status))
    {
        Adapter->Interrupt = NULL;
        HalFreeMessageVector(Vector);
        Vector = 0;
        goto Done;
    }

    /* The GT has one MSI vector (capability 05h); this also sets INTx disable */
    Kind = PciMsiEnable(&Bus, Gen9PciRead, Gen9PciWrite, Address, Data);
    if (Kind == PCI_MSI_NONE)
    {
        IoDisconnectInterrupt(Adapter->Interrupt);
        Adapter->Interrupt = NULL;
        HalFreeMessageVector(Vector);
        Vector = 0;
        goto Done;
    }

    DPRINT1("Gen9: %s interrupt, vector 0x%lx\n", (Kind == PCI_MSI_MSIX) ? "MSI-X" : "MSI", Vector);
    Adapter->MessageVector = Vector;
    Adapter->IrqMode = Gen9IrqMessage;

Done:
    if (Bus.InterfaceDereference)
        Bus.InterfaceDereference(Bus.Context);
    return Vector != 0;
}
#endif /* _M_AMD64 */

VOID
Gen9IrqConnect(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ BOOLEAN TryMessage)
{
    LARGE_INTEGER Due;
    NTSTATUS Status;

    Adapter->IrqMode = Gen9IrqPolling;

#if GEN9_SIMULATOR
    if (Adapter->Sim)
    {
        /* The simulated GT calls the ISR body itself, from a DPC */
        DPRINT1("Gen9: simulated interrupt\n");
        Adapter->IrqMode = Gen9IrqSimulated;
        Gen9SimEnableInterrupt(Adapter, TRUE);
        goto StartPoll;
    }
#endif

#ifdef _M_AMD64
    if (TryMessage && Gen9ConnectMessage(Adapter))
        goto StartPoll;
#else
    UNREFERENCED_PARAMETER(TryMessage);
#endif

    if (Adapter->HasLineInterrupt)
    {
        Status = IoConnectInterrupt(&Adapter->Interrupt, Gen9Isr, Adapter, NULL,
                                    Adapter->IntVector, Adapter->IntIrql, Adapter->IntIrql,
                                    Adapter->IntMode, Adapter->IntShared, Adapter->IntAffinity, FALSE);
        if (NT_SUCCESS(Status))
        {
            DPRINT1("Gen9: line interrupt, vector 0x%lx\n", Adapter->IntVector);
            Adapter->IrqMode = Gen9IrqLine;
        }
        else
        {
            DPRINT1("Gen9: cannot connect the interrupt (0x%lx), polling\n", Status);
            Adapter->Interrupt = NULL;
        }
    }
    else
    {
        DPRINT1("Gen9: no interrupt resource, polling\n");
    }

#if GEN9_SIMULATOR || defined(_M_AMD64)
StartPoll:
#endif
    Due.QuadPart = -10000LL * GEN9_POLL_MS;
    KeSetTimerEx(&Adapter->PollTimer, Due, GEN9_POLL_MS, &Adapter->PollDpc);
}

VOID
Gen9IrqDisconnect(
    _In_ PGEN9_ADAPTER Adapter)
{
    KeCancelTimer(&Adapter->PollTimer);

    if (Gen9HasRegisters(Adapter))
    {
        Gen9Write(Adapter, GEN9_MASTER_IRQ, 0);
        (VOID)Gen9Read(Adapter, GEN9_MASTER_IRQ);
    }

#if GEN9_SIMULATOR
    if (Adapter->Sim)
        Gen9SimEnableInterrupt(Adapter, FALSE);
#endif

    if (Adapter->Interrupt)
    {
        IoDisconnectInterrupt(Adapter->Interrupt);
        Adapter->Interrupt = NULL;
    }

#ifdef _M_AMD64
    if (Adapter->MessageVector)
    {
        BUS_INTERFACE_STANDARD Bus;

        RtlZeroMemory(&Bus, sizeof(Bus));
        if (!Adapter->Removed && NT_SUCCESS(Gen9QueryBusInterface(Adapter, &Bus)))
        {
            PciMsiDisable(&Bus, Gen9PciRead, Gen9PciWrite);
            if (Bus.InterfaceDereference)
                Bus.InterfaceDereference(Bus.Context);
        }

        HalFreeMessageVector(Adapter->MessageVector);
        Adapter->MessageVector = 0;
    }
#endif

    KeFlushQueuedDpcs();
    Adapter->IrqMode = Gen9IrqPolling;
}
