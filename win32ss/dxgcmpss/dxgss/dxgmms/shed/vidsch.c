/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VidSch, the GPU scheduler
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "dxgmms.h"

#define NDEBUG
#include <debug.h>

/*
 * One scheduler adapter per hardware driver that registered (and one for the
 * software engine of dxgkrnl itself). Each adapter has up to RXGK_MAX_NODES
 * nodes, a node being one engine of the GPU.
 *
 * A context belongs to one node and queues packets (DMA buffers). It sits in
 * one of the VIDSCH_BANDS ready lists of its node, chosen by its priority,
 * for as long as it has packets queued. Whenever the node has room
 * (MaxInFlight of the driver) the scheduler picks:
 *
 *   - the head of the highest band that is not empty, unless
 *   - the head of a lower band waited VIDSCH_STARVATION_MS or more: then the
 *     one that waited longest goes first (aging, no band starves forever).
 *
 * The picked context puts one packet on the node. After VIDSCH_QUANTUM_PACKETS
 * in a row it goes to the tail of its band: round robin among equals.
 *
 * The packet gets the next submission fence id of the node and goes to the
 * driver (SubmitCommand). Engines finish in order, so the driver reporting
 * fence F (DXGK_INTERRUPT_DMA_COMPLETED) retires everything up to F.
 *
 * The watchdog looks at the oldest packet of every node. When it has been at
 * the head longer than TdrDelay, the node is reset by the driver in a work
 * item: what completed is retired, the context of the hung packet is lost
 * (its packets fail with STATUS_IO_TIMEOUT, new ones are refused), the
 * packets of the other contexts go back to the front of their queues and run
 * again. A DMA fault reported by the driver takes the same path. More than
 * TdrLimitCount resets in TdrLimitTime seconds and the node is given up.
 *
 * Preemption is at packet boundaries only: a high priority packet never
 * interrupts one that is running, it is merely the next to go.
 *
 * Locking: Adapter->Lock (a spin lock) covers everything but the fields the
 * driver touches from its ISR, which are interlocked. SubmitCommand and
 * QueryCurrentFence of the driver are called with the lock held, ResetEngine
 * without it.
 */

typedef struct _VIDSCH_PACKET
{
    LIST_ENTRY Link;                /* queue of the context, then of the node */
    PVIDSCH_CONTEXT Context;
    RXGK_DMA_BUFFER Buffer;
    PRXGK_PACKET_COMPLETION Completion;
    ULONGLONG Sequence;             /* per context */
    UINT FenceId;                   /* last fence it was submitted under */
    BOOLEAN InFlight;               /* on the node right now */
    ULONG ResetCount;
    LARGE_INTEGER SubmittedQpc;
} VIDSCH_PACKET, *PVIDSCH_PACKET;

typedef struct _VIDSCH_NODE
{
    PVIDSCH_ADAPTER Adapter;
    UINT Ordinal;
    RXGK_NODE_INFO Info;
    CHAR LogName[16];               /* %S needs paged NLS code: no good above APC_LEVEL */
    LIST_ENTRY Band[VIDSCH_BANDS];  /* contexts with packets queued */
    LIST_ENTRY HwQueue;             /* on the engine, oldest first */
    ULONG HwDepth;
    ULONG HwLimit;
    UINT LastFenceId;               /* the last one handed to the driver */
    volatile LONG CompletedFenceId; /* from the driver, any IRQL */
    volatile LONG FaultPending;
    volatile LONG FaultStatus;
    LARGE_INTEGER HeadQpc;          /* when the oldest packet became the oldest */
    BOOLEAN Hung;                   /* a reset is pending or under way */
    BOOLEAN Dead;                   /* the driver could not bring it back */
    ULONG WindowResets;
    LARGE_INTEGER WindowStartQpc;
    ULONGLONG Submitted;
    ULONGLONG Retired;
    ULONG Resets;
    LONGLONG BusyQpc;               /* time with something on the engine, for D3DKMTQueryStatistics */
    LONGLONG BusySinceQpc;          /* while HwDepth > 0 */
} VIDSCH_NODE, *PVIDSCH_NODE;

struct _VIDSCH_CONTEXT
{
    LIST_ENTRY ReadyLink;           /* in a band of the node while Ready */
    LIST_ENTRY AdapterLink;
    PVIDSCH_ADAPTER Adapter;
    PVIDSCH_NODE Node;
    INT Priority;
    BOOLEAN Ready;
    BOOLEAN Destroying;
    NTSTATUS Fault;                 /* STATUS_SUCCESS until it hung or faulted */
    LIST_ENTRY Queue;
    ULONG Queued;
    ULONG InFlight;
    ULONG QuantumLeft;
    ULONGLONG SubmittedSeq;
    ULONGLONG RetiredSeq;
    LARGE_INTEGER ReadyQpc;         /* since when it waits for the node */
    KEVENT IdleEvent;               /* set while nothing is queued or in flight */
};

struct _VIDSCH_ADAPTER
{
    KSPIN_LOCK Lock;
    LONG RefCount;                  /* the driver, plus one per context */
    RXGK_KMD_FUNCTIONS Kmd;
    ULONG NodeCount;
    VIDSCH_NODE Node[RXGK_MAX_NODES];
    LIST_ENTRY ContextList;
    ULONG HwPackets;                /* in flight on all nodes */
    KEVENT DrainedEvent;            /* set while HwPackets is 0 */
    KDPC Dpc;
    KTIMER WatchdogTimer;
    KDPC WatchdogDpc;
    WORK_QUEUE_ITEM ResetWorkItem;
    BOOLEAN ResetQueued;
    KEVENT ResetIdleEvent;          /* set while no reset work item is queued */
    BOOLEAN Stopping;
    BOOLEAN Stopped;
    LONGLONG QpcFrequency;
    LONGLONG TdrDelayQpc;
    LONGLONG StarvationQpc;
};

VIDSCH_CONFIG VidSchConfig;

/*
 * The first hardware adapter that offers the present DDIs serves the present
 * path of win32k (see PRESENT ACCELERATION below).
 */
static struct
{
    KSPIN_LOCK Lock;
    FAST_MUTEX StateLock;           /* attach and detach */
    FAST_MUTEX CallLock;            /* one call into the driver at a time */
    PVIDSCH_ADAPTER Adapter;        /* NULL: nothing to accelerate with */
    ULONG Generation;               /* changes with Adapter, never 0 */
    EX_RUNDOWN_REF Rundown;         /* calls under way */
} VidSchAccel;

static VOID VidSchpAccelAttach(_In_ PVIDSCH_ADAPTER Adapter);
static VOID VidSchpAccelDetach(_In_ PVIDSCH_ADAPTER Adapter);

/* HELPERS ********************************************************************/

static __inline
BOOLEAN
VidSchpFenceReached(
    _In_ UINT Completed,
    _In_ UINT Fence)
{
    /* Fences wrap around: compare the distance, not the values */
    return (LONG)(Completed - Fence) >= 0;
}

static
INT
VidSchpClampPriority(
    _In_ INT Priority)
{
    if (Priority < VIDSCH_PRIORITY_MIN)
        return VIDSCH_PRIORITY_MIN;
    if (Priority > VIDSCH_PRIORITY_MAX)
        return VIDSCH_PRIORITY_MAX;
    return Priority;
}

