/*
 * PROJECT:     NocturnalOS
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IPI code for x64
 * COPYRIGHT:   Copyright 2023 Timo Kreuzer <timo.kreuzer@reactos.org>
                Copyright 2026 Nasralvchugun
 */

/* INCLUDES *******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

typedef
VOID
(*PKI_IPI_ROUTINE)(
    _In_ PVOID Context);

/* A sender waits for its packet, so one per processor is enough */
typedef struct _KI_IPI_PACKET
{
    volatile KAFFINITY Pending;
    PKI_IPI_ROUTINE Routine;
    PVOID Context;
} KI_IPI_PACKET;

static DECLSPEC_CACHEALIGN KI_IPI_PACKET KiIpiPackets[MAXIMUM_PROCESSORS];

/* Pending IPI_DPC and IPI_APC style requests, per target */
static DECLSPEC_CACHEALIGN volatile LONG64 KiIpiRequests[MAXIMUM_PROCESSORS];

typedef struct _KI_GENERIC_CALL
{
    PKIPI_BROADCAST_WORKER Function;
    ULONG_PTR Argument;
    volatile LONG Arrived;
    volatile LONG Go;
} KI_GENERIC_CALL, *PKI_GENERIC_CALL;

extern KSPIN_LOCK KiReverseStallIpiLock;


/* FUNCTIONS ******************************************************************/

static
VOID
KiIpiProcessPackets(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    KAFFINITY Self = Prcb->SetMember;
    KI_IPI_PACKET *Packet;
    ULONG i;

    for (i = 0; i < (ULONG)KeNumberProcessors; i++)
    {
        Packet = &KiIpiPackets[i];
        if (Packet->Pending & Self)
        {
            Packet->Routine(Packet->Context);
            InterlockedAnd64((PLONG64)&Packet->Pending, ~(LONG64)Self);
        }
    }
}

/* Called from KiIpiInterrupt at IPI_LEVEL with interrupts disabled */
VOID
KiIpiInterruptHandler(VOID)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    LONG64 Requests;

    Requests = InterlockedExchange64(&KiIpiRequests[Prcb->Number], 0);
    if (Requests & IPI_DPC)
    {
        /* Also wakes the idle loop, which runs at DISPATCH_LEVEL */
        HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
    }

    KiIpiProcessPackets();
}

VOID
FASTCALL
KiIpiSend(
    _In_ KAFFINITY TargetSet,
    _In_ ULONG IpiRequest)
{
    KAFFINITY Remaining;
    ULONG Processor;

    if (IpiRequest == IPI_APC)
    {
        HalSendSoftwareInterrupt(TargetSet, APC_LEVEL);
    }
    else if (IpiRequest == IPI_DPC)
    {
        KAFFINITY Hardware = 0;

        /* DISPATCH_VECTOR would stay masked on a halted idle processor.
           One waiting in MWAIT looks for its work as soon as its line is written */
        Remaining = TargetSet;
        while (Remaining != 0)
        {
            NT_VERIFY(BitScanForwardAffinity(&Processor, Remaining) != 0);
            Remaining &= ~AFFINITY_MASK(Processor);

            if (KiIdleWakeProcessor(Processor))
                continue;

            InterlockedOr64(&KiIpiRequests[Processor], IPI_DPC);
            Hardware |= AFFINITY_MASK(Processor);
        }

        if (Hardware != 0)
            HalRequestIpi(Hardware);
    }
    else if (IpiRequest == IPI_FREEZE)
    {
        /* On x64 the freeze IPI is an NMI */
        HalSendNMI(TargetSet);
    }
    else
    {
        ASSERT(FALSE);
    }
}

static
VOID
KiIpiPostPacket(
    _In_ KAFFINITY TargetSet,
    _In_ PKI_IPI_ROUTINE Routine,
    _In_ PVOID Context)
{
    KI_IPI_PACKET *Packet = &KiIpiPackets[KeGetCurrentPrcb()->Number];

    ASSERT(Packet->Pending == 0);
    Packet->Routine = Routine;
    Packet->Context = Context;
    InterlockedExchange64((PLONG64)&Packet->Pending, (LONG64)TargetSet);

    HalRequestIpi(TargetSet);
}

/* Interrupts stay enabled unless the caller had them off, others may be sending to us */
static
VOID
KiIpiWaitPacket(VOID)
{
    KI_IPI_PACKET *Packet = &KiIpiPackets[KeGetCurrentPrcb()->Number];

    while (Packet->Pending != 0)
    {
        if (!(__readeflags() & EFLAGS_INTERRUPT_MASK))
            KiIpiProcessPackets();

        YieldProcessor();
    }
}

/* Idle processors in MWAIT flush on their own before they run anything */
static
KAFFINITY
KiFilterIdleTbTargets(
    _In_ KAFFINITY Targets)
{
    KAFFINITY Remaining = Targets;
    ULONG Processor;

    while (Remaining != 0)
    {
        NT_VERIFY(BitScanForwardAffinity(&Processor, Remaining) != 0);
        Remaining &= ~AFFINITY_MASK(Processor);

        if (KiIdleDeferTbFlush(Processor))
            Targets &= ~AFFINITY_MASK(Processor);
    }

    return Targets;
}

