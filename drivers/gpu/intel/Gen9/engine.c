/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Render and blitter engines in execlist mode
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "gen9.h"

#define NDEBUG
#include <debug.h>

/*
 * Each engine runs one logical ring context of the kernel. A packet from the
 * scheduler becomes a few commands in the ring of that context:
 *
 *   invalidate (TLBs, read caches)
 *   MI_BATCH_BUFFER_START of the DMA buffer, from the GGTT (a privileged batch)
 *   flush, then write the fence to the status page (the "breadcrumb")
 *   MI_USER_INTERRUPT
 *
 * The same sequences as i915 emits for gen9 (gen8_emit_flush_*,
 * gen8_emit_fini_breadcrumb_*).
 *
 * The context goes into ELSP port 0 only while the engine is idle. New
 * packets that come while it runs wait in the ring, and the context goes in
 * again with the new tail once the context status buffer reports it out.
 * That costs a short gap between packets but never resubmits a running
 * context (no lite restore, none of its workarounds).
 *
 * The context is always loaded with the engine state restore inhibited: it is
 * a kernel context that keeps no 3D or media state, every batch it runs sets
 * up what it needs.
 */

/* How many packets the scheduler may have on one engine */
#define GEN9_NODE_IN_FLIGHT         8

C_ASSERT(GEN9_NODE_IN_FLIGHT <= GEN9_MAX_IN_FLIGHT);

typedef struct _GEN9_ENGINE_INFO
{
    PCSTR Name;
    PCWSTR NodeName;
    RXGK_NODE_TYPE NodeType;
    ULONG Base;
    ULONG IrqShift;
    ULONG ResetDomain;
    BOOLEAN IsRender;
} GEN9_ENGINE_INFO;

static const GEN9_ENGINE_INFO Gen9EngineInfo[GEN9_ENGINE_COUNT] =
{
    { "RCS", L"RCS", RxgkNodeRender, GEN9_RENDER_RING_BASE, GEN9_RCS_IRQ_SHIFT, GEN9_GRDOM_RENDER, TRUE },
    { "BCS", L"BCS", RxgkNodeCopy,   GEN9_BLT_RING_BASE,    GEN9_BCS_IRQ_SHIFT, GEN9_GRDOM_BLT,    FALSE },
};

/* RESET **********************************************************************/

static
VOID
Gen9EngineStopCs(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;

    Gen9Write(Adapter, GEN9_RING_MI_MODE(Engine->Base), GEN9_MASKED_ENABLE(GEN9_MI_MODE_STOP_RING));
    if (!Gen9WaitFor(Adapter, GEN9_RING_MI_MODE(Engine->Base), GEN9_MI_MODE_IDLE, GEN9_MI_MODE_IDLE, 1000))
        DPRINT1("Gen9: %s does not stop (head 0x%lx)\n", Engine->Name,
                Gen9Read(Adapter, GEN9_RING_HEAD(Engine->Base)));
}

/* gen8_engine_reset_prepare of i915 */
static
BOOLEAN
Gen9EngineResetPrepare(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;
    ULONG Reg = GEN9_RING_RESET_CTL(Engine->Base);
    ULONG Ctl = Gen9Read(Adapter, Reg);

    if (Ctl & GEN9_RESET_CTL_CAT_ERROR)
    {
        /* A catastrophic error skips the handshake (HAS#396813), the hardware clears it */
        DPRINT1("Gen9: %s is in catastrophic error (RESET_CTL 0x%lx)\n", Engine->Name, Ctl);
        Gen9Write(Adapter, Reg, GEN9_MASKED_ENABLE(GEN9_RESET_CTL_CAT_ERROR));
        return Gen9WaitFor(Adapter, Reg, GEN9_RESET_CTL_CAT_ERROR, 0, 700);
    }

    if (Ctl & GEN9_RESET_CTL_READY_TO_RESET)
        return TRUE;

    Gen9Write(Adapter, Reg, GEN9_MASKED_ENABLE(GEN9_RESET_CTL_REQUEST_RESET));
    return Gen9WaitFor(Adapter, Reg, GEN9_RESET_CTL_READY_TO_RESET, GEN9_RESET_CTL_READY_TO_RESET, 700);
}