static __inline
ULONG
VidSchpBand(
    _In_ INT Priority)
{
    return (ULONG)(VidSchpClampPriority(Priority) - VIDSCH_PRIORITY_MIN);
}

static __inline
LONGLONG
VidSchpNow(VOID)
{
    return KeQueryPerformanceCounter(NULL).QuadPart;
}

static
VOID
VidSchpAdvanceFence(
    _Inout_ PVIDSCH_NODE Node,
    _In_ UINT Fence)
{
    LONG Old;

    /* Only ever forward, whoever reports from wherever */
    for (;;)
    {
        Old = Node->CompletedFenceId;
        if (VidSchpFenceReached((UINT)Old, Fence))
            return;
        if (InterlockedCompareExchange(&Node->CompletedFenceId, (LONG)Fence, Old) == Old)
            return;
    }
}

static
VOID
VidSchpDereferenceAdapter(
    _In_ PVIDSCH_ADAPTER Adapter)
{
    if (InterlockedDecrement(&Adapter->RefCount) == 0)
        ExFreePoolWithTag(Adapter, VIDSCH_TAG);
}

/* READY LISTS ****************************************************************/

/* All of these run with the adapter lock held */

static
VOID
VidSchpLeaveReady(
    _Inout_ PVIDSCH_CONTEXT Context)
{
    if (Context->Ready)
    {
        RemoveEntryList(&Context->ReadyLink);
        Context->Ready = FALSE;
    }
}

static
VOID
VidSchpEnterReady(
    _Inout_ PVIDSCH_CONTEXT Context,
    _In_ LONGLONG Now)
{
    PVIDSCH_NODE Node = Context->Node;

    if (Context->Ready || !Context->Queued || !NT_SUCCESS(Context->Fault) ||
        Context->Destroying || Node->Dead || Context->Adapter->Stopping)
    {
        return;
    }

    InsertTailList(&Node->Band[VidSchpBand(Context->Priority)], &Context->ReadyLink);
    Context->Ready = TRUE;
    Context->ReadyQpc.QuadPart = Now;
    Context->QuantumLeft = VIDSCH_QUANTUM_PACKETS;
}

static
VOID
VidSchpUpdateIdle(
    _In_ PVIDSCH_CONTEXT Context)
{
    if (!Context->Queued && !Context->InFlight)
        KeSetEvent(&Context->IdleEvent, IO_NO_INCREMENT, FALSE);
}

/* A packet leaves the node without retiring (reset, stop) */
static
VOID
VidSchpTakeOffNode(
    _In_ PVIDSCH_ADAPTER Adapter,
    _Inout_ PVIDSCH_PACKET Packet)
{
    if (!Packet->InFlight)
        return;

    Packet->InFlight = FALSE;
    Packet->Context->InFlight--;
    if (--Adapter->HwPackets == 0)
        KeSetEvent(&Adapter->DrainedEvent, IO_NO_INCREMENT, FALSE);
}

static
VOID
VidSchpRetirePacket(
    _In_ PVIDSCH_ADAPTER Adapter,
    _In_ PVIDSCH_PACKET Packet,
    _In_ NTSTATUS Status,
    _In_ LONGLONG Now)
{
    PVIDSCH_CONTEXT Context = Packet->Context;
    PRXGK_PACKET_COMPLETION Completion = Packet->Completion;

    if (Packet->InFlight)
        Context->Node->Retired++;

    VidSchpTakeOffNode(Adapter, Packet);

    if (Packet->Sequence > Context->RetiredSeq)
        Context->RetiredSeq = Packet->Sequence;

    if (Completion)
    {
        Completion->Status = Status;
        Completion->FenceId = Packet->FenceId;
        Completion->ResetCount = Packet->ResetCount;
        Completion->SubmittedQpc = Packet->SubmittedQpc;
        Completion->CompletedQpc.QuadPart = Now;
        /* The caller may free the record the moment this is set */
        KeSetEvent(&Completion->Event, IO_NO_INCREMENT, FALSE);
    }

    ExFreePoolWithTag(Packet, VIDSCH_TAG);
    VidSchpUpdateIdle(Context);
}

static
VOID
VidSchpCancelQueued(
    _Inout_ PVIDSCH_CONTEXT Context,
    _In_ NTSTATUS Status,
    _In_ LONGLONG Now)
{
    VidSchpLeaveReady(Context);

    while (!IsListEmpty(&Context->Queue))
    {
        PVIDSCH_PACKET Packet = CONTAINING_RECORD(RemoveHeadList(&Context->Queue),
                                                  VIDSCH_PACKET,
                                                  Link);
        Context->Queued--;
        VidSchpRetirePacket(Context->Adapter, Packet, Status, Now);
    }
}

/* DISPATCHING ****************************************************************/

static
PVIDSCH_CONTEXT
VidSchpPick(
    _In_ PVIDSCH_NODE Node,
    _In_ LONGLONG Now)
{
    PVIDSCH_CONTEXT Best = NULL, Starved = NULL, Candidate;
    LONG Band, BestBand = -1;

    for (Band = VIDSCH_BANDS - 1; Band >= 0; Band--)
    {
        if (!IsListEmpty(&Node->Band[Band]))
        {
            Best = CONTAINING_RECORD(Node->Band[Band].Flink, VIDSCH_CONTEXT, ReadyLink);
            BestBand = Band;
            break;
        }
    }

    if (!Best)
        return NULL;

    /* Aging: a lower band that waited too long gets one turn */
    for (Band = 0; Band < BestBand; Band++)
    {
        if (IsListEmpty(&Node->Band[Band]))
            continue;

        Candidate = CONTAINING_RECORD(Node->Band[Band].Flink, VIDSCH_CONTEXT, ReadyLink);
        if (Now - Candidate->ReadyQpc.QuadPart >= Node->Adapter->StarvationQpc &&
            (!Starved || Candidate->ReadyQpc.QuadPart < Starved->ReadyQpc.QuadPart))
        {
            Starved = Candidate;
        }
    }

    return Starved ? Starved : Best;
}

