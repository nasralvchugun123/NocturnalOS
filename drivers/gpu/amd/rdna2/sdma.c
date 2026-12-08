/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SDMA0 (5.2) under the GPU scheduler of dxgkrnl
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"

/*
 * One gfx ring, no doorbell: the write pointer goes to the register (and to
 * the poll address, which is the same value). Every DMA buffer of the
 * scheduler runs as an indirect buffer between two cache flushes, then a
 * fence goes to the writeback page. No interrupts yet: a timer and the
 * present path read the fence.
 */

#define RDNA2_SDMA_NODE             0
#define RDNA2_SDMA_NODE_IN_FLIGHT   8
#define RDNA2_RING_DWORDS           (RDNA2_SDMA_RING_SIZE / 4)
#define RDNA2_RING_MASK             (RDNA2_RING_DWORDS - 1)
#define RDNA2_PACKET_MAX            48
#define RDNA2_CACHE_READ_NOA        2
#define RDNA2_CACHE_WRITE_BYPASS    3

C_ASSERT(RDNA2_SDMA_NODE_IN_FLIGHT <= RDNA2_SDMA_IN_FLIGHT);

#define SDMA_GCR_ALL                (SDMA_GCR_GL2_INV | SDMA_GCR_GL2_WB | SDMA_GCR_GLM_INV | \
                                     SDMA_GCR_GL1_INV | SDMA_GCR_GLV_INV | SDMA_GCR_GLK_INV | \
                                     SDMA_GCR_GLI_INV(1))

/* RING ***********************************************************************/

static
VOID
Rdna2RingPut(
    _In_ PRDNA2_SDMA Sdma,
    _In_ ULONG Value)
{
    ((volatile ULONG *)Sdma->Ring.Cpu)[Sdma->Wptr & RDNA2_RING_MASK] = Value;
    Sdma->Wptr++;
}

static
VOID
Rdna2RingNops(
    _In_ PRDNA2_SDMA Sdma,
    _In_ ULONG Count)
{
    ULONG i;

    for (i = 0; i < Count; i++)
        Rdna2RingPut(Sdma, SDMA_PKT_HEADER(SDMA_OP_NOP, 0));
}

static
VOID
Rdna2RingGcr(
    _In_ PRDNA2_SDMA Sdma)
{
    Rdna2RingPut(Sdma, SDMA_PKT_HEADER(SDMA_OP_GCR_REQ, 0));
    Rdna2RingPut(Sdma, 0);
    Rdna2RingPut(Sdma, (SDMA_GCR_ALL & 0xFFFF) << 16);
    Rdna2RingPut(Sdma, (SDMA_GCR_ALL >> 16) & 0x7);
    Rdna2RingPut(Sdma, 0);
}

static
VOID
Rdna2RingFence(
    _In_ PRDNA2_SDMA Sdma,
    _In_ UINT Fence)
{
    ULONGLONG Address = Sdma->Wb.Mc + RDNA2_WB_FENCE;

    Rdna2RingPut(Sdma, SDMA_PKT_HEADER(SDMA_OP_FENCE, 0) | SDMA_PKT_FENCE_MTYPE(3));
    Rdna2RingPut(Sdma, (ULONG)Address);
    Rdna2RingPut(Sdma, (ULONG)(Address >> 32));
    Rdna2RingPut(Sdma, Fence);
}

/* Pads to 16 dwords like amdgpu_ring_commit, then the engine gets the new tail */
static
VOID
Rdna2RingCommit(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    ULONGLONG Bytes;

    Rdna2RingNops(Sdma, (ULONG)(16 - (Sdma->Wptr & 15)) & 15);
    Bytes = Sdma->Wptr << 2;

    KeMemoryBarrier();
    *(volatile ULONGLONG *)(Sdma->Wb.Cpu + RDNA2_WB_WPTR_POLL) = Bytes;
    KeMemoryBarrier();
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR, (ULONG)Bytes);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR_HI, (ULONG)(Bytes >> 32));
}

static
ULONGLONG
Rdna2RingRptr(
    _In_ PRDNA2_SDMA Sdma)
{
    return *(volatile ULONGLONG *)(Sdma->Wb.Cpu + RDNA2_WB_RPTR) >> 2;
}