/* Engine reset of the GT: stop, ask, reset the domain, let go */
static
NTSTATUS
Gen9EngineHwReset(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;
    ULONG Reg = GEN9_RING_RESET_CTL(Engine->Base);
    BOOLEAN Ready, Done;

    Gen9EngineStopCs(Engine);

    Ready = Gen9EngineResetPrepare(Engine);
    if (!Ready)
    {
        /*
         * One more try, then the reset goes ahead anyway: a corrupted context
         * is better than an engine that never comes back (i915 does the same
         * on its second attempt).
         */
        Gen9Write(Adapter, Reg, GEN9_MASKED_DISABLE(GEN9_RESET_CTL_REQUEST_RESET));
        KeStallExecutionProcessor(10);
        Ready = Gen9EngineResetPrepare(Engine);
        if (!Ready)
            DPRINT1("Gen9: %s not ready to reset (0x%lx), resetting anyway\n",
                    Engine->Name, Gen9Read(Adapter, Reg));
    }

    Gen9Write(Adapter, GEN9_GDRST, Engine->ResetDomain);
    Done = Gen9WaitFor(Adapter, GEN9_GDRST, Engine->ResetDomain, 0, 500);

    Gen9Write(Adapter, Reg, GEN9_MASKED_DISABLE(GEN9_RESET_CTL_REQUEST_RESET));

    if (!Done)
    {
        DPRINT1("Gen9: %s reset does not complete (GDRST 0x%lx)\n",
                Engine->Name, Gen9Read(Adapter, GEN9_GDRST));
        return STATUS_IO_TIMEOUT;
    }

    return STATUS_SUCCESS;
}

/* EXECLIST MODE **************************************************************/

static
ULONG
Gen9ContextControl(VOID)
{
    /*
     * No synchronous context switches, no engine state to restore, saving
     * allowed, no resource streamer: what i915 writes for a context that has
     * no saved state yet.
     */
    return GEN9_MASKED_ENABLE(GEN9_CTX_CTRL_INHIBIT_SYN_CTX_SWITCH |
                              GEN9_CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT) |
           GEN9_MASKED_DISABLE(GEN9_CTX_CTRL_ENGINE_CTX_SAVE_INHIBIT |
                               GEN9_CTX_CTRL_RS_CTX_ENABLE);
}

static
VOID
Gen9EngineStartHw(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;
    ULONG Base = Engine->Base;
    ULONG Esr;

    /* No status page writes for interrupts */
    Gen9Write(Adapter, GEN9_RING_HWSTAM(Base), 0xFFFFFFFF);

    Gen9Write(Adapter, GEN9_RING_MODE(Base), GEN9_MASKED_ENABLE(GEN9_GFX_RUN_LIST_ENABLE));
    Gen9Write(Adapter, GEN9_RING_MI_MODE(Base), GEN9_MASKED_DISABLE(GEN9_MI_MODE_STOP_RING));
    Gen9Write(Adapter, GEN9_RING_HWS_PGA(Base), Engine->Hwsp.GttOffset);
    (VOID)Gen9Read(Adapter, GEN9_RING_HWS_PGA(Base));

    /* Both CSB pointers on the last entry: the first event lands in entry 0 */
    Gen9Write(Adapter, GEN9_RING_CONTEXT_STATUS_PTR(Base),
              0xFFFF0000 | ((GEN9_CSB_ENTRIES - 1) << 8) | (GEN9_CSB_ENTRIES - 1));
    (VOID)Gen9Read(Adapter, GEN9_RING_CONTEXT_STATUS_PTR(Base));
    Engine->CsbHead = GEN9_CSB_ENTRIES - 1;

    /* Old errors away, then only invalid instructions report (CP_PRIV fires for benign cases) */
    Gen9Write(Adapter, GEN9_RING_EMR(Base), 0xFFFFFFFF);
    Gen9Write(Adapter, GEN9_RING_EIR(Base), 0xFFFFFFFF);
    Esr = Gen9Read(Adapter, GEN9_RING_ESR(Base));
    if (Esr)
        DPRINT1("Gen9: %s starts with error status 0x%lx\n", Engine->Name, Esr);
    Gen9Write(Adapter, GEN9_RING_EMR(Base), ~GEN9_ERROR_INSTRUCTION);

    Gen9Write(Adapter, GEN9_RING_IMR(Base), ~GEN9_ENGINE_IRQS);
    (VOID)Gen9Read(Adapter, GEN9_RING_IMR(Base));
}