static
VOID
VidSchpPump(
    _Inout_ PVIDSCH_NODE Node,
    _In_ LONGLONG Now)
{
    PVIDSCH_ADAPTER Adapter = Node->Adapter;
    RXGK_SUBMIT_COMMAND Submit;
    PVIDSCH_CONTEXT Context;
    PVIDSCH_PACKET Packet;
    NTSTATUS Status;
    UINT Fence;

    if (Node->Hung || Node->Dead || Adapter->Stopped)
        return;

    while (Node->HwDepth < Node->HwLimit)
    {
        Context = VidSchpPick(Node, Now);
        if (!Context)
            break;

        Packet = CONTAINING_RECORD(Context->Queue.Flink, VIDSCH_PACKET, Link);

        /* Fence 0 means "nothing yet": skip it when the counter wraps */
        Fence = Node->LastFenceId + 1;
        if (!Fence)
            Fence = 1;

        Submit.NodeOrdinal = Node->Ordinal;
        Submit.SubmissionFenceId = Fence;
        Submit.DmaBuffer = Packet->Buffer;

        Status = Adapter->Kmd.SubmitCommand(Adapter->Kmd.AdapterContext, &Submit);
        if (Status == STATUS_DEVICE_BUSY)
        {
            /* The engine is full, the next completion pumps again */
            break;
        }

        RemoveEntryList(&Packet->Link);
        Context->Queued--;

        if (NT_SUCCESS(Status))
        {
            Node->LastFenceId = Fence;
            Packet->FenceId = Fence;
            Packet->InFlight = TRUE;
            Packet->SubmittedQpc.QuadPart = Now;

            if (IsListEmpty(&Node->HwQueue))
                Node->HeadQpc.QuadPart = Now;

            InsertTailList(&Node->HwQueue, &Packet->Link);
            if (Node->HwDepth++ == 0)
                Node->BusySinceQpc = Now;
            Node->Submitted++;
            Context->InFlight++;
            if (Adapter->HwPackets++ == 0)
                KeClearEvent(&Adapter->DrainedEvent);
        }
        else
        {
            DPRINT1("VIDSCH: %s refused a packet of context %p: 0x%lx\n",
                    Node->LogName, Context, Status);
            VidSchpRetirePacket(Adapter, Packet, Status, Now);
        }

        /* Round robin among the contexts of a band */
        Context->ReadyQpc.QuadPart = Now;
        if (!Context->Queued)
        {
            VidSchpLeaveReady(Context);
        }
        else if (--Context->QuantumLeft == 0)
        {
            RemoveEntryList(&Context->ReadyLink);
            InsertTailList(&Node->Band[VidSchpBand(Context->Priority)], &Context->ReadyLink);
            Context->QuantumLeft = VIDSCH_QUANTUM_PACKETS;
        }
    }
}

static
VOID
VidSchpRetire(
    _Inout_ PVIDSCH_NODE Node,
    _In_ LONGLONG Now)
{
    UINT Completed = (UINT)Node->CompletedFenceId;
    PVIDSCH_PACKET Packet;

    while (!IsListEmpty(&Node->HwQueue))
    {
        Packet = CONTAINING_RECORD(Node->HwQueue.Flink, VIDSCH_PACKET, Link);
        if (!VidSchpFenceReached(Completed, Packet->FenceId))
            break;

        RemoveEntryList(&Packet->Link);
        if (--Node->HwDepth == 0)
            Node->BusyQpc += Now - Node->BusySinceQpc;
        VidSchpRetirePacket(Node->Adapter, Packet, STATUS_SUCCESS, Now);

        /* The clock of the next one starts now */
        Node->HeadQpc.QuadPart = Now;
    }
}

/* TIMEOUT DETECTION AND RECOVERY *********************************************/

static
VOID
VidSchpBeginReset(
    _Inout_ PVIDSCH_NODE Node,
    _In_ NTSTATUS Reason)
{
    PVIDSCH_ADAPTER Adapter = Node->Adapter;

    if (Node->Hung || Node->Dead)
        return;

    Node->Hung = TRUE;

    if (!IsListEmpty(&Node->HwQueue))
    {
        PVIDSCH_PACKET Packet = CONTAINING_RECORD(Node->HwQueue.Flink, VIDSCH_PACKET, Link);
        PVIDSCH_CONTEXT Guilty = Packet->Context;

        /* The packet at the head is the one the engine is stuck in */
        if (NT_SUCCESS(Guilty->Fault))
            Guilty->Fault = Reason;
        VidSchpLeaveReady(Guilty);

        DPRINT1("VIDSCH: %s stuck on fence %u of context %p (0x%lx), resetting it\n",
                Node->LogName, Packet->FenceId, Guilty, Reason);
    }

    if (!Adapter->ResetQueued)
    {
        Adapter->ResetQueued = TRUE;
        KeClearEvent(&Adapter->ResetIdleEvent);
        ExQueueWorkItem(&Adapter->ResetWorkItem, DelayedWorkQueue);
    }
}

/* After the engine was reset: whatever it held did not run (to the end) */
static
VOID
VidSchpRecoverNode(
    _Inout_ PVIDSCH_NODE Node,
    _In_ LONGLONG Now)
{
    PVIDSCH_ADAPTER Adapter = Node->Adapter;
    PLIST_ENTRY Entry;

    /* From the tail: putting each at the head of its queue keeps the order */
    while (!IsListEmpty(&Node->HwQueue))
    {
        PVIDSCH_PACKET Packet = CONTAINING_RECORD(RemoveTailList(&Node->HwQueue),
                                                  VIDSCH_PACKET,
                                                  Link);
        PVIDSCH_CONTEXT Context = Packet->Context;

        if (--Node->HwDepth == 0)
            Node->BusyQpc += Now - Node->BusySinceQpc;

        if (!NT_SUCCESS(Context->Fault) || Context->Destroying || Adapter->Stopping || Node->Dead)
        {
            NTSTATUS Status = !NT_SUCCESS(Context->Fault) ? Context->Fault :
                              Node->Dead ? STATUS_DEVICE_HARDWARE_ERROR :
                              Adapter->Stopping ? STATUS_DEVICE_REMOVED : STATUS_CANCELLED;

            VidSchpRetirePacket(Adapter, Packet, Status, Now);
            continue;
        }

        VidSchpTakeOffNode(Adapter, Packet);
        Packet->ResetCount++;
        InsertHeadList(&Context->Queue, &Packet->Link);
        Context->Queued++;
    }

    /* The lost contexts lose their queues too, the others line up again */
    for (Entry = Adapter->ContextList.Flink; Entry != &Adapter->ContextList; Entry = Entry->Flink)
    {
        PVIDSCH_CONTEXT Context = CONTAINING_RECORD(Entry, VIDSCH_CONTEXT, AdapterLink);

        if (Context->Node != Node)
            continue;

        if (Node->Dead)
            VidSchpCancelQueued(Context, STATUS_DEVICE_HARDWARE_ERROR, Now);
        else if (!NT_SUCCESS(Context->Fault))
            VidSchpCancelQueued(Context, Context->Fault, Now);
        else
            VidSchpEnterReady(Context, Now);
    }
}