static
UINT
Rdna2SdmaFence(
    _In_ PRDNA2_SDMA Sdma)
{
    return Sdma->Wb.Cpu ? *(volatile ULONG *)(Sdma->Wb.Cpu + RDNA2_WB_FENCE) : 0;
}

/* HARDWARE *******************************************************************/

static
VOID
Rdna2SdmaHalt(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONG Tmp;

    Tmp = RREG(Adapter, Gc, mmSDMA0_GFX_RB_CNTL);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_CNTL, FSET(Tmp, SDMA0_GFX_RB_CNTL, RB_ENABLE, 0));
    Tmp = RREG(Adapter, Gc, mmSDMA0_GFX_IB_CNTL);
    WREG(Adapter, Gc, mmSDMA0_GFX_IB_CNTL, FSET(Tmp, SDMA0_GFX_IB_CNTL, IB_ENABLE, 0));
    Tmp = RREG(Adapter, Gc, mmSDMA0_F32_CNTL);
    WREG(Adapter, Gc, mmSDMA0_F32_CNTL, FSET(Tmp, SDMA0_F32_CNTL, HALT, 1));
}

static
VOID
Rdna2SdmaSoftReset(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONG Tmp;

    Tmp = RREG(Adapter, Gc, mmGRBM_SOFT_RESET) | GRBM_SOFT_RESET__SOFT_RESET_SDMA0_MASK;
    WREG(Adapter, Gc, mmGRBM_SOFT_RESET, Tmp);
    (VOID)RREG(Adapter, Gc, mmGRBM_SOFT_RESET);
    KeStallExecutionProcessor(50);

    Tmp &= ~GRBM_SOFT_RESET__SOFT_RESET_SDMA0_MASK;
    WREG(Adapter, Gc, mmGRBM_SOFT_RESET, Tmp);
    (VOID)RREG(Adapter, Gc, mmGRBM_SOFT_RESET);
    KeStallExecutionProcessor(50);
}