/* The register state page of the logical ring context, all of it fresh */
static
VOID
Gen9EngineInitContext(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;
    PULONG Regs = Engine->RegState;
    ULONG Base = Engine->Base;
    ULONG n;

#define GEN9_CTX_SET(Index, Register, Value)    \
    do {                                        \
        Regs[(Index)] = (Register);             \
        Regs[(Index) + 1] = (Value);            \
    } while (0)

    RtlZeroMemory(Engine->Context.Cpu, Engine->Context.Size);

    /* Gen9 has 14 registers in the first group on every engine */
    Regs[GEN9_CTX_LRI_HEADER_0] = GEN9_MI_LOAD_REGISTER_IMM(14) | GEN9_MI_LRI_FORCE_POSTED;
    GEN9_CTX_SET(GEN9_CTX_CONTEXT_CONTROL, GEN9_RING_CONTEXT_CONTROL(Base), Gen9ContextControl());
    GEN9_CTX_SET(GEN9_CTX_RING_HEAD, GEN9_RING_HEAD(Base), Engine->RingTail);
    GEN9_CTX_SET(GEN9_CTX_RING_TAIL, GEN9_RING_TAIL(Base), Engine->RingTail);
    GEN9_CTX_SET(GEN9_CTX_RING_START, GEN9_RING_START(Base), Engine->Ring.GttOffset);
    GEN9_CTX_SET(GEN9_CTX_RING_CTL, GEN9_RING_CTL(Base), GEN9_RING_CTL_SIZE(GEN9_RING_SIZE) | GEN9_RING_VALID);
    GEN9_CTX_SET(GEN9_CTX_BB_HEAD_U, GEN9_RING_BBADDR_UDW(Base), 0);
    GEN9_CTX_SET(GEN9_CTX_BB_HEAD_L, GEN9_RING_BBADDR(Base), 0);
    GEN9_CTX_SET(GEN9_CTX_BB_STATE, GEN9_RING_BBSTATE(Base), GEN9_RING_BB_PPGTT);
    GEN9_CTX_SET(GEN9_CTX_SECOND_BB_HEAD_U, GEN9_RING_SBBADDR_UDW(Base), 0);
    GEN9_CTX_SET(GEN9_CTX_SECOND_BB_HEAD_L, GEN9_RING_SBBADDR(Base), 0);
    GEN9_CTX_SET(GEN9_CTX_SECOND_BB_STATE, GEN9_RING_SBBSTATE(Base), 0);
    GEN9_CTX_SET(GEN9_CTX_BB_PER_CTX_PTR, GEN9_RING_BB_PER_CTX_PTR(Base), 0);
    GEN9_CTX_SET(GEN9_CTX_INDIRECT_CTX, GEN9_RING_INDIRECT_CTX(Base), 0);
    GEN9_CTX_SET(GEN9_CTX_INDIRECT_CTX_OFFSET, GEN9_RING_INDIRECT_CTX_OFFSET(Base),
                 Engine->IsRender ? (GEN9_CTX_RCS_INDIRECT_CTX_OFFSET_DEFAULT << 6) : 0);

    /* Timestamp and the four page directories of the PPGTT */
    Regs[GEN9_CTX_LRI_HEADER_1] = GEN9_MI_LOAD_REGISTER_IMM(9) | GEN9_MI_LRI_FORCE_POSTED;
    GEN9_CTX_SET(GEN9_CTX_TIMESTAMP, GEN9_RING_CTX_TIMESTAMP(Base), 0);
    for (n = 0; n < GEN9_PDPES; n++)
    {
        /* PDP3 comes first */
        ULONG Index = GEN9_CTX_PDP0_UDW - 4 * n;

        GEN9_CTX_SET(Index, GEN9_RING_PDP_UDW(Base, n), (ULONG)(Adapter->Pdp[n] >> 32));
        GEN9_CTX_SET(Index + 2, GEN9_RING_PDP_LDW(Base, n), (ULONG)Adapter->Pdp[n]);
    }

    /* Slice and EU power: 0 asks for nothing, the hardware default stays */
    if (Engine->IsRender)
    {
        Regs[GEN9_CTX_LRI_HEADER_2] = GEN9_MI_LOAD_REGISTER_IMM(1);
        GEN9_CTX_SET(GEN9_CTX_R_PWR_CLK_STATE, GEN9_R_PWR_CLK_STATE, 0);
    }

#undef GEN9_CTX_SET

    KeMemoryBarrier();
}

/* Into ELSP port 0, port 1 stays empty. Engine lock held */
static
VOID
Gen9EngineKick(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;
    ULONG Elsp = GEN9_RING_ELSP(Engine->Base);

    /* A faulted engine waits for its reset: what is in the ring goes then */
    if (Engine->Active || Engine->Faulted || Engine->RingTail == Engine->RingSubmitted)
        return;

    Engine->RegState[GEN9_CTX_CONTEXT_CONTROL + 1] = Gen9ContextControl();
    Engine->RegState[GEN9_CTX_RING_TAIL + 1] = Engine->RingTail;

    /* The ring and the context image have to be out of the store buffers first */
    KeMemoryBarrier();

    /* Element 1 then element 0, upper half first: the last write submits */
    Gen9Write(Adapter, Elsp, 0);
    Gen9Write(Adapter, Elsp, 0);
    Gen9Write(Adapter, Elsp, (ULONG)(Engine->Descriptor >> 32));
    Gen9Write(Adapter, Elsp, (ULONG)Engine->Descriptor);

    Engine->RingSubmitted = Engine->RingTail;
    Engine->Active = TRUE;
    Engine->Submissions++;
}