static
VOID
NTAPI
VidSchpResetWorker(
    _In_ PVOID Parameter)
{
    PVIDSCH_ADAPTER Adapter = Parameter;
    PVIDSCH_NODE Node;
    NTSTATUS Status;
    KIRQL OldIrql;
    LONGLONG Now;
    UINT Fence;
    ULONG i;

    for (;;)
    {
        KeAcquireSpinLock(&Adapter->Lock, &OldIrql);

        Node = NULL;
        for (i = 0; i < Adapter->NodeCount; i++)
        {
            if (Adapter->Node[i].Hung && !Adapter->Node[i].Dead)
            {
                Node = &Adapter->Node[i];
                break;
            }
        }

        if (!Node)
        {
            Adapter->ResetQueued = FALSE;
            KeSetEvent(&Adapter->ResetIdleEvent, IO_NO_INCREMENT, FALSE);
            KeReleaseSpinLock(&Adapter->Lock, OldIrql);
            return;
        }

        KeReleaseSpinLock(&Adapter->Lock, OldIrql);

        /* DxgkDdiResetEngine: the driver stops the engine and forgets its queue */
        Status = Adapter->Kmd.ResetEngine(Adapter->Kmd.AdapterContext, Node->Ordinal);
        Fence = Adapter->Kmd.QueryCurrentFence(Adapter->Kmd.AdapterContext, Node->Ordinal);

        KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
        Now = VidSchpNow();

        /* What made it before the hang retires normally */
        VidSchpAdvanceFence(Node, Fence);
        VidSchpRetire(Node, Now);

        if (Now - Node->WindowStartQpc.QuadPart > (LONGLONG)VidSchConfig.TdrLimitTime * Adapter->QpcFrequency)
        {
            Node->WindowStartQpc.QuadPart = Now;
            Node->WindowResets = 0;
        }
        Node->WindowResets++;
        Node->Resets++;

        if (!NT_SUCCESS(Status))
        {
            DPRINT1("VIDSCH: %s could not be reset (0x%lx), giving it up\n", Node->LogName, Status);
            Node->Dead = TRUE;
        }
        else if (Node->WindowResets > VidSchConfig.TdrLimitCount)
        {
            DPRINT1("VIDSCH: %s reset %lu times in %lu s, giving it up\n",
                    Node->LogName, Node->WindowResets, VidSchConfig.TdrLimitTime);
            Node->Dead = TRUE;
        }
        else
        {
            DPRINT1("VIDSCH: %s is back, last fence %u, reset %lu\n",
                    Node->LogName, Fence, Node->Resets);
        }

        VidSchpRecoverNode(Node, Now);

        Node->Hung = FALSE;
        Node->HeadQpc.QuadPart = Now;
        VidSchpPump(Node, Now);

        KeReleaseSpinLock(&Adapter->Lock, OldIrql);
    }
}

static
VOID
VidSchpProcessNode(
    _Inout_ PVIDSCH_NODE Node,
    _In_ LONGLONG Now)
{
    if (InterlockedExchange(&Node->FaultPending, 0))
    {
        VidSchpRetire(Node, Now);
        VidSchpBeginReset(Node, (NTSTATUS)Node->FaultStatus);
    }

    VidSchpRetire(Node, Now);
    VidSchpPump(Node, Now);
}

static
VOID
NTAPI
VidSchpDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PVIDSCH_ADAPTER Adapter = DeferredContext;
    LONGLONG Now;
    ULONG i;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    KeAcquireSpinLockAtDpcLevel(&Adapter->Lock);
    if (!Adapter->Stopped)
    {
        Now = VidSchpNow();
        for (i = 0; i < Adapter->NodeCount; i++)
            VidSchpProcessNode(&Adapter->Node[i], Now);
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);
}

static
VOID
NTAPI
VidSchpWatchdogDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PVIDSCH_ADAPTER Adapter = DeferredContext;
    PVIDSCH_NODE Node;
    LONGLONG Now;
    ULONG i;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    KeAcquireSpinLockAtDpcLevel(&Adapter->Lock);

    if (!Adapter->Stopped)
    {
        Now = VidSchpNow();

        for (i = 0; i < Adapter->NodeCount; i++)
        {
            Node = &Adapter->Node[i];

            if (InterlockedExchange(&Node->FaultPending, 0))
            {
                VidSchpRetire(Node, Now);
                VidSchpBeginReset(Node, (NTSTATUS)Node->FaultStatus);
            }

            if (Node->Hung || Node->Dead || IsListEmpty(&Node->HwQueue))
                continue;

            /* An interrupt that got lost must not look like a hang */
            VidSchpAdvanceFence(Node, Adapter->Kmd.QueryCurrentFence(Adapter->Kmd.AdapterContext,
                                                                     Node->Ordinal));
            VidSchpRetire(Node, Now);

            if (VidSchConfig.TdrLevel != VIDSCH_TDR_LEVEL_OFF &&
                !IsListEmpty(&Node->HwQueue) &&
                Now - Node->HeadQpc.QuadPart > Adapter->TdrDelayQpc)
            {
                VidSchpBeginReset(Node, STATUS_IO_TIMEOUT);
            }
            else
            {
                VidSchpPump(Node, Now);
            }
        }
    }

    KeReleaseSpinLockFromDpcLevel(&Adapter->Lock);
}

/* DRIVER CALLBACKS ***********************************************************/

VOID
VidSchNotifyInterrupt(
    _In_ PVIDSCH_ADAPTER Adapter,
    _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA *Data)
{
    PVIDSCH_NODE Node;

    /* May come from an ISR: interlocked operations only */
    switch (Data->InterruptType)
    {
        case DXGK_INTERRUPT_DMA_COMPLETED:
            if (Data->DmaCompleted.NodeOrdinal < Adapter->NodeCount)
            {
                Node = &Adapter->Node[Data->DmaCompleted.NodeOrdinal];
                VidSchpAdvanceFence(Node, Data->DmaCompleted.SubmissionFenceId);
            }
            break;

        case DXGK_INTERRUPT_DMA_FAULTED:
            if (Data->DmaFaulted.NodeOrdinal < Adapter->NodeCount)
            {
                Node = &Adapter->Node[Data->DmaFaulted.NodeOrdinal];

                /* Everything before the faulting packet made it */
                VidSchpAdvanceFence(Node, Data->DmaFaulted.FaultedFenceId - 1);
                InterlockedExchange(&Node->FaultStatus,
                                    NT_SUCCESS(Data->DmaFaulted.Status) ?
                                        STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE :
                                        Data->DmaFaulted.Status);
                InterlockedExchange(&Node->FaultPending, 1);
            }
            break;

        case DXGK_INTERRUPT_DMA_PREEMPTED:
            /* Nothing asks for preemption yet */
        default:
            break;
    }
}

BOOLEAN
VidSchQueueDpc(
    _In_ PVIDSCH_ADAPTER Adapter)
{
    return KeInsertQueueDpc(&Adapter->Dpc, NULL, NULL);
}

/* ADAPTERS *******************************************************************/