static
VOID
KiFlushTbTarget(
    _In_ PVOID Context)
{
    if (Context)
        __invlpg(Context);
    else
        KeFlushCurrentTb();
}

/* Caller is at DISPATCH_LEVEL or above and has flushed its own TLB */
VOID
KiFlushOtherProcessorsTb(
    _In_opt_ PVOID Address)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    KAFFINITY Targets;
    KIRQL OldIrql;

    if (KeNumberProcessors == 1)
        return;

    /* Frozen processors would never answer */
    if (KeGetCurrentIrql() > SYNCH_LEVEL)
    {
        DbgPrint("SMPDBG: TB flush skipped at IRQL %u from %p\n", KeGetCurrentIrql(), _ReturnAddress());
        return;
    }

    KeRaiseIrql(SYNCH_LEVEL, &OldIrql);

    /* Pairs with the barrier in the context switch path */
    KeMemoryBarrier();

    if (Address && ((LONG64)(ULONG_PTR)Address > 0))
        Targets = KeGetCurrentThread()->ApcState.Process->ActiveProcessors;
    else
        Targets = KeActiveProcessors;

    Targets &= KeActiveProcessors & ~Prcb->SetMember;
    (void)KiFilterIdleTbTargets;
    if (Targets != 0)
    {
        KiIpiPostPacket(Targets, KiFlushTbTarget, NULL);
        KiIpiWaitPacket();
    }

    KeLowerIrql(OldIrql);
}

VOID
NTAPI
KxFlushTbEntry(
    _In_ PVOID Address)
{
    KIRQL OldIrql;

    if ((KeNumberProcessors == 1) || (KeGetCurrentIrql() > SYNCH_LEVEL))
    {
        if (KeNumberProcessors > 1)
            DbgPrint("SMPDBG: local-only TB flush %p at IRQL %u from %p\n", Address, KeGetCurrentIrql(), _ReturnAddress());
        __invlpg(Address);
        return;
    }

    /* Stay on this processor between the local and the remote flush */
    KeRaiseIrql(SYNCH_LEVEL, &OldIrql);
    __invlpg(Address);
    KiFlushOtherProcessorsTb(Address);
    KeLowerIrql(OldIrql);
}

/* Flushes the current process on the processors that are running it */
VOID
NTAPI
KxFlushProcessTb(VOID)
{
    KAFFINITY Targets;
    KIRQL OldIrql;

    if ((KeNumberProcessors == 1) || (KeGetCurrentIrql() > SYNCH_LEVEL))
    {
        KeFlushCurrentTb();
        return;
    }

    KeRaiseIrql(SYNCH_LEVEL, &OldIrql);
    KeFlushCurrentTb();

    /* Pairs with the barrier in the context switch path */
    KeMemoryBarrier();

    Targets = KeGetCurrentThread()->ApcState.Process->ActiveProcessors;
    Targets &= KeActiveProcessors & ~KeGetCurrentPrcb()->SetMember;
    Targets = KiFilterIdleTbTargets(Targets);
    if (Targets != 0)
    {
        KiIpiPostPacket(Targets, KiFlushTbTarget, NULL);
        KiIpiWaitPacket();
    }

    KeLowerIrql(OldIrql);
}

static
VOID
KiIpiGenericCallTarget(
    _In_ PVOID Context)
{
    PKI_GENERIC_CALL Call = Context;

    InterlockedIncrement(&Call->Arrived);
    while (!Call->Go)
    {
        YieldProcessor();
    }

    Call->Function(Call->Argument);
}

/* Runs Function on all processors at the same time, at IPI_LEVEL */
ULONG_PTR
NTAPI
KeIpiGenericCall(
    _In_ PKIPI_BROADCAST_WORKER Function,
    _In_ ULONG_PTR Argument)
{
    KI_GENERIC_CALL Call;
    KAFFINITY Targets, Remaining;
    ULONG_PTR Status;
    KIRQL OldIrql, IpiIrql;
    LONG Count = 0;

    Call.Function = Function;
    Call.Argument = Argument;
    Call.Arrived = 0;
    Call.Go = 0;

    OldIrql = KeRaiseIrqlToSynchLevel();
    KeAcquireSpinLockAtDpcLevel(&KiReverseStallIpiLock);

    Targets = KeActiveProcessors & ~KeGetCurrentPrcb()->SetMember;
    for (Remaining = Targets; Remaining != 0; Remaining &= Remaining - 1)
    {
        Count++;
    }

    if (Targets != 0)
    {
        KiIpiPostPacket(Targets, KiIpiGenericCallTarget, &Call);

        while (Call.Arrived != Count)
        {
            YieldProcessor();
        }
    }

    KeRaiseIrql(IPI_LEVEL, &IpiIrql);
    Call.Go = 1;
    Status = Function(Argument);

    if (Targets != 0)
        KiIpiWaitPacket();

    KeLowerIrql(IpiIrql);
    KeReleaseSpinLockFromDpcLevel(&KiReverseStallIpiLock);
    KeLowerIrql(OldIrql);

    return Status;
}