/* Engine lock held. TRUE if it said something */
static
BOOLEAN
Gen9EngineProcessCsb(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;
    ULONG Base = Engine->Base;
    ULONG Write, Head, Status;

    Write = Gen9Read(Adapter, GEN9_RING_CONTEXT_STATUS_PTR(Base)) & GEN9_CSB_WRITE_PTR_MASK;

    /* 7 is what a reset leaves: nothing written yet */
    if (Write >= GEN9_CSB_ENTRIES || Write == Engine->CsbHead)
        return FALSE;

    Head = Engine->CsbHead;
    do
    {
        Head = (Head + 1) % GEN9_CSB_ENTRIES;
        Status = Gen9Read(Adapter, GEN9_RING_CONTEXT_STATUS_BUF_LO(Base, Head));
        (VOID)Gen9Read(Adapter, GEN9_RING_CONTEXT_STATUS_BUF_HI(Base, Head));
        Engine->ContextSwitches++;

        /* The only context of the engine left it: it is free for the next submission */
        if (Status & (GEN9_CTX_STATUS_COMPLETE | GEN9_CTX_STATUS_PREEMPTED | GEN9_CTX_STATUS_ACTIVE_IDLE))
            Engine->Active = FALSE;
    } while (Head != Write);

    Engine->CsbHead = Head;
    Gen9Write(Adapter, GEN9_RING_CONTEXT_STATUS_PTR(Base),
              GEN9_MASKED_FIELD(GEN9_CSB_READ_PTR_MASK, Head << 8));
    return TRUE;
}

/* Engine lock held. TRUE if the fence moved */
static
BOOLEAN
Gen9EngineRetire(
    _In_ PGEN9_ENGINE Engine)
{
    UINT Fence = Engine->Status[GEN9_HWS_FENCE_INDEX];
    BOOLEAN Progress = FALSE;

    while (Engine->InFlightCount)
    {
        PGEN9_IN_FLIGHT Packet = &Engine->InFlight[Engine->InFlightFirst];

        if ((LONG)(Fence - Packet->Fence) < 0)
            break;

        Engine->RingHead = Packet->RingEnd;
        Engine->InFlightFirst = (Engine->InFlightFirst + 1) % GEN9_MAX_IN_FLIGHT;
        Engine->InFlightCount--;
    }

    if (Fence != Engine->CompletedFence)
    {
        Engine->CompletedFence = Fence;
        Progress = TRUE;
    }

    return Progress;
}

/* RING ***********************************************************************/

static
ULONG
Gen9RingSpace(
    _In_ PGEN9_ENGINE Engine)
{
    /* A cache line apart: head and tail on one line confuse the hardware */
    return (Engine->RingHead - Engine->RingTail - 64) & (GEN9_RING_SIZE - 1);
}

static
NTSTATUS
Gen9RingEmit(
    _In_ PGEN9_ENGINE Engine,
    _In_reads_(Count) const ULONG *Commands,
    _In_ ULONG Count)
{
    PULONG Ring = Engine->Ring.Cpu;
    ULONG Bytes = Count * sizeof(ULONG);
    ULONG Pad = 0, i;

    /* Commands never wrap: the rest of the ring becomes MI_NOOPs */
    if (Engine->RingTail + Bytes > GEN9_RING_SIZE)
        Pad = GEN9_RING_SIZE - Engine->RingTail;

    if (Gen9RingSpace(Engine) < Pad + Bytes)
        return STATUS_DEVICE_BUSY;

    if (Pad)
    {
        for (i = 0; i < Pad / sizeof(ULONG); i++)
            Ring[Engine->RingTail / sizeof(ULONG) + i] = GEN9_MI_NOOP;
        Engine->RingTail = 0;
    }

    RtlCopyMemory((PUCHAR)Ring + Engine->RingTail, Commands, Bytes);
    Engine->RingTail = (Engine->RingTail + Bytes) & (GEN9_RING_SIZE - 1);
    return STATUS_SUCCESS;
}