NTSTATUS
VidSchCreateAdapter(
    _In_ const RXGK_KMD_FUNCTIONS *Kmd,
    _Out_ PVIDSCH_ADAPTER *OutAdapter)
{
    PVIDSCH_ADAPTER Adapter;
    LARGE_INTEGER Frequency, Due;
    ULONG i, Band;

    *OutAdapter = NULL;

    if (Kmd->Size != sizeof(RXGK_KMD_FUNCTIONS) ||
        Kmd->Version != RXGK_KMD_INTERFACE_VERSION)
    {
        DPRINT1("VIDSCH: driver speaks %lx/%lu, this is %lx/%lu\n",
                Kmd->Version, Kmd->Size, RXGK_KMD_INTERFACE_VERSION, (ULONG)sizeof(RXGK_KMD_FUNCTIONS));
        return STATUS_REVISION_MISMATCH;
    }

    if (Kmd->NodeCount == 0 || Kmd->NodeCount > RXGK_MAX_NODES ||
        !Kmd->SubmitCommand || !Kmd->ResetEngine || !Kmd->QueryCurrentFence)
    {
        return STATUS_INVALID_PARAMETER;
    }

    for (i = 0; i < Kmd->NodeCount; i++)
    {
        if (Kmd->Nodes[i].MaxInFlight == 0)
            return STATUS_INVALID_PARAMETER;
    }

    Adapter = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Adapter), VIDSCH_TAG);
    if (!Adapter)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Adapter, sizeof(*Adapter));
    KeInitializeSpinLock(&Adapter->Lock);
    Adapter->RefCount = 1;
    Adapter->Kmd = *Kmd;
    Adapter->Kmd.Description[RTL_NUMBER_OF(Adapter->Kmd.Description) - 1] = UNICODE_NULL;
    Adapter->NodeCount = Kmd->NodeCount;
    InitializeListHead(&Adapter->ContextList);
    KeInitializeEvent(&Adapter->DrainedEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&Adapter->ResetIdleEvent, NotificationEvent, TRUE);
    KeInitializeDpc(&Adapter->Dpc, VidSchpDpc, Adapter);
    KeInitializeDpc(&Adapter->WatchdogDpc, VidSchpWatchdogDpc, Adapter);
    KeInitializeTimerEx(&Adapter->WatchdogTimer, NotificationTimer);
    ExInitializeWorkItem(&Adapter->ResetWorkItem, VidSchpResetWorker, Adapter);

    KeQueryPerformanceCounter(&Frequency);
    Adapter->QpcFrequency = Frequency.QuadPart;
    Adapter->TdrDelayQpc = Frequency.QuadPart * VidSchConfig.TdrDelay;
    Adapter->StarvationQpc = (Frequency.QuadPart * VIDSCH_STARVATION_MS) / 1000;

    for (i = 0; i < Adapter->NodeCount; i++)
    {
        PVIDSCH_NODE Node = &Adapter->Node[i];

        Node->Adapter = Adapter;
        Node->Ordinal = i;
        Node->Info = Kmd->Nodes[i];
        Node->Info.Name[RTL_NUMBER_OF(Node->Info.Name) - 1] = UNICODE_NULL;
        for (Band = 0; Band < RTL_NUMBER_OF(Node->LogName) - 1 && Node->Info.Name[Band]; Band++)
            Node->LogName[Band] = (Node->Info.Name[Band] < 0x80) ? (CHAR)Node->Info.Name[Band] : '?';
        Node->LogName[Band] = ANSI_NULL;
        Node->HwLimit = Kmd->Nodes[i].MaxInFlight;
        for (Band = 0; Band < VIDSCH_BANDS; Band++)
            InitializeListHead(&Node->Band[Band]);
        InitializeListHead(&Node->HwQueue);
        Node->WindowStartQpc.QuadPart = VidSchpNow();
    }

    Due.QuadPart = -10000LL * VIDSCH_WATCHDOG_MS;
    KeSetTimerEx(&Adapter->WatchdogTimer, Due, VIDSCH_WATCHDOG_MS, &Adapter->WatchdogDpc);

    DPRINT1("VIDSCH: adapter '%S' (%04x:%04x), %lu node(s)\n",
            Adapter->Kmd.Description, Kmd->VendorId, Kmd->DeviceId, Adapter->NodeCount);
    for (i = 0; i < Adapter->NodeCount; i++)
    {
        DPRINT1("VIDSCH:   node %lu '%S', type %d, %lu in flight\n",
                i, Adapter->Node[i].Info.Name, Adapter->Node[i].Info.Type, Adapter->Node[i].HwLimit);
    }

    VidSchpAccelAttach(Adapter);

    *OutAdapter = Adapter;
    return STATUS_SUCCESS;
}

VOID
VidSchStopAdapter(
    _In_ PVIDSCH_ADAPTER Adapter)
{
    LARGE_INTEGER Timeout;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;
    NTSTATUS Status;
    LONGLONG Now;
    ULONG i;

    PAGED_CODE();

    /* win32k lets go of the copy engine first, while the nodes still run */
    VidSchpAccelDetach(Adapter);

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    if (Adapter->Stopped || Adapter->Stopping)
    {
        KeReleaseSpinLock(&Adapter->Lock, OldIrql);
        return;
    }

    Adapter->Stopping = TRUE;
    Now = VidSchpNow();
    for (Entry = Adapter->ContextList.Flink; Entry != &Adapter->ContextList; Entry = Entry->Flink)
    {
        VidSchpCancelQueued(CONTAINING_RECORD(Entry, VIDSCH_CONTEXT, AdapterLink),
                            STATUS_DEVICE_REMOVED,
                            Now);
    }
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    /* What is on the engines finishes, or the watchdog has it reset */
    Timeout.QuadPart = -10000000LL * (2 * (LONGLONG)VidSchConfig.TdrDelay + 2);
    Status = KeWaitForSingleObject(&Adapter->DrainedEvent, Executive, KernelMode, FALSE, &Timeout);

    /* From here on neither the DPC nor the watchdog touch the nodes */
    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    Adapter->Stopped = TRUE;
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    KeCancelTimer(&Adapter->WatchdogTimer);
    KeFlushQueuedDpcs();
    KeWaitForSingleObject(&Adapter->ResetIdleEvent, Executive, KernelMode, FALSE, NULL);

    if (Status == STATUS_TIMEOUT || Adapter->HwPackets)
    {
        /* TDR is off or the engines do not report: take them down by hand */
        DPRINT1("VIDSCH: '%S' does not drain, resetting its nodes\n", Adapter->Kmd.Description);
        for (i = 0; i < Adapter->NodeCount; i++)
            Adapter->Kmd.ResetEngine(Adapter->Kmd.AdapterContext, i);

        KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
        Now = VidSchpNow();
        for (i = 0; i < Adapter->NodeCount; i++)
        {
            Adapter->Node[i].Dead = TRUE;
            VidSchpRecoverNode(&Adapter->Node[i], Now);
        }
        KeReleaseSpinLock(&Adapter->Lock, OldIrql);
    }

    DPRINT1("VIDSCH: adapter '%S' stopped\n", Adapter->Kmd.Description);
}

VOID
VidSchCloseAdapter(
    _In_ PVIDSCH_ADAPTER Adapter)
{
    PAGED_CODE();

    VidSchStopAdapter(Adapter);

    /* Contexts still open keep the memory until they go */
    VidSchpDereferenceAdapter(Adapter);
}

/* CONTEXTS *******************************************************************/

NTSTATUS
VidSchCreateContext(
    _In_ PVIDSCH_ADAPTER Adapter,
    _In_ UINT NodeOrdinal,
    _In_ INT Priority,
    _Out_ PVIDSCH_CONTEXT *OutContext)
{
    PVIDSCH_CONTEXT Context;
    KIRQL OldIrql;

    *OutContext = NULL;

    if (NodeOrdinal >= Adapter->NodeCount)
        return STATUS_INVALID_PARAMETER;

    Context = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Context), VIDSCH_TAG);
    if (!Context)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Context, sizeof(*Context));
    Context->Adapter = Adapter;
    Context->Node = &Adapter->Node[NodeOrdinal];
    Context->Priority = VidSchpClampPriority(Priority);
    Context->Fault = STATUS_SUCCESS;
    InitializeListHead(&Context->Queue);
    KeInitializeEvent(&Context->IdleEvent, NotificationEvent, TRUE);

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    if (Adapter->Stopping)
    {
        KeReleaseSpinLock(&Adapter->Lock, OldIrql);
        ExFreePoolWithTag(Context, VIDSCH_TAG);
        return STATUS_DEVICE_REMOVED;
    }
    InsertTailList(&Adapter->ContextList, &Context->AdapterLink);
    InterlockedIncrement(&Adapter->RefCount);
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    *OutContext = Context;
    return STATUS_SUCCESS;
}