/* sdma_v5_2_start + sdma_v5_2_gfx_resume, bare metal, no doorbell */
static
VOID
Rdna2SdmaStartHw(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    ULONGLONG RptrAddr = Sdma->Wb.Mc + RDNA2_WB_RPTR;
    ULONGLONG PollAddr = Sdma->Wb.Mc + RDNA2_WB_WPTR_POLL;
    ULONG RbCntl, Tmp;

    Rdna2SdmaSoftReset(Adapter);

    Tmp = RREG(Adapter, Gc, mmSDMA0_F32_CNTL);
    WREG(Adapter, Gc, mmSDMA0_F32_CNTL, FSET(Tmp, SDMA0_F32_CNTL, HALT, 0));
    Tmp = RREG(Adapter, Gc, mmSDMA0_CNTL);
    WREG(Adapter, Gc, mmSDMA0_CNTL, FSET(Tmp, SDMA0_CNTL, AUTO_CTXSW_ENABLE, 1));

    WREG(Adapter, Gc, mmSDMA0_SEM_WAIT_FAIL_TIMER_CNTL, 0);

    RbCntl = RREG(Adapter, Gc, mmSDMA0_GFX_RB_CNTL);
    RbCntl = FSET(RbCntl, SDMA0_GFX_RB_CNTL, RB_ENABLE, 0);
    RbCntl = FSET(RbCntl, SDMA0_GFX_RB_CNTL, RB_SIZE, 14);     /* log2 of 16384 dwords */
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_CNTL, RbCntl);

    WREG(Adapter, Gc, mmSDMA0_GFX_RB_RPTR, 0);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_RPTR_HI, 0);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR, 0);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR_HI, 0);

    *(volatile ULONGLONG *)(Sdma->Wb.Cpu + RDNA2_WB_WPTR_POLL) = 0;
    *(volatile ULONGLONG *)(Sdma->Wb.Cpu + RDNA2_WB_RPTR) = 0;

    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR_POLL_ADDR_LO, (ULONG)PollAddr);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR_POLL_ADDR_HI, (ULONG)(PollAddr >> 32));
    Tmp = RREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR_POLL_CNTL);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR_POLL_CNTL, FSET(Tmp, SDMA0_GFX_RB_WPTR_POLL_CNTL, F32_POLL_ENABLE, 1));

    WREG(Adapter, Gc, mmSDMA0_GFX_RB_RPTR_ADDR_HI, (ULONG)(RptrAddr >> 32));
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_RPTR_ADDR_LO, (ULONG)RptrAddr & 0xFFFFFFFC);
    RbCntl = FSET(RbCntl, SDMA0_GFX_RB_CNTL, RPTR_WRITEBACK_ENABLE, 1);

    WREG(Adapter, Gc, mmSDMA0_GFX_RB_BASE, (ULONG)(Sdma->Ring.Mc >> 8));
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_BASE_HI, (ULONG)(Sdma->Ring.Mc >> 40));

    Sdma->Wptr = 0;
    Sdma->Retired = 0;

    WREG(Adapter, Gc, mmSDMA0_GFX_MINOR_PTR_UPDATE, 1);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR, 0);
    WREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR_HI, 0);

    Tmp = RREG(Adapter, Gc, mmSDMA0_GFX_DOORBELL);
    WREG(Adapter, Gc, mmSDMA0_GFX_DOORBELL, FSET(Tmp, SDMA0_GFX_DOORBELL, ENABLE, 0));
    WREG(Adapter, Gc, mmSDMA0_GFX_MINOR_PTR_UPDATE, 0);

    Tmp = RREG(Adapter, Gc, mmSDMA0_CNTL);
    Tmp = FSET(Tmp, SDMA0_CNTL, UTC_L1_ENABLE, 1);
    Tmp = FSET(Tmp, SDMA0_CNTL, MIDCMD_PREEMPT_ENABLE, 1);
    WREG(Adapter, Gc, mmSDMA0_CNTL, Tmp);

    Tmp = RREG(Adapter, Gc, mmSDMA0_UTCL1_CNTL);
    Tmp = FSET(Tmp, SDMA0_UTCL1_CNTL, RESP_MODE, 3);
    Tmp = FSET(Tmp, SDMA0_UTCL1_CNTL, REDO_DELAY, 9);
    WREG(Adapter, Gc, mmSDMA0_UTCL1_CNTL, Tmp);

    Tmp = RREG(Adapter, Gc, mmSDMA0_UTCL1_PAGE);
    Tmp &= 0xFF0FFF;
    Tmp |= (RDNA2_CACHE_READ_NOA << 12) | (RDNA2_CACHE_WRITE_BYPASS << 14) | SDMA0_UTCL1_PAGE__LLC_NOALLOC_MASK;
    WREG(Adapter, Gc, mmSDMA0_UTCL1_PAGE, Tmp);

    Tmp = RREG(Adapter, Gc, mmSDMA0_F32_CNTL);
    WREG(Adapter, Gc, mmSDMA0_F32_CNTL, FSET(Tmp, SDMA0_F32_CNTL, HALT, 0));

    WREG(Adapter, Gc, mmSDMA0_GFX_RB_CNTL, FSET(RbCntl, SDMA0_GFX_RB_CNTL, RB_ENABLE, 1));
    Tmp = RREG(Adapter, Gc, mmSDMA0_GFX_IB_CNTL);
    WREG(Adapter, Gc, mmSDMA0_GFX_IB_CNTL, FSET(Tmp, SDMA0_GFX_IB_CNTL, IB_ENABLE, 1));
}

static
VOID
Rdna2SdmaDump(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ PCSTR Why)
{
    Rdna2Log("rdna2: SDMA0 %s: STATUS 0x%08lx STATUS1 0x%08lx F32_CNTL 0x%08lx RB_CNTL 0x%08lx "
             "RPTR 0x%lx WPTR 0x%lx IB_RPTR 0x%lx CONTEXT_STATUS 0x%08lx GRBM_STATUS2 0x%08lx\n",
             Why,
             RREG(Adapter, Gc, mmSDMA0_STATUS_REG), RREG(Adapter, Gc, mmSDMA0_STATUS1_REG),
             RREG(Adapter, Gc, mmSDMA0_F32_CNTL), RREG(Adapter, Gc, mmSDMA0_GFX_RB_CNTL),
             RREG(Adapter, Gc, mmSDMA0_GFX_RB_RPTR), RREG(Adapter, Gc, mmSDMA0_GFX_RB_WPTR),
             RREG(Adapter, Gc, mmSDMA0_GFX_IB_RPTR), RREG(Adapter, Gc, mmSDMA0_GFX_CONTEXT_STATUS),
             RREG(Adapter, Gc, mmGRBM_STATUS2));
    Rdna2GmcReportFault(Adapter);
}