/* Returns the dword count, always even: the tail stays qword aligned */
static
ULONG
Gen9BuildPacket(
    _In_ PGEN9_ENGINE Engine,
    _In_ ULONGLONG Batch,
    _In_ UINT Fence,
    _Out_writes_(32) PULONG Cs)
{
    ULONG Breadcrumb = Engine->Hwsp.GttOffset + GEN9_HWS_FENCE_INDEX * sizeof(ULONG);
    ULONG n = 0, i;

    /* An MI_FLUSH_DW address must have bit 5 clear, the qword write wants 8 byte alignment */
    ASSERT(!(Breadcrumb & (1 << 5)) && !(Breadcrumb & 7));

    if (Engine->IsRender)
    {
        /* WaVFE_StateAfterPipeControlwithMediaStateClear: an empty PIPE_CONTROL first */
        Cs[n++] = GEN9_GFX_OP_PIPE_CONTROL(6);
        for (i = 0; i < 5; i++)
            Cs[n++] = 0;

        /* Invalidate; the TLB invalidate needs a post-sync write, it goes to the scratch dword */
        Cs[n++] = GEN9_GFX_OP_PIPE_CONTROL(6);
        Cs[n++] = GEN9_PIPE_CONTROL_CS_STALL |
                  GEN9_PIPE_CONTROL_TLB_INVALIDATE |
                  GEN9_PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE |
                  GEN9_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE |
                  GEN9_PIPE_CONTROL_VF_CACHE_INVALIDATE |
                  GEN9_PIPE_CONTROL_CONST_CACHE_INVALIDATE |
                  GEN9_PIPE_CONTROL_STATE_CACHE_INVALIDATE |
                  GEN9_PIPE_CONTROL_QW_WRITE |
                  GEN9_PIPE_CONTROL_STORE_DATA_INDEX;
        Cs[n++] = GEN9_LRC_PPHWSP_SCRATCH_ADDR;
        Cs[n++] = 0;
        Cs[n++] = 0;
        Cs[n++] = 0;
    }
    else
    {
        Cs[n++] = (GEN9_MI_FLUSH_DW + 1) | GEN9_MI_FLUSH_DW_STORE_INDEX |
                  GEN9_MI_FLUSH_DW_OP_STOREDW | GEN9_MI_INVALIDATE_TLB;
        Cs[n++] = GEN9_LRC_PPHWSP_SCRATCH_ADDR;
        Cs[n++] = 0;
        Cs[n++] = 0;
    }

    /* From the GGTT: a privileged batch */
    Cs[n++] = GEN9_MI_BATCH_BUFFER_START;
    Cs[n++] = (ULONG)Batch;
    Cs[n++] = (ULONG)(Batch >> 32);
    Cs[n++] = GEN9_MI_NOOP;

    if (Engine->IsRender)
    {
        /*
         * Flush only. A TLB invalidate here would need a post-sync write
         * like the one above, and the TLBs get invalidated before every
         * batch anyway.
         */
        Cs[n++] = GEN9_GFX_OP_PIPE_CONTROL(6);
        Cs[n++] = GEN9_PIPE_CONTROL_CS_STALL |
                  GEN9_PIPE_CONTROL_RENDER_TARGET_CACHE_FLUSH |
                  GEN9_PIPE_CONTROL_DEPTH_CACHE_FLUSH |
                  GEN9_PIPE_CONTROL_DC_FLUSH_ENABLE;
        Cs[n++] = 0;
        Cs[n++] = 0;
        Cs[n++] = 0;
        Cs[n++] = 0;

        Cs[n++] = GEN9_GFX_OP_PIPE_CONTROL(6);
        Cs[n++] = GEN9_PIPE_CONTROL_FLUSH_ENABLE |
                  GEN9_PIPE_CONTROL_CS_STALL |
                  GEN9_PIPE_CONTROL_QW_WRITE |
                  GEN9_PIPE_CONTROL_GLOBAL_GTT_IVB;
        Cs[n++] = Breadcrumb;
        Cs[n++] = 0;
        Cs[n++] = Fence;
        Cs[n++] = 0;
    }
    else
    {
        /* MI_FLUSH_DW flushes the engine before its post-sync write */
        Cs[n++] = (GEN9_MI_FLUSH_DW + 1) | GEN9_MI_FLUSH_DW_OP_STOREDW;
        Cs[n++] = Breadcrumb | GEN9_MI_FLUSH_DW_USE_GTT;
        Cs[n++] = 0;
        Cs[n++] = Fence;
    }

    Cs[n++] = GEN9_MI_USER_INTERRUPT;
    Cs[n++] = GEN9_MI_NOOP;

    ASSERT(n <= 32 && !(n & 1));
    return n;
}

/* SCHEDULER SIDE *************************************************************/