VOID
VidSchDestroyContext(
    _In_ PVIDSCH_CONTEXT Context)
{
    PVIDSCH_ADAPTER Adapter = Context->Adapter;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    Context->Destroying = TRUE;
    VidSchpCancelQueued(Context, STATUS_CANCELLED, VidSchpNow());
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    /* Packets on the engine cannot be called back: wait for them (TDR bounds it) */
    KeWaitForSingleObject(&Context->IdleEvent, Executive, KernelMode, FALSE, NULL);

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    RemoveEntryList(&Context->AdapterLink);
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    ExFreePoolWithTag(Context, VIDSCH_TAG);
    VidSchpDereferenceAdapter(Adapter);
}

NTSTATUS
VidSchSetContextPriority(
    _In_ PVIDSCH_CONTEXT Context,
    _In_ INT Priority)
{
    PVIDSCH_ADAPTER Adapter = Context->Adapter;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);

    Context->Priority = VidSchpClampPriority(Priority);
    if (Context->Ready)
    {
        /* Same wait time, other band */
        RemoveEntryList(&Context->ReadyLink);
        InsertTailList(&Context->Node->Band[VidSchpBand(Context->Priority)], &Context->ReadyLink);
    }

    KeReleaseSpinLock(&Adapter->Lock, OldIrql);
    return STATUS_SUCCESS;
}

INT
VidSchGetContextPriority(
    _In_ PVIDSCH_CONTEXT Context)
{
    return Context->Priority;
}

NTSTATUS
VidSchGetContextFault(
    _In_ PVIDSCH_CONTEXT Context)
{
    PVIDSCH_ADAPTER Adapter = Context->Adapter;
    NTSTATUS Status;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    Status = Context->Fault;
    if (NT_SUCCESS(Status) && Context->Node->Dead)
        Status = STATUS_DEVICE_HARDWARE_ERROR;
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    return Status;
}

NTSTATUS
VidSchSubmit(
    _In_ PVIDSCH_CONTEXT Context,
    _In_ const RXGK_DMA_BUFFER *Buffer,
    _Inout_opt_ PRXGK_PACKET_COMPLETION Completion)
{
    PVIDSCH_ADAPTER Adapter = Context->Adapter;
    PVIDSCH_PACKET Packet;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;
    LONGLONG Now;

    if (!Buffer || !Buffer->Length)
        return STATUS_INVALID_PARAMETER;

    Packet = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Packet), VIDSCH_TAG);
    if (!Packet)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Packet, sizeof(*Packet));
    Packet->Context = Context;
    Packet->Buffer = *Buffer;
    Packet->Completion = Completion;

    Now = VidSchpNow();
    if (Completion)
    {
        KeInitializeEvent(&Completion->Event, NotificationEvent, FALSE);
        Completion->Status = STATUS_PENDING;
        Completion->FenceId = 0;
        Completion->ResetCount = 0;
        Completion->QueuedQpc.QuadPart = Now;
        Completion->SubmittedQpc.QuadPart = 0;
        Completion->CompletedQpc.QuadPart = 0;
    }

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);

    if (Context->Destroying)
        Status = STATUS_INVALID_PARAMETER;
    else if (!NT_SUCCESS(Context->Fault))
        Status = Context->Fault;
    else if (Adapter->Stopping)
        Status = STATUS_DEVICE_REMOVED;
    else if (Context->Node->Dead)
        Status = STATUS_DEVICE_HARDWARE_ERROR;

    if (!NT_SUCCESS(Status))
    {
        KeReleaseSpinLock(&Adapter->Lock, OldIrql);
        ExFreePoolWithTag(Packet, VIDSCH_TAG);
        if (Completion)
        {
            /* Nobody waits forever on a packet that never got in */
            Completion->Status = Status;
            KeSetEvent(&Completion->Event, IO_NO_INCREMENT, FALSE);
        }
        return Status;
    }

    Packet->Sequence = ++Context->SubmittedSeq;
    InsertTailList(&Context->Queue, &Packet->Link);
    Context->Queued++;
    KeClearEvent(&Context->IdleEvent);

    VidSchpEnterReady(Context, Now);
    VidSchpPump(Context->Node, Now);

    KeReleaseSpinLock(&Adapter->Lock, OldIrql);
    return STATUS_SUCCESS;
}

NTSTATUS
VidSchWaitForIdle(
    _In_ PVIDSCH_CONTEXT Context,
    _In_ ULONG TimeoutMs)
{
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -10000LL * TimeoutMs;
    return KeWaitForSingleObject(&Context->IdleEvent, Executive, KernelMode, FALSE,
                                 TimeoutMs ? &Timeout : NULL);
}

/* REGISTRATION ***************************************************************/

static
VOID
NTAPI
VidSchpKmdNotifyInterrupt(
    _In_ PVOID Adapter,
    _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA *Data)
{
    VidSchNotifyInterrupt(Adapter, Data);
}

static
BOOLEAN
NTAPI
VidSchpKmdQueueDpc(
    _In_ PVOID Adapter)
{
    return VidSchQueueDpc(Adapter);
}

static
NTSTATUS
NTAPI
VidSchpKmdCreateContext(
    _In_ PVOID Adapter,
    _In_ UINT NodeOrdinal,
    _In_ INT Priority,
    _Out_ PVOID *Context)
{
    return VidSchCreateContext(Adapter, NodeOrdinal, Priority, (PVIDSCH_CONTEXT *)Context);
}

static
VOID
NTAPI
VidSchpKmdDestroyContext(
    _In_ PVOID Context)
{
    VidSchDestroyContext(Context);
}

static
NTSTATUS
NTAPI
VidSchpKmdSetContextPriority(
    _In_ PVOID Context,
    _In_ INT Priority)
{
    return VidSchSetContextPriority(Context, Priority);
}

static
NTSTATUS
NTAPI
VidSchpKmdSubmit(
    _In_ PVOID Context,
    _In_ const RXGK_DMA_BUFFER *Buffer,
    _Inout_opt_ PRXGK_PACKET_COMPLETION Completion)
{
    return VidSchSubmit(Context, Buffer, Completion);
}

static
NTSTATUS
NTAPI
VidSchpKmdWaitForIdle(
    _In_ PVOID Context,
    _In_ ULONG TimeoutMs)
{
    return VidSchWaitForIdle(Context, TimeoutMs);
}

static
VOID
NTAPI
VidSchpKmdStopAdapter(
    _In_ PVOID Adapter)
{
    VidSchStopAdapter(Adapter);
}

static
VOID
NTAPI
VidSchpKmdCloseAdapter(
    _In_ PVOID Adapter)
{
    VidSchCloseAdapter(Adapter);
}