/* Waits until the engine read everything; for the self-tests, before the scheduler has it */
static
BOOLEAN
Rdna2SdmaIdleWait(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG TimeoutMs)
{
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    ULONG i;

    for (i = 0; i <= TimeoutMs; i++)
    {
        if (Rdna2RingRptr(Sdma) == Sdma->Wptr)
        {
            Sdma->Retired = Sdma->Wptr;
            return TRUE;
        }
        Rdna2SleepMs(1);
    }
    return FALSE;
}

/* SELF TEST ******************************************************************/

static
NTSTATUS
Rdna2SdmaSelfTest(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    volatile ULONG *Test = (volatile ULONG *)(Sdma->Wb.Cpu + RDNA2_WB_TEST);
    ULONGLONG TestMc = Sdma->Wb.Mc + RDNA2_WB_TEST;
    RDNA2_GART_RANGE Range;
    PHYSICAL_ADDRESS Low, High, Skip;
    PFN_NUMBER Pfn;
    PULONG Page;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG i, Bad = 0;

    /* 1. A dword into the carve-out (sdma_v5_2_ring_test_ring) */
    *Test = 0xCAFEDEAD;
    Rdna2RingPut(Sdma, SDMA_PKT_HEADER(SDMA_OP_WRITE, SDMA_SUBOP_WRITE_LINEAR));
    Rdna2RingPut(Sdma, (ULONG)TestMc);
    Rdna2RingPut(Sdma, (ULONG)(TestMc >> 32));
    Rdna2RingPut(Sdma, 0);
    Rdna2RingPut(Sdma, 0xDEADBEEF);
    Rdna2RingCommit(Adapter);

    for (i = 0; i < 200 && *Test != 0xDEADBEEF; i++)
        Rdna2SleepMs(1);

    if (*Test != 0xDEADBEEF)
    {
        Rdna2SdmaDump(Adapter, "ring test failed");
        return STATUS_IO_TIMEOUT;
    }
    Rdna2SdmaIdleWait(Adapter, 100);
    Rdna2Log("rdna2: SDMA0 ring test passed in about %lu ms\n", i);

    /* 2. Through the GART into a page of system memory and back */
    Low.QuadPart = 0;
    High.QuadPart = -1;
    Skip.QuadPart = 0;
    Page = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, Low, High, Skip, MmCached);
    if (!Page)
        return STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; i < PAGE_SIZE / 4; i++)
        Page[i] = 0x11110000 + i;

    Pfn = (PFN_NUMBER)(MmGetPhysicalAddress(Page).QuadPart >> PAGE_SHIFT);
    Status = Rdna2GartMap(Adapter, 1, &Pfn, &Range);
    if (!NT_SUCCESS(Status))
    {
        MmFreeContiguousMemorySpecifyCache(Page, PAGE_SIZE, MmCached);
        return Status;
    }

    /* Read: system page -> scratch in the carve-out; write: scratch -> back to its second half */
    RtlZeroMemory(Adapter->Scratch.Cpu, PAGE_SIZE);
    Rdna2RingPut(Sdma, SDMA_PKT_HEADER(SDMA_OP_COPY, SDMA_SUBOP_COPY_LINEAR));
    Rdna2RingPut(Sdma, PAGE_SIZE / 2 - 1);
    Rdna2RingPut(Sdma, 0);
    Rdna2RingPut(Sdma, (ULONG)Range.Mc);
    Rdna2RingPut(Sdma, (ULONG)(Range.Mc >> 32));
    Rdna2RingPut(Sdma, (ULONG)Adapter->Scratch.Mc);
    Rdna2RingPut(Sdma, (ULONG)(Adapter->Scratch.Mc >> 32));
    Rdna2RingGcr(Sdma);
    Rdna2RingPut(Sdma, SDMA_PKT_HEADER(SDMA_OP_COPY, SDMA_SUBOP_COPY_LINEAR));
    Rdna2RingPut(Sdma, PAGE_SIZE / 2 - 1);
    Rdna2RingPut(Sdma, 0);
    Rdna2RingPut(Sdma, (ULONG)Adapter->Scratch.Mc);
    Rdna2RingPut(Sdma, (ULONG)(Adapter->Scratch.Mc >> 32));
    Rdna2RingPut(Sdma, (ULONG)(Range.Mc + PAGE_SIZE / 2));
    Rdna2RingPut(Sdma, (ULONG)((Range.Mc + PAGE_SIZE / 2) >> 32));
    Rdna2RingGcr(Sdma);
    Rdna2RingCommit(Adapter);

    if (!Rdna2SdmaIdleWait(Adapter, 200))
    {
        Rdna2SdmaDump(Adapter, "GART copy test hung");
        Status = STATUS_IO_TIMEOUT;
    }
    else
    {
        /* The first half twice now */
        KeMemoryBarrier();
        for (i = 0; i < PAGE_SIZE / 4; i++)
        {
            if (Page[i] != 0x11110000 + (i % (PAGE_SIZE / 8)))
                Bad++;
        }

        if (Bad)
        {
            Rdna2Log("rdna2: GART copy test: %lu of %lu dwords wrong (scratch[0] 0x%08lx, page[512] 0x%08lx)\n",
                     Bad, PAGE_SIZE / 4, *(PULONG)Adapter->Scratch.Cpu, Page[PAGE_SIZE / 8]);
            Rdna2GmcReportFault(Adapter);
            Status = STATUS_DATA_ERROR;
        }
        else
        {
            Rdna2Log("rdna2: SDMA0 read and wrote system memory through the GART\n");
        }
    }

    Rdna2GartUnmap(Adapter, &Range);
    if (NT_SUCCESS(Status) || Status == STATUS_DATA_ERROR)
        MmFreeContiguousMemorySpecifyCache(Page, PAGE_SIZE, MmCached);
    return Status;
}