static
NTSTATUS
NTAPI
Gen9KmdSubmitCommand(
    _In_ PVOID AdapterContext,
    _In_ const RXGK_SUBMIT_COMMAND *Submit)
{
    PGEN9_ADAPTER Adapter = AdapterContext;
    PGEN9_ENGINE Engine;
    PGEN9_IN_FLIGHT Packet;
    ULONG Cs[32], Count;
    NTSTATUS Status;

    if (Submit->NodeOrdinal >= GEN9_ENGINE_COUNT)
        return STATUS_INVALID_PARAMETER;

    /* The engine may fetch only from memory this driver mapped */
    if (!Gen9GttRangeIsOurs(Adapter, Submit->DmaBuffer.GpuAddress, Submit->DmaBuffer.Length) ||
        (Submit->DmaBuffer.GpuAddress & 7))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Engine = &Adapter->Engine[Submit->NodeOrdinal];

    /* DISPATCH_LEVEL, the scheduler lock is held */
    KeAcquireSpinLockAtDpcLevel(&Engine->Lock);

    if (!Engine->Ready || Engine->Wedged)
    {
        Status = STATUS_DEVICE_NOT_READY;
    }
    else if (Engine->InFlightCount == GEN9_MAX_IN_FLIGHT)
    {
        Status = STATUS_DEVICE_BUSY;
    }
    else
    {
        Count = Gen9BuildPacket(Engine, Submit->DmaBuffer.GpuAddress, Submit->SubmissionFenceId, Cs);
        Status = Gen9RingEmit(Engine, Cs, Count);
        if (NT_SUCCESS(Status))
        {
            Packet = &Engine->InFlight[(Engine->InFlightFirst + Engine->InFlightCount) % GEN9_MAX_IN_FLIGHT];
            Packet->Fence = Submit->SubmissionFenceId;
            Packet->RingEnd = Engine->RingTail;
            Engine->InFlightCount++;
            Engine->LastFence = Submit->SubmissionFenceId;
            Engine->Packets++;

            Gen9EngineKick(Engine);
        }
    }

    KeReleaseSpinLockFromDpcLevel(&Engine->Lock);
    return Status;
}

static
UINT
NTAPI
Gen9KmdQueryCurrentFence(
    _In_ PVOID AdapterContext,
    _In_ UINT NodeOrdinal)
{
    PGEN9_ADAPTER Adapter = AdapterContext;
    PGEN9_ENGINE Engine;

    if (NodeOrdinal >= GEN9_ENGINE_COUNT)
        return 0;

    Engine = &Adapter->Engine[NodeOrdinal];
    return Engine->Status ? Engine->Status[GEN9_HWS_FENCE_INDEX] : 0;
}

static
NTSTATUS
NTAPI
Gen9KmdResetEngine(
    _In_ PVOID AdapterContext,
    _In_ UINT NodeOrdinal)
{
    PGEN9_ADAPTER Adapter = AdapterContext;
    PGEN9_ENGINE Engine;
    NTSTATUS Status;
    KIRQL OldIrql;
    UINT Fence;

    if (NodeOrdinal >= GEN9_ENGINE_COUNT)
        return STATUS_INVALID_PARAMETER;

    Engine = &Adapter->Engine[NodeOrdinal];

    KeAcquireSpinLock(&Engine->Lock, &OldIrql);

    if (!Engine->Ready)
    {
        KeReleaseSpinLock(&Engine->Lock, OldIrql);
        return STATUS_DEVICE_NOT_READY;
    }

    DPRINT1("Gen9: resetting %s: head 0x%lx tail 0x%lx, ACTHD 0x%lx, IPEHR 0x%08lx, INSTDONE 0x%08lx\n",
            Engine->Name,
            Gen9Read(Adapter, GEN9_RING_HEAD(Engine->Base)),
            Gen9Read(Adapter, GEN9_RING_TAIL(Engine->Base)),
            Gen9Read(Adapter, GEN9_RING_ACTHD(Engine->Base)),
            Gen9Read(Adapter, GEN9_RING_IPEHR(Engine->Base)),
            Gen9Read(Adapter, GEN9_RING_INSTDONE(Engine->Base)));

    Status = Gen9EngineHwReset(Engine);

    /* What completed stays completed, the rest of the ring is dropped */
    Fence = Engine->Status[GEN9_HWS_FENCE_INDEX];
    Engine->CompletedFence = Fence;
    Engine->InFlightFirst = 0;
    Engine->InFlightCount = 0;
    Engine->RingHead = Engine->RingTail;
    Engine->RingSubmitted = Engine->RingTail;
    Engine->Active = FALSE;
    Engine->Faulted = FALSE;
    InterlockedExchange(&Engine->ErrorPending, 0);

    if (NT_SUCCESS(Status))
    {
        Gen9EngineStartHw(Engine);
        Gen9EngineInitContext(Engine);
        Engine->Resets++;
        Engine->Wedged = FALSE;
    }
    else
    {
        Engine->Wedged = TRUE;
    }

    KeReleaseSpinLock(&Engine->Lock, OldIrql);

    DPRINT1("Gen9: %s reset %s, last fence %u\n", Engine->Name, NT_SUCCESS(Status) ? "done" : "FAILED", Fence);
    return Status;
}