NTSTATUS
VidSchRegisterKmd(
    _Inout_ PRXGK_KMD_REGISTRATION Registration)
{
    PRXGK_SCHEDULER_INTERFACE Scheduler = &Registration->Scheduler;
    PVIDSCH_ADAPTER Adapter;
    NTSTATUS Status;

    Status = VidSchCreateAdapter(&Registration->Kmd, &Adapter);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlZeroMemory(Scheduler, sizeof(*Scheduler));
    Scheduler->Size = sizeof(*Scheduler);
    Scheduler->Version = RXGK_KMD_INTERFACE_VERSION;
    Scheduler->Adapter = Adapter;
    Scheduler->NotifyInterrupt = VidSchpKmdNotifyInterrupt;
    Scheduler->QueueDpc = VidSchpKmdQueueDpc;
    Scheduler->CreateContext = VidSchpKmdCreateContext;
    Scheduler->DestroyContext = VidSchpKmdDestroyContext;
    Scheduler->SetContextPriority = VidSchpKmdSetContextPriority;
    Scheduler->Submit = VidSchpKmdSubmit;
    Scheduler->WaitForIdle = VidSchpKmdWaitForIdle;
    Scheduler->StopAdapter = VidSchpKmdStopAdapter;
    Scheduler->CloseAdapter = VidSchpKmdCloseAdapter;

    return STATUS_SUCCESS;
}

/* PRESENT ACCELERATION *******************************************************/

/*
 * win32k binds its primary once AccelQuery shows an accelerator and presents
 * through it from then on. The generation tells it whether its binding is
 * still the one of the current accelerator. A call holds the rundown, so the
 * driver cannot go while it is in there: StopAdapter detaches first, waits
 * for the call under way (the engines still run at that point) and unbinds.
 */

static
VOID
VidSchpAccelInitialize(VOID)
{
    KeInitializeSpinLock(&VidSchAccel.Lock);
    ExInitializeFastMutex(&VidSchAccel.StateLock);
    ExInitializeFastMutex(&VidSchAccel.CallLock);
    VidSchAccel.Adapter = NULL;
    VidSchAccel.Generation = 1;

    /* Closed until an accelerator comes: nothing holds it, the wait is immediate */
    ExInitializeRundownProtection(&VidSchAccel.Rundown);
    ExWaitForRundownProtectionRelease(&VidSchAccel.Rundown);
}

static
VOID
VidSchpAccelAttach(
    _In_ PVIDSCH_ADAPTER Adapter)
{
    BOOLEAN Attached = FALSE;
    ULONG Generation = 0;
    KIRQL OldIrql;

    PAGED_CODE();

    if (!Adapter->Kmd.BindPrimary || !Adapter->Kmd.PresentBlt || !Adapter->Kmd.UnbindPrimary)
        return;

    ExAcquireFastMutex(&VidSchAccel.StateLock);

    /* Adapter changes under StateLock only */
    if (!VidSchAccel.Adapter)
    {
        /* Pageable here: not under the spin lock. The detach before waited its rundown out */
        ExReInitializeRundownProtection(&VidSchAccel.Rundown);

        KeAcquireSpinLock(&VidSchAccel.Lock, &OldIrql);
        VidSchAccel.Adapter = Adapter;
        if (++VidSchAccel.Generation == 0)
            VidSchAccel.Generation = 1;
        Generation = VidSchAccel.Generation;
        KeReleaseSpinLock(&VidSchAccel.Lock, OldIrql);

        Attached = TRUE;
    }

    ExReleaseFastMutex(&VidSchAccel.StateLock);

    if (Attached)
        DPRINT1("VIDSCH: '%S' accelerates the present (generation %lu)\n",
                Adapter->Kmd.Description, Generation);
}

static
VOID
VidSchpAccelDetach(
    _In_ PVIDSCH_ADAPTER Adapter)
{
    BOOLEAN Mine;
    KIRQL OldIrql;

    PAGED_CODE();

    ExAcquireFastMutex(&VidSchAccel.StateLock);

    KeAcquireSpinLock(&VidSchAccel.Lock, &OldIrql);
    Mine = (VidSchAccel.Adapter == Adapter);
    if (Mine)
    {
        VidSchAccel.Adapter = NULL;
        if (++VidSchAccel.Generation == 0)
            VidSchAccel.Generation = 1;
    }
    KeReleaseSpinLock(&VidSchAccel.Lock, OldIrql);

    if (Mine)
    {
        /* No new calls from here on; the one under way finishes on running engines */
        ExWaitForRundownProtectionRelease(&VidSchAccel.Rundown);

        ExAcquireFastMutex(&VidSchAccel.CallLock);
        Adapter->Kmd.UnbindPrimary(Adapter->Kmd.AdapterContext);
        ExReleaseFastMutex(&VidSchAccel.CallLock);

        DPRINT1("VIDSCH: '%S' no longer accelerates the present\n", Adapter->Kmd.Description);
    }

    ExReleaseFastMutex(&VidSchAccel.StateLock);
}

/* Takes the rundown and the call lock if Generation (0: any) is the current one */
static
PVIDSCH_ADAPTER
VidSchpAccelEnter(
    _In_ ULONG Generation,
    _Out_opt_ PULONG CurrentGeneration)
{
    PVIDSCH_ADAPTER Adapter = NULL;
    KIRQL OldIrql;

    if (!ExAcquireRundownProtection(&VidSchAccel.Rundown))
        return NULL;

    KeAcquireSpinLock(&VidSchAccel.Lock, &OldIrql);
    if (VidSchAccel.Adapter && (!Generation || Generation == VidSchAccel.Generation))
    {
        Adapter = VidSchAccel.Adapter;
        if (CurrentGeneration)
            *CurrentGeneration = VidSchAccel.Generation;
    }
    KeReleaseSpinLock(&VidSchAccel.Lock, OldIrql);

    if (!Adapter)
    {
        ExReleaseRundownProtection(&VidSchAccel.Rundown);
        return NULL;
    }

    ExAcquireFastMutex(&VidSchAccel.CallLock);
    return Adapter;
}

static
VOID
VidSchpAccelLeave(VOID)
{
    ExReleaseFastMutex(&VidSchAccel.CallLock);
    ExReleaseRundownProtection(&VidSchAccel.Rundown);
}

ULONG
NTAPI
VidSchAccelQuery(VOID)
{
    ULONG Generation;
    KIRQL OldIrql;

    KeAcquireSpinLock(&VidSchAccel.Lock, &OldIrql);
    Generation = VidSchAccel.Adapter ? VidSchAccel.Generation : 0;
    KeReleaseSpinLock(&VidSchAccel.Lock, OldIrql);

    return Generation;
}

/*
 * D3DKMTQueryStatistics of the hardware adapter behind the present: how long
 * each node had work on it, in 100 ns units. Index past the last node: just
 * the count and the name.
 */