/* SCHEDULER SIDE *************************************************************/

static
NTSTATUS
NTAPI
Rdna2KmdSubmitCommand(
    _In_ PVOID AdapterContext,
    _In_ const RXGK_SUBMIT_COMMAND *Submit)
{
    PRDNA2_ADAPTER Adapter = AdapterContext;
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    ULONGLONG Ib = Submit->DmaBuffer.GpuAddress;
    ULONG Dwords = Submit->DmaBuffer.Length / 4;
    NTSTATUS Status;

    if (Submit->NodeOrdinal != RDNA2_SDMA_NODE)
        return STATUS_INVALID_PARAMETER;

    /* Only what this driver built, in its own memory */
    if (!Dwords || (Submit->DmaBuffer.Length & 3) || (Ib & 31) ||
        !Rdna2VramRangeIsOurs(Adapter, Ib, Submit->DmaBuffer.Length))
    {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLockAtDpcLevel(&Sdma->Lock);

    if (!Sdma->Ready || Sdma->Wedged)
    {
        Status = STATUS_DEVICE_NOT_READY;
    }
    else if (Sdma->InFlightCount == RDNA2_SDMA_IN_FLIGHT ||
             Sdma->Wptr + RDNA2_PACKET_MAX - Sdma->Retired > RDNA2_RING_DWORDS - 16)
    {
        Status = STATUS_DEVICE_BUSY;
    }
    else
    {
        RDNA2_IN_FLIGHT *Packet;

        Rdna2RingGcr(Sdma);

        /* The IB packet must end on 8 dwords */
        Rdna2RingNops(Sdma, (ULONG)(2 - (Sdma->Wptr & 7)) & 7);
        Rdna2RingPut(Sdma, SDMA_PKT_HEADER(SDMA_OP_INDIRECT, 0) | SDMA_PKT_INDIRECT_VMID(0));
        Rdna2RingPut(Sdma, (ULONG)Ib & 0xFFFFFFE0);
        Rdna2RingPut(Sdma, (ULONG)(Ib >> 32));
        Rdna2RingPut(Sdma, Dwords);
        Rdna2RingPut(Sdma, 0);
        Rdna2RingPut(Sdma, 0);

        Rdna2RingGcr(Sdma);
        Rdna2RingFence(Sdma, Submit->SubmissionFenceId);
        Rdna2RingCommit(Adapter);

        Packet = &Sdma->InFlight[(Sdma->InFlightFirst + Sdma->InFlightCount) % RDNA2_SDMA_IN_FLIGHT];
        Packet->Fence = Submit->SubmissionFenceId;
        Packet->RingEnd = Sdma->Wptr;
        Sdma->InFlightCount++;
        Sdma->LastFence = Submit->SubmissionFenceId;
        Sdma->Packets++;
        Status = STATUS_SUCCESS;
    }

    KeReleaseSpinLockFromDpcLevel(&Sdma->Lock);
    return Status;
}

static
UINT
NTAPI
Rdna2KmdQueryCurrentFence(
    _In_ PVOID AdapterContext,
    _In_ UINT NodeOrdinal)
{
    PRDNA2_ADAPTER Adapter = AdapterContext;

    if (NodeOrdinal != RDNA2_SDMA_NODE)
        return 0;
    return Rdna2SdmaFence(&Adapter->Sdma);
}

static
NTSTATUS
NTAPI
Rdna2KmdResetEngine(
    _In_ PVOID AdapterContext,
    _In_ UINT NodeOrdinal)
{
    PRDNA2_ADAPTER Adapter = AdapterContext;
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    KIRQL OldIrql;
    UINT Fence;

    if (NodeOrdinal != RDNA2_SDMA_NODE)
        return STATUS_INVALID_PARAMETER;

    Rdna2SdmaDump(Adapter, "hung, resetting");

    KeAcquireSpinLock(&Sdma->Lock, &OldIrql);

    if (!Sdma->Ready)
    {
        KeReleaseSpinLock(&Sdma->Lock, OldIrql);
        return STATUS_DEVICE_NOT_READY;
    }

    /* What completed stays completed, the rest is dropped */
    Fence = Rdna2SdmaFence(Sdma);
    Rdna2SdmaHalt(Adapter);
    Rdna2SdmaStartHw(Adapter);
    *(volatile ULONG *)(Sdma->Wb.Cpu + RDNA2_WB_FENCE) = Fence;

    Sdma->CompletedFence = Fence;
    Sdma->InFlightFirst = 0;
    Sdma->InFlightCount = 0;
    Sdma->Resets++;

    KeReleaseSpinLock(&Sdma->Lock, OldIrql);

    Rdna2Log("rdna2: SDMA0 reset, last fence %u\n", Fence);
    return STATUS_SUCCESS;
}

VOID
Rdna2FillKmdFunctions(
    _In_ PRDNA2_ADAPTER Adapter,
    _Out_ PRXGK_KMD_FUNCTIONS Kmd)
{
    RtlZeroMemory(Kmd, sizeof(*Kmd));
    Kmd->Size = sizeof(*Kmd);
    Kmd->Version = RXGK_KMD_INTERFACE_VERSION;
    Kmd->AdapterContext = Adapter;
    Kmd->VendorId = Adapter->VendorId;
    Kmd->DeviceId = Adapter->DeviceId;
    Kmd->NodeCount = 1;
    Kmd->Nodes[0].Type = RxgkNodeCopy;
    Kmd->Nodes[0].MaxInFlight = RDNA2_SDMA_NODE_IN_FLIGHT;
    RtlStringCbCopyW(Kmd->Nodes[0].Name, sizeof(Kmd->Nodes[0].Name), L"SDMA0");
    RtlStringCbCopyW(Kmd->Description, sizeof(Kmd->Description), Adapter->Name);

    Kmd->SubmitCommand = Rdna2KmdSubmitCommand;
    Kmd->ResetEngine = Rdna2KmdResetEngine;
    Kmd->QueryCurrentFence = Rdna2KmdQueryCurrentFence;

    if (Rdna2Config.Accel)
    {
        Kmd->BindPrimary = Rdna2KmdBindPrimary;
        Kmd->PresentBlt = Rdna2KmdPresentBlt;
        Kmd->UnbindPrimary = Rdna2KmdUnbindPrimary;
    }
}

/* COMPLETION *****************************************************************/

/* DISPATCH_LEVEL: from the poll timer, or the present path that raised */
VOID
Rdna2SdmaService(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Notify;
    BOOLEAN Progress = FALSE;
    UINT Fence;

    KeAcquireSpinLockAtDpcLevel(&Sdma->Lock);

    if (!Sdma->Ready)
    {
        KeReleaseSpinLockFromDpcLevel(&Sdma->Lock);
        return;
    }

    Fence = Rdna2SdmaFence(Sdma);
    while (Sdma->InFlightCount)
    {
        RDNA2_IN_FLIGHT *Packet = &Sdma->InFlight[Sdma->InFlightFirst];

        if ((INT)(Fence - Packet->Fence) < 0)
            break;

        Sdma->Retired = Packet->RingEnd;
        Sdma->InFlightFirst = (Sdma->InFlightFirst + 1) % RDNA2_SDMA_IN_FLIGHT;
        Sdma->InFlightCount--;
        Progress = TRUE;
    }

    if (Progress)
        Sdma->CompletedFence = Fence;

    KeReleaseSpinLockFromDpcLevel(&Sdma->Lock);

    if (Progress && Adapter->Registered)
    {
        RtlZeroMemory(&Notify, sizeof(Notify));
        Notify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        Notify.DmaCompleted.SubmissionFenceId = Fence;
        Notify.DmaCompleted.NodeOrdinal = RDNA2_SDMA_NODE;
        Adapter->Sched.NotifyInterrupt(Adapter->Sched.Adapter, &Notify);
        Adapter->Sched.QueueDpc(Adapter->Sched.Adapter);
    }
}

VOID
NTAPI
Rdna2PollDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PRDNA2_ADAPTER Adapter = DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (Adapter->Sdma.InFlightCount)
        Rdna2SdmaService(Adapter);
}