VOID
Gen9FillKmdFunctions(
    _In_ PGEN9_ADAPTER Adapter,
    _Out_ PRXGK_KMD_FUNCTIONS Kmd)
{
    ULONG i;

    RtlZeroMemory(Kmd, sizeof(*Kmd));
    Kmd->Size = sizeof(*Kmd);
    Kmd->Version = RXGK_KMD_INTERFACE_VERSION;
    Kmd->AdapterContext = Adapter;
    Kmd->VendorId = Adapter->VendorId;
    Kmd->DeviceId = Adapter->DeviceId;
    Kmd->NodeCount = GEN9_ENGINE_COUNT;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        Kmd->Nodes[i].Type = Gen9EngineInfo[i].NodeType;
        Kmd->Nodes[i].MaxInFlight = GEN9_NODE_IN_FLIGHT;
        RtlStringCbCopyW(Kmd->Nodes[i].Name, sizeof(Kmd->Nodes[i].Name), Gen9EngineInfo[i].NodeName);
    }

    RtlStringCbCopyW(Kmd->Description, sizeof(Kmd->Description), Adapter->Name);
    Kmd->SubmitCommand = Gen9KmdSubmitCommand;
    Kmd->ResetEngine = Gen9KmdResetEngine;
    Kmd->QueryCurrentFence = Gen9KmdQueryCurrentFence;

    /* The blitter for the present of win32k (accel.c) */
    if (Gen9Config.Accel)
    {
        Kmd->BindPrimary = Gen9KmdBindPrimary;
        Kmd->PresentBlt = Gen9KmdPresentBlt;
        Kmd->UnbindPrimary = Gen9KmdUnbindPrimary;
    }
}

/* COMPLETION *****************************************************************/

/* From the interrupt DPC and the poll timer, DISPATCH_LEVEL */
VOID
Gen9EnginesService(
    _In_ PGEN9_ADAPTER Adapter)
{
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Notify;
    BOOLEAN QueueDpc = FALSE;
    ULONG i;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PGEN9_ENGINE Engine = &Adapter->Engine[i];
        BOOLEAN Progress, Error;
        UINT Fence;

        KeAcquireSpinLockAtDpcLevel(&Engine->Lock);
        if (!Engine->Ready)
        {
            KeReleaseSpinLockFromDpcLevel(&Engine->Lock);
            continue;
        }

        Gen9EngineProcessCsb(Engine);
        Progress = Gen9EngineRetire(Engine);
        Fence = Engine->CompletedFence;

        /* An engine that took an error stays put until the scheduler resets it */
        Error = InterlockedExchange(&Engine->ErrorPending, 0) != 0;
        if (Error)
            Engine->Faulted = TRUE;
        Gen9EngineKick(Engine);

        KeReleaseSpinLockFromDpcLevel(&Engine->Lock);

        if (!Adapter->Registered)
            continue;

        if (Progress)
        {
            RtlZeroMemory(&Notify, sizeof(Notify));
            Notify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
            Notify.DmaCompleted.SubmissionFenceId = Fence;
            Notify.DmaCompleted.NodeOrdinal = Engine->Id;
            Adapter->Sched.NotifyInterrupt(Adapter->Sched.Adapter, &Notify);
            QueueDpc = TRUE;
        }

        if (Error)
        {
            DPRINT1("Gen9: %s command error 0x%lx after fence %u\n",
                    Engine->Name, Engine->LastError, Fence);

            RtlZeroMemory(&Notify, sizeof(Notify));
            Notify.InterruptType = DXGK_INTERRUPT_DMA_FAULTED;
            Notify.DmaFaulted.FaultedFenceId = Fence + 1;
            Notify.DmaFaulted.Status = STATUS_ILLEGAL_INSTRUCTION;
            Notify.DmaFaulted.NodeOrdinal = Engine->Id;
            Adapter->Sched.NotifyInterrupt(Adapter->Sched.Adapter, &Notify);
            QueueDpc = TRUE;
        }
    }

    if (QueueDpc)
        Adapter->Sched.QueueDpc(Adapter->Sched.Adapter);
}

/* BRING UP *******************************************************************/