NTSTATUS
VidSchQueryNodeTime(
    _In_ ULONG NodeIndex,
    _Out_ PULONG NodeCount,
    _Out_ PLONGLONG RunningTime,
    _Out_writes_opt_(Chars) PWCHAR Description,
    _In_ ULONG Chars)
{
    PVIDSCH_ADAPTER Adapter;
    LONGLONG Busy = 0, Frequency = 1;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    *NodeCount = 0;
    *RunningTime = 0;
    if (Description && Chars)
        Description[0] = UNICODE_NULL;

    if (!ExAcquireRundownProtection(&VidSchAccel.Rundown))
        return STATUS_DEVICE_NOT_READY;

    KeAcquireSpinLock(&VidSchAccel.Lock, &OldIrql);
    Adapter = VidSchAccel.Adapter;
    KeReleaseSpinLock(&VidSchAccel.Lock, OldIrql);

    if (!Adapter)
    {
        ExReleaseRundownProtection(&VidSchAccel.Rundown);
        return STATUS_DEVICE_NOT_READY;
    }

    KeAcquireSpinLock(&Adapter->Lock, &OldIrql);
    *NodeCount = Adapter->NodeCount;
    if (NodeIndex < Adapter->NodeCount)
    {
        PVIDSCH_NODE Node = &Adapter->Node[NodeIndex];

        Busy = Node->BusyQpc;
        if (Node->HwDepth)
            Busy += VidSchpNow() - Node->BusySinceQpc;
    }
    else if (NodeIndex != MAXULONG)
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    Frequency = Adapter->QpcFrequency;
    KeReleaseSpinLock(&Adapter->Lock, OldIrql);

    if (Description && Chars)
        RtlStringCchCopyW(Description, Chars, Adapter->Kmd.Description);

    ExReleaseRundownProtection(&VidSchAccel.Rundown);

    /* Seconds and the rest apart: no overflow for years of busy time */
    *RunningTime = (Busy / Frequency) * 10000000 + ((Busy % Frequency) * 10000000) / Frequency;
    return Status;
}

NTSTATUS
NTAPI
VidSchAccelBindPrimary(
    _In_ const RXGK_PRIMARY_DESC *Desc,
    _Out_ PULONG Generation)
{
    PVIDSCH_ADAPTER Adapter;
    NTSTATUS Status;
    ULONG Current = 0;

    PAGED_CODE();

    *Generation = 0;

    if (!Desc || Desc->Size != sizeof(*Desc))
        return STATUS_INVALID_PARAMETER;

    Adapter = VidSchpAccelEnter(0, &Current);
    if (!Adapter)
        return STATUS_DEVICE_REMOVED;

    Status = Adapter->Kmd.BindPrimary(Adapter->Kmd.AdapterContext, Desc);
    DPRINT1("VIDSCH: primary %lux%lu to '%S': 0x%lx\n",
            Desc->Width, Desc->Height, Adapter->Kmd.Description, Status);
    VidSchpAccelLeave();

    if (NT_SUCCESS(Status))
        *Generation = Current;

    return Status;
}

NTSTATUS
NTAPI
VidSchAccelPresentBlt(
    _In_ ULONG Generation,
    _In_ ULONG Count,
    _In_reads_(Count) const RECTL *Rects)
{
    PVIDSCH_ADAPTER Adapter;
    NTSTATUS Status;

    if (!Generation || !Count || !Rects)
        return STATUS_INVALID_PARAMETER;

    Adapter = VidSchpAccelEnter(Generation, NULL);
    if (!Adapter)
        return STATUS_DEVICE_REMOVED;

    Status = Adapter->Kmd.PresentBlt(Adapter->Kmd.AdapterContext, Count, Rects);
    VidSchpAccelLeave();
    return Status;
}

VOID
NTAPI
VidSchAccelUnbindPrimary(
    _In_ ULONG Generation)
{
    PVIDSCH_ADAPTER Adapter;

    PAGED_CODE();

    /* A stale generation: the detach unbound it already */
    if (!Generation)
        return;

    Adapter = VidSchpAccelEnter(Generation, NULL);
    if (!Adapter)
        return;

    Adapter->Kmd.UnbindPrimary(Adapter->Kmd.AdapterContext);
    VidSchpAccelLeave();
}

/* INITIALIZATION *************************************************************/

NTSTATUS
VidSchInitialize(VOID)
{
    RTL_QUERY_REGISTRY_TABLE Table[5];
    ULONG DefaultLevel = VIDSCH_TDR_LEVEL_RECOVER;
    ULONG DefaultDelay = VIDSCH_TDR_DELAY_DEFAULT;
    ULONG DefaultCount = VIDSCH_TDR_LIMIT_COUNT;
    ULONG DefaultTime = VIDSCH_TDR_LIMIT_TIME;

    VidSchConfig.TdrLevel = DefaultLevel;
    VidSchConfig.TdrDelay = DefaultDelay;
    VidSchConfig.TdrLimitCount = DefaultCount;
    VidSchConfig.TdrLimitTime = DefaultTime;

    VidSchpAccelInitialize();

    /* The TDR values where Windows documents them */
    RtlZeroMemory(Table, sizeof(Table));
    Table[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[0].Name = L"TdrLevel";
    Table[0].EntryContext = &VidSchConfig.TdrLevel;
    Table[0].DefaultType = REG_DWORD;
    Table[0].DefaultData = &DefaultLevel;
    Table[0].DefaultLength = sizeof(ULONG);
    Table[1].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[1].Name = L"TdrDelay";
    Table[1].EntryContext = &VidSchConfig.TdrDelay;
    Table[1].DefaultType = REG_DWORD;
    Table[1].DefaultData = &DefaultDelay;
    Table[1].DefaultLength = sizeof(ULONG);
    Table[2].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[2].Name = L"TdrLimitCount";
    Table[2].EntryContext = &VidSchConfig.TdrLimitCount;
    Table[2].DefaultType = REG_DWORD;
    Table[2].DefaultData = &DefaultCount;
    Table[2].DefaultLength = sizeof(ULONG);
    Table[3].Flags = RTL_QUERY_REGISTRY_DIRECT;
    Table[3].Name = L"TdrLimitTime";
    Table[3].EntryContext = &VidSchConfig.TdrLimitTime;
    Table[3].DefaultType = REG_DWORD;
    Table[3].DefaultData = &DefaultTime;
    Table[3].DefaultLength = sizeof(ULONG);
    RtlQueryRegistryValues(RTL_REGISTRY_CONTROL | RTL_REGISTRY_OPTIONAL,
                           L"GraphicsDrivers", Table, NULL, NULL);

    /* TdrLevelBugcheck and TdrLevelRecoverVGA recover here too: no bugcheck */
    if (VidSchConfig.TdrDelay == 0 || VidSchConfig.TdrDelay > 600)
        VidSchConfig.TdrDelay = DefaultDelay;
    if (VidSchConfig.TdrLimitCount == 0)
        VidSchConfig.TdrLimitCount = DefaultCount;
    if (VidSchConfig.TdrLimitTime == 0)
        VidSchConfig.TdrLimitTime = DefaultTime;

    DPRINT1("VIDSCH: TdrLevel %lu, TdrDelay %lu s, TdrLimit %lu in %lu s\n",
            VidSchConfig.TdrLevel, VidSchConfig.TdrDelay, VidSchConfig.TdrLimitCount,
            VidSchConfig.TdrLimitTime);

    return STATUS_SUCCESS;
}