/* BRING UP *******************************************************************/

NTSTATUS
Rdna2SdmaInitialize(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    LARGE_INTEGER Due;
    NTSTATUS Status;

    PAGED_CODE();

    Status = Rdna2VramAllocate(Adapter, RDNA2_SDMA_RING_SIZE, PAGE_SIZE, &Sdma->Ring);
    if (NT_SUCCESS(Status))
        Status = Rdna2VramAllocate(Adapter, PAGE_SIZE, PAGE_SIZE, &Sdma->Wb);
    if (!NT_SUCCESS(Status))
        return Status;

    Rdna2SdmaDump(Adapter, "before start");
    Rdna2SdmaStartHw(Adapter);
    Rdna2SdmaDump(Adapter, "started");
    

    Status = Rdna2SdmaSelfTest(Adapter);
    if (!NT_SUCCESS(Status))
    {
        Rdna2SdmaHalt(Adapter);
        return Status;
    }

    Sdma->LastFence = 0;
    Sdma->CompletedFence = 0;
    Sdma->InFlightFirst = 0;
    Sdma->InFlightCount = 0;
    Sdma->Ready = TRUE;

    Due.QuadPart = -10000LL * RDNA2_POLL_MS;
    KeSetTimerEx(&Adapter->PollTimer, Due, RDNA2_POLL_MS, &Adapter->PollDpc);
    return STATUS_SUCCESS;
}

VOID
Rdna2SdmaShutdown(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_SDMA Sdma = &Adapter->Sdma;
    KIRQL OldIrql;

    KeCancelTimer(&Adapter->PollTimer);
    KeFlushQueuedDpcs();

    KeAcquireSpinLock(&Sdma->Lock, &OldIrql);
    if (Sdma->Ready)
    {
        Sdma->Ready = FALSE;
        Rdna2SdmaHalt(Adapter);
    }
    KeReleaseSpinLock(&Sdma->Lock, OldIrql);
}