static
VOID
Gen9EngineFree(
    _In_ PGEN9_ENGINE Engine)
{
    PGEN9_ADAPTER Adapter = Engine->Adapter;

    Gen9FreeObject(Adapter, &Engine->Context);
    Gen9FreeObject(Adapter, &Engine->Ring);
    Gen9FreeObject(Adapter, &Engine->Hwsp);
    Engine->Status = NULL;
    Engine->RegState = NULL;
}

static
NTSTATUS
Gen9EngineInitialize(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Id)
{
    PGEN9_ENGINE Engine = &Adapter->Engine[Id];
    const GEN9_ENGINE_INFO *Info = &Gen9EngineInfo[Id];
    NTSTATUS Status;
    KIRQL OldIrql;

    RtlZeroMemory(Engine, sizeof(*Engine));
    Engine->Adapter = Adapter;
    Engine->Id = Id;
    Engine->Name = Info->Name;
    Engine->Base = Info->Base;
    Engine->IrqShift = Info->IrqShift;
    Engine->ResetDomain = Info->ResetDomain;
    Engine->IsRender = Info->IsRender;
    KeInitializeSpinLock(&Engine->Lock);

    Status = Gen9AllocateObject(Adapter, PAGE_SIZE, &Engine->Hwsp);
    if (NT_SUCCESS(Status))
        Status = Gen9AllocateObject(Adapter, GEN9_RING_SIZE, &Engine->Ring);
    if (NT_SUCCESS(Status))
    {
        Status = Gen9AllocateObject(Adapter,
                                    Engine->IsRender ? GEN9_LR_CONTEXT_RENDER_SIZE : GEN9_LR_CONTEXT_OTHER_SIZE,
                                    &Engine->Context);
    }
    if (!NT_SUCCESS(Status))
    {
        Gen9EngineFree(Engine);
        return Status;
    }

    Engine->Status = Engine->Hwsp.Cpu;
    Engine->RegState = (PULONG)((PUCHAR)Engine->Context.Cpu + GEN9_LRC_STATE_PN * PAGE_SIZE);

    /* LRCA in 31:12, the context id comes back in the CSB */
    Engine->Descriptor = (ULONGLONG)Engine->Context.GttOffset |
                         GEN9_CTX_VALID |
                         GEN9_CTX_PRIVILEGE |
                         (GEN9_CTX_LEGACY_32B << GEN9_CTX_ADDRESSING_MODE_SHIFT) |
                         ((ULONGLONG)(Id + 1) << GEN9_CTX_ID_SHIFT);

    KeAcquireSpinLock(&Engine->Lock, &OldIrql);

    /* Whatever the firmware left running or half set up goes first */
    Status = Gen9EngineHwReset(Engine);
    if (NT_SUCCESS(Status))
    {
        Gen9EngineStartHw(Engine);
        Gen9EngineInitContext(Engine);
        Engine->Ready = TRUE;
    }

    KeReleaseSpinLock(&Engine->Lock, OldIrql);

    if (!NT_SUCCESS(Status))
    {
        Gen9EngineFree(Engine);
        return Status;
    }

    DPRINT1("Gen9: %s in execlist mode: HWSP 0x%08lx, ring 0x%08lx, context 0x%08lx (%lu pages)\n",
            Engine->Name, Engine->Hwsp.GttOffset, Engine->Ring.GttOffset,
            Engine->Context.GttOffset, Engine->Context.PageCount);
    return STATUS_SUCCESS;
}

NTSTATUS
Gen9EnginesInitialize(
    _In_ PGEN9_ADAPTER Adapter)
{
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        Status = Gen9EngineInitialize(Adapter, i);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Gen9: %s does not come up (0x%lx)\n", Gen9EngineInfo[i].Name, Status);
            Gen9EnginesShutdown(Adapter);
            return Status;
        }
    }

    return STATUS_SUCCESS;
}

VOID
Gen9EnginesShutdown(
    _In_ PGEN9_ADAPTER Adapter)
{
    KIRQL OldIrql;
    ULONG i;

    for (i = 0; i < GEN9_ENGINE_COUNT; i++)
    {
        PGEN9_ENGINE Engine = &Adapter->Engine[i];

        if (!Engine->Adapter)
            continue;

        KeAcquireSpinLock(&Engine->Lock, &OldIrql);
        if (Engine->Ready)
        {
            Engine->Ready = FALSE;
            Gen9Write(Adapter, GEN9_RING_IMR(Engine->Base), 0xFFFFFFFF);
            /* A reset leaves it in legacy mode, fetching nothing from memory that goes now */
            Gen9EngineHwReset(Engine);
        }
        KeReleaseSpinLock(&Engine->Lock, OldIrql);

        Gen9EngineFree(Engine);
        Engine->Adapter = NULL;
    }
}
