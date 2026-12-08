/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SDMA0 on the present path of win32k
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"
#include <pseh/pseh2.h>

/*
 * The shadow buffer of win32k goes into the GART (snooped, it is cached
 * memory), the scan out is the frame buffer of the firmware in the
 * carve-out. One linear sub-window copy per damaged rectangle, all in one
 * indirect buffer through the GPU scheduler. Whatever fails, win32k copies
 * with the processor.
 */

#define RDNA2_ACCEL_PRIORITY        7
#define RDNA2_ACCEL_SPIN_US         3000
#define RDNA2_ACCEL_WAIT_MS         1000
#define RDNA2_ACCEL_UNBIND_WAIT_MS  10000
#define RDNA2_ACCEL_BATCH_SIZE      (16 * 1024)
#define RDNA2_SUBWIN_DWORDS         13
#define RDNA2_ACCEL_MAX_RECTS       ((RDNA2_ACCEL_BATCH_SIZE / 4 - 8) / RDNA2_SUBWIN_DWORDS)
#define RDNA2_ACCEL_MAX_DIM         16383
#define RDNA2_ACCEL_REPORT_EVERY    4096
#define RDNA2_ACCEL_MAX_WORK        RDNA2_ACCEL_MAX_RECTS

static LONGLONG Rdna2QpcFrequency;

static VOID Rdna2FlipDisable(_In_ PRDNA2_ADAPTER Adapter, _In_ PCSTR Why);

/* HELPERS ********************************************************************/

static
BOOLEAN
Rdna2AccelWaitPending(
    _In_ PRDNA2_ACCEL Accel,
    _In_ ULONG TimeoutMs)
{
    LARGE_INTEGER Timeout;

    if (!Accel->Pending)
        return TRUE;

    Timeout.QuadPart = -10000LL * TimeoutMs;
    if (KeWaitForSingleObject(&Accel->Done.Event, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
        return FALSE;

    Accel->Pending = FALSE;
    return TRUE;
}

static
VOID
Rdna2AccelReleasePrimary(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;

    if (Accel->Shadow.PageCount)
        Rdna2GartUnmap(Adapter, &Accel->Shadow);

    if (Accel->ShadowMdl)
    {
        MmUnlockPages(Accel->ShadowMdl);
        IoFreeMdl(Accel->ShadowMdl);
        Accel->ShadowMdl = NULL;
    }

    Accel->FrontMc = 0;
    Accel->ShadowMc = 0;
    Accel->Bound = FALSE;
}

static
VOID
Rdna2AccelUnbindLocked(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;

    if (!Accel->Bound)
        return;

    /* win32k draws into the firmware buffer itself from now on */
    Rdna2FlipDisable(Adapter, "unbind");

    if (!Rdna2AccelWaitPending(Accel, RDNA2_ACCEL_UNBIND_WAIT_MS))
    {
        /* SDMA may still read the shadow pages: better leak than corrupt */
        Rdna2Log("rdna2: a present never retired, the primary stays mapped\n");
        Accel->Stuck = TRUE;
        Accel->Bound = FALSE;
        return;
    }

    Rdna2AccelReleasePrimary(Adapter);
    Rdna2Log("rdna2: primary unbound after %I64u presents on SDMA0\n", Accel->Presents);
}

static
VOID
Rdna2AccelRenewContext(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    PVOID Context = NULL;
    NTSTATUS Status;

    if (Accel->Context)
    {
        Adapter->Sched.DestroyContext(Accel->Context);
        Accel->Context = NULL;
    }

    Status = Adapter->Sched.CreateContext(Adapter->Sched.Adapter, 0, RDNA2_ACCEL_PRIORITY, &Context);
    if (NT_SUCCESS(Status))
        Accel->Context = Context;
    else
        Accel->Ready = FALSE;
}

/* FLIP ***********************************************************************/

/*
 * Two scan outs: the firmware frame buffer and Back. A present copies into
 * the one not shown, then writes its address to HUBP. DCN takes the address
 * at the next vertical blank (SURFACE_FLIP_TYPE 0), so the panel never shows
 * two frames at once. The buffer that was shown is written again only once
 * SURFACE_FLIP_PENDING says the flip latched. Whatever goes wrong, the
 * firmware buffer gets the whole frame and is shown again.
 */

#define RDNA2_FLIP_WAIT_US          50000   /* three frames at 60 Hz */

static
BOOLEAN
Rdna2FlipPending(
    _In_ PRDNA2_ADAPTER Adapter)
{
    return FGET(RDCN(Adapter, regHUBPREQ0_DCSURF_FLIP_CONTROL, HUBPREQ, Adapter->Display.Pipe),
                HUBPREQ0_DCSURF_FLIP_CONTROL, SURFACE_FLIP_PENDING) != 0;
}

/* The last flip latched. FALSE: it never did */
static
BOOLEAN
Rdna2FlipWait(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    ULONG Us;

    for (Us = 0; Us < RDNA2_FLIP_WAIT_US; )
    {
        if (!Rdna2FlipPending(Adapter))
        {
            Accel->FlipWaitMaxUs = max(Accel->FlipWaitMaxUs, Us);
            return TRUE;
        }

        /* Spin the first half millisecond, the blank is usually that close */
        if (Us < 500)
        {
            KeStallExecutionProcessor(25);
            Us += 25;
        }
        else
        {
            Rdna2SleepMs(1);
            Us += 1000;
        }
    }

    return FALSE;
}

static
VOID
Rdna2FlipTo(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONGLONG Mc)
{
    ULONG Pipe = Adapter->Display.Pipe;
    ULONG Tmp;

    /* At the vertical blank, not right away */
    Tmp = RDCN(Adapter, regHUBPREQ0_DCSURF_FLIP_CONTROL, HUBPREQ, Pipe);
    WDCN(Adapter, regHUBPREQ0_DCSURF_FLIP_CONTROL, HUBPREQ, Pipe,
         FSET(Tmp, HUBPREQ0_DCSURF_FLIP_CONTROL, SURFACE_FLIP_TYPE, 0));

    /* hubp2_program_surface_flip_and_addr: the low half last, it starts the flip */
    Tmp = RDCN(Adapter, regHUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, HUBPREQ, Pipe);
    WDCN(Adapter, regHUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, HUBPREQ, Pipe,
         FSET(Tmp, HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, PRIMARY_SURFACE_ADDRESS_HIGH, (ULONG)(Mc >> 32)));
    WDCN(Adapter, regHUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS, HUBPREQ, Pipe, (ULONG)Mc);
}

/* Back to the firmware frame buffer, complete. Accel lock held */
static
VOID
Rdna2FlipDisable(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ PCSTR Why)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    ULONG y;

    if (!Accel->Flip)
        return;

    Accel->Flip = FALSE;

    if (Accel->Shown != 0)
    {
        /* The processor: whatever SDMA did may be what failed */
        for (y = 0; y < Accel->Height; y++)
        {
            RtlCopyMemory(Accel->FrontCpu + (SIZE_T)y * Accel->FrontPitch,
                          Accel->ShadowCpu + (SIZE_T)y * Accel->ShadowPitch,
                          (SIZE_T)Accel->Width * 4);
        }

        Rdna2FlipWait(Adapter);
        Rdna2FlipTo(Adapter, Accel->ScanMc[0]);
        Rdna2FlipWait(Adapter);
        Accel->Shown = 0;
    }

    Rdna2Log("rdna2: flip off after %I64u flips (%s), longest wait for a blank %lu us\n",
             Accel->Flips, Why, Accel->FlipWaitMaxUs);
}

/* Accel lock held, the primary bound */
static
VOID
Rdna2FlipEnable(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ const RXGK_PRIMARY_DESC *Desc)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    PRDNA2_DISPLAY Display = &Adapter->Display;
    ULONG Bytes = Accel->FrontPitch * Accel->Height;

    if (!Rdna2Config.Flip)
        return;

    /* Only the primary that HUBP scans out, linear, at the pitch HUBP reads */
    if (!Rdna2DcnIsScanOut(Adapter, Accel->FrontMc) || Display->SwMode != 0 ||
        Display->PitchPixels * 4 != Accel->FrontPitch)
    {
        Rdna2Log("rdna2: no flip: primary MC 0x%I64x pitch %lu, scan out MC 0x%I64x pitch %lu px, swizzle %lu\n",
                 Accel->FrontMc, Accel->FrontPitch, Display->SurfaceMc, Display->PitchPixels, Display->SwMode);
        return;
    }

    /* The region only grows: the second buffer is kept for the next bind */
    if (Accel->Back.Size < Bytes)
    {
        if (Accel->Back.Size ||
            !NT_SUCCESS(Rdna2VramAllocate(Adapter, Bytes, 64 * 1024, &Accel->Back)))
        {
            Rdna2Log("rdna2: no flip: no room for a second %lu KB scan out\n", Bytes >> 10);
            return;
        }
    }

    if (!Rdna2FlipWait(Adapter))
    {
        Rdna2Log("rdna2: no flip: a flip of the firmware never latched\n");
        return;
    }

    Accel->ScanMc[0] = Accel->FrontMc;
    Accel->ScanMc[1] = Accel->Back.Mc;
    Accel->Shown = 0;
    Accel->FlipAll = TRUE;
    Accel->PrevCount = 0;
    Accel->FrontCpu = Desc->FrontBits;
    Accel->ShadowCpu = Desc->ShadowBits;
    Accel->Flip = TRUE;

    Rdna2Log("rdna2: flip on: scan outs at MC 0x%I64x and 0x%I64x, swapped at the vertical blank\n",
             Accel->ScanMc[0], Accel->ScanMc[1]);
}

/* BINDING ********************************************************************/

/* The scan out is mapped by the miniport through BAR 0 or at its physical address */
static
NTSTATUS
Rdna2AccelMapFront(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ const RXGK_PRIMARY_DESC *Desc)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    ULONG Bytes = (Desc->Height - 1) * (ULONG)Desc->FrontPitch + Desc->Width * 4;
    ULONGLONG First, Last, Offset;

    First = (ULONGLONG)MmGetPhysicalAddress(Desc->FrontBits).QuadPart;
    Last = (ULONGLONG)MmGetPhysicalAddress((PUCHAR)Desc->FrontBits + Bytes - 1).QuadPart;

    if (!First || Last - First != Bytes - 1)
    {
        Rdna2Log("rdna2: the scan out is not one physical range (0x%I64x..0x%I64x)\n", First, Last);
        return STATUS_NOT_SUPPORTED;
    }

    if (First >= (ULONGLONG)Adapter->VramBar.QuadPart &&
        Last < (ULONGLONG)Adapter->VramBar.QuadPart + Adapter->VramBarSize)
    {
        Offset = First - Adapter->VramBar.QuadPart;
    }
    else if (Adapter->FbPhys && First >= Adapter->FbPhys && Last < Adapter->FbPhys + Adapter->VramSize)
    {
        Offset = First - Adapter->FbPhys;
    }
    else
    {
        Rdna2Log("rdna2: the scan out at 0x%I64x is not in the carve-out of this GPU\n", First);
        return STATUS_NOT_SUPPORTED;
    }

    if (Offset + Bytes > Adapter->VramSize)
        return STATUS_NOT_SUPPORTED;

    Accel->FrontMc = Adapter->FbStart + Offset;

    if (!Rdna2DcnIsScanOut(Adapter, Accel->FrontMc))
        Rdna2Log("rdna2: the primary at MC 0x%I64x is not what the display scans out\n", Accel->FrontMc);

    return STATUS_SUCCESS;
}

static
NTSTATUS
Rdna2AccelMapShadow(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ const RXGK_PRIMARY_DESC *Desc)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    ULONG Bytes = (Desc->Height - 1) * (ULONG)Desc->ShadowPitch + Desc->Width * 4;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Pages;
    PMDL Mdl;

    Mdl = IoAllocateMdl(Desc->ShadowBits, Bytes, FALSE, FALSE, NULL);
    if (!Mdl)
        return STATUS_INSUFFICIENT_RESOURCES;

    _SEH2_TRY
    {
        MmProbeAndLockPages(Mdl, KernelMode, IoReadAccess);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    if (!NT_SUCCESS(Status))
    {
        IoFreeMdl(Mdl);
        return Status;
    }

    Accel->ShadowMdl = Mdl;
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(Mdl), Bytes);

    Status = Rdna2GartMap(Adapter, Pages, MmGetMdlPfnArray(Mdl), &Accel->Shadow);
    if (!NT_SUCCESS(Status))
        return Status;

    Accel->ShadowMc = Accel->Shadow.Mc + BYTE_OFFSET(Desc->ShadowBits);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
Rdna2KmdBindPrimary(
    _In_ PVOID AdapterContext,
    _In_ const RXGK_PRIMARY_DESC *Desc)
{
    PRDNA2_ADAPTER Adapter = AdapterContext;
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    NTSTATUS Status;

    PAGED_CODE();

    if (Desc->Size != sizeof(*Desc) || Desc->BitsPerPixel != 32 ||
        !Desc->Width || !Desc->Height ||
        Desc->Width > RDNA2_ACCEL_MAX_DIM || Desc->Height > RDNA2_ACCEL_MAX_DIM ||
        !Desc->FrontBits || !Desc->ShadowBits ||
        Desc->FrontPitch <= 0 || Desc->ShadowPitch <= 0 ||
        (Desc->FrontPitch & 3) || (Desc->ShadowPitch & 3) ||
        (ULONG)Desc->FrontPitch < Desc->Width * 4 || (ULONG)Desc->ShadowPitch < Desc->Width * 4 ||
        ((ULONG_PTR)Desc->FrontBits & 3) || ((ULONG_PTR)Desc->ShadowBits & 3))
    {
        Rdna2Log("rdna2: a %lux%lu primary at %lu bpp (pitches %ld/%ld) is not for SDMA\n",
                 Desc->Width, Desc->Height, Desc->BitsPerPixel, Desc->FrontPitch, Desc->ShadowPitch);
        return STATUS_NOT_SUPPORTED;
    }

    ExAcquireFastMutex(&Accel->Lock);

    if (!Accel->Ready)
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Exit;
    }

    Rdna2AccelUnbindLocked(Adapter);
    if (Accel->Stuck)
    {
        Status = STATUS_DEVICE_HARDWARE_ERROR;
        goto Exit;
    }

    Status = Rdna2AccelMapFront(Adapter, Desc);
    if (NT_SUCCESS(Status))
        Status = Rdna2AccelMapShadow(Adapter, Desc);
    if (!NT_SUCCESS(Status))
    {
        Rdna2AccelReleasePrimary(Adapter);
        goto Exit;
    }

    Accel->Width = Desc->Width;
    Accel->Height = Desc->Height;
    Accel->FrontPitch = (ULONG)Desc->FrontPitch;
    Accel->ShadowPitch = (ULONG)Desc->ShadowPitch;
    Accel->Bound = TRUE;

    Rdna2Log("rdna2: primary %lux%lu on SDMA0: scan out at MC 0x%I64x, shadow at GART 0x%I64x (%lu pages)\n",
             Desc->Width, Desc->Height, Accel->FrontMc, Accel->ShadowMc, Accel->Shadow.PageCount);

    Rdna2FlipEnable(Adapter, Desc);

Exit:
    ExReleaseFastMutex(&Accel->Lock);
    return Status;
}

VOID
NTAPI
Rdna2KmdUnbindPrimary(
    _In_ PVOID AdapterContext)
{
    PRDNA2_ADAPTER Adapter = AdapterContext;

    PAGED_CODE();

    ExAcquireFastMutex(&Adapter->Accel.Lock);
    Rdna2AccelUnbindLocked(Adapter);
    ExReleaseFastMutex(&Adapter->Accel.Lock);
}

/* PRESENT ********************************************************************/

/* The fence is read here first: the timer only ticks every few milliseconds */
static
NTSTATUS
Rdna2AccelWaitDone(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    LARGE_INTEGER Timeout;
    KIRQL OldIrql;
    ULONG Spun;

    for (Spun = 0; Spun < RDNA2_ACCEL_SPIN_US; Spun += 20)
    {
        if (KeReadStateEvent(&Accel->Done.Event))
            return STATUS_SUCCESS;

        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Rdna2SdmaService(Adapter);
        KeLowerIrql(OldIrql);

        KeStallExecutionProcessor(20);
    }

    Timeout.QuadPart = -10000LL * RDNA2_ACCEL_WAIT_MS;
    if (KeWaitForSingleObject(&Accel->Done.Event, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
Rdna2KmdPresentBlt(
    _In_ PVOID AdapterContext,
    _In_ ULONG Count,
    _In_reads_(Count) const RECTL *Rects)
{
    PRDNA2_ADAPTER Adapter = AdapterContext;
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    RXGK_DMA_BUFFER Buffer;
    ULONGLONG Pixels = 0;
    ULONG n = 0, i, Copies = 0, Us;
    ULONG FrontPitch, ShadowPitch;
    volatile ULONG *Ib;
    ULONGLONG DstMc;
    RECTL *Work;
    ULONG WorkCount;
    NTSTATUS Status;

    if (!Count || Count > RDNA2_ACCEL_MAX_RECTS || !Rects)
        return STATUS_INVALID_PARAMETER;

    ExAcquireFastMutex(&Accel->Lock);

    if (!Accel->Bound || !Accel->Ready)
    {
        Status = STATUS_INVALID_DEVICE_STATE;
        goto Exit;
    }

    if (!Rdna2AccelWaitPending(Accel, 0))
    {
        Status = STATUS_DEVICE_BUSY;
        goto Fail;
    }

    if (!Accel->Context)
    {
        Rdna2AccelRenewContext(Adapter);
        if (!Accel->Context)
        {
            Status = STATUS_DEVICE_NOT_READY;
            goto Fail;
        }
    }

    FrontPitch = Accel->FrontPitch / 4;
    ShadowPitch = Accel->ShadowPitch / 4;
    Ib = (volatile ULONG *)Accel->Batch.Cpu;

    /* With the flip: into the buffer not shown, which also lacks what the
     * last present put into the other one */
    DstMc = Accel->FrontMc;
    Work = (RECTL *)Rects;
    WorkCount = Count;
    if (Accel->Flip)
    {
        if (!Rdna2FlipWait(Adapter))
        {
            Rdna2FlipDisable(Adapter, "a flip never latched");
        }
        else
        {
            DstMc = Accel->ScanMc[Accel->Shown ^ 1];
            Work = Accel->WorkRects;
            if (Accel->FlipAll || Count + Accel->PrevCount > RDNA2_ACCEL_MAX_WORK)
            {
                Work[0].left = Work[0].top = 0;
                Work[0].right = (LONG)Accel->Width;
                Work[0].bottom = (LONG)Accel->Height;
                WorkCount = 1;
            }
            else
            {
                RtlCopyMemory(Work, Rects, Count * sizeof(RECTL));
                RtlCopyMemory(Work + Count, Accel->PrevRects, Accel->PrevCount * sizeof(RECTL));
                WorkCount = Count + Accel->PrevCount;
            }
        }
    }

    for (i = 0; i < WorkCount; i++)
    {
        LONG Left = max(Work[i].left, 0);
        LONG Top = max(Work[i].top, 0);
        LONG Right = min(Work[i].right, (LONG)Accel->Width);
        LONG Bottom = min(Work[i].bottom, (LONG)Accel->Height);
        ULONG Width, Height;

        if (Right <= Left || Bottom <= Top)
            continue;

        Width = (ULONG)(Right - Left);
        Height = (ULONG)(Bottom - Top);

        /* Same coordinates on both sides: the surfaces are the same size */
        Ib[n++] = SDMA_PKT_HEADER(SDMA_OP_COPY, SDMA_SUBOP_COPY_LINEAR_SUB_WIND) | SDMA_PKT_SUBWIN_ELEMENTSIZE(2);
        Ib[n++] = (ULONG)Accel->ShadowMc;
        Ib[n++] = (ULONG)(Accel->ShadowMc >> 32);
        Ib[n++] = (ULONG)Left | ((ULONG)Top << 16);
        Ib[n++] = (ShadowPitch - 1) << 13;
        Ib[n++] = ShadowPitch * Accel->Height - 1;
        Ib[n++] = (ULONG)DstMc;
        Ib[n++] = (ULONG)(DstMc >> 32);
        Ib[n++] = (ULONG)Left | ((ULONG)Top << 16);
        Ib[n++] = (FrontPitch - 1) << 13;
        Ib[n++] = FrontPitch * Accel->Height - 1;
        Ib[n++] = (Width - 1) | ((Height - 1) << 16);
        Ib[n++] = 0;

        Copies++;
        Pixels += (ULONGLONG)Width * Height;
    }

    if (!Copies)
    {
        Status = STATUS_SUCCESS;
        goto Exit;
    }

    /* sdma_v5_2_ring_pad_ib */
    while (n & 7)
        Ib[n++] = SDMA_PKT_HEADER(SDMA_OP_NOP, 0);

    RtlZeroMemory(&Buffer, sizeof(Buffer));
    Buffer.GpuAddress = Accel->Batch.Mc;
    Buffer.Length = n * sizeof(ULONG);
    Buffer.CpuAddress = (PVOID)Ib;

    KeMemoryBarrier();

    Status = Adapter->Sched.Submit(Accel->Context, &Buffer, &Accel->Done);
    if (!NT_SUCCESS(Status))
    {
        Rdna2AccelRenewContext(Adapter);
        goto Fail;
    }

    Status = Rdna2AccelWaitDone(Adapter);
    if (Status == STATUS_IO_TIMEOUT)
    {
        /* It still retires, TDR at the latest: the batch waits for that */
        Accel->Pending = TRUE;
        goto Fail;
    }

    Status = Accel->Done.Status;
    if (!NT_SUCCESS(Status))
    {
        Rdna2AccelRenewContext(Adapter);
        goto Fail;
    }

    /* The frame is whole in the back buffer: show it at the next blank */
    if (Accel->Flip)
    {
        Rdna2FlipTo(Adapter, DstMc);
        Accel->Shown ^= 1;
        Accel->Flips++;
        Accel->FlipAll = (Count > ARRAYSIZE(Accel->PrevRects));
        Accel->PrevCount = Accel->FlipAll ? 0 : Count;
        if (!Accel->FlipAll)
            RtlCopyMemory(Accel->PrevRects, Rects, Count * sizeof(RECTL));
    }

    Us = (ULONG)(((Accel->Done.CompletedQpc.QuadPart - Accel->Done.QueuedQpc.QuadPart) * 1000000) /
                 max(Rdna2QpcFrequency, 1));
    Accel->Presents++;
    Accel->Rects += Copies;
    Accel->Pixels += Pixels;
    Accel->TotalUs += Us;
    Accel->MaxUs = max(Accel->MaxUs, Us);

    if (Accel->Presents == 1 || (Accel->Presents % RDNA2_ACCEL_REPORT_EVERY) == 0)
    {
        Rdna2Log("rdna2: %I64u presents on SDMA0, %I64u rects, %I64u Mpixels, %I64u us average, %lu us at most, %I64u failed\n",
                 Accel->Presents, Accel->Rects, Accel->Pixels >> 20,
                 Accel->TotalUs / Accel->Presents, Accel->MaxUs, Accel->Failures);
    }

    goto Exit;

Fail:
    /* The processor takes over: it writes the firmware buffer */
    Rdna2FlipDisable(Adapter, "a present failed");

    if (++Accel->Failures <= 8)
    {
        Rdna2Log("rdna2: a present on SDMA0 failed (0x%lx), the processor copies it\n", Status);
        Rdna2GmcReportFault(Adapter);
    }

Exit:
    ExReleaseFastMutex(&Accel->Lock);
    return Status;
}

/* SETUP **********************************************************************/

VOID
Rdna2AccelPrepare(
    _In_ PRDNA2_ADAPTER Adapter)
{
    LARGE_INTEGER Frequency;

    RtlZeroMemory(&Adapter->Accel, sizeof(Adapter->Accel));
    ExInitializeFastMutex(&Adapter->Accel.Lock);

    KeQueryPerformanceCounter(&Frequency);
    Rdna2QpcFrequency = Frequency.QuadPart;
}

NTSTATUS
Rdna2AccelInitialize(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    RDNA2_VRAM Batch;
    PVOID Context = NULL;
    NTSTATUS Status;

    PAGED_CODE();

    if (!Rdna2Config.Accel || !Adapter->Registered)
        return STATUS_NOT_SUPPORTED;

    Status = Rdna2VramAllocate(Adapter, RDNA2_ACCEL_BATCH_SIZE, PAGE_SIZE, &Batch);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = Adapter->Sched.CreateContext(Adapter->Sched.Adapter, 0, RDNA2_ACCEL_PRIORITY, &Context);
    if (!NT_SUCCESS(Status))
        return Status;

    ExAcquireFastMutex(&Accel->Lock);
    Accel->Batch = Batch;
    Accel->Context = Context;
    Accel->Stuck = FALSE;
    Accel->Ready = TRUE;
    ExReleaseFastMutex(&Accel->Lock);

    Rdna2Log("rdna2: SDMA0 is ready for the present of win32k, batch at MC 0x%I64x\n", Batch.Mc);
    return STATUS_SUCCESS;
}

VOID
Rdna2AccelShutdown(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_ACCEL Accel = &Adapter->Accel;
    PVOID Context;

    PAGED_CODE();

    ExAcquireFastMutex(&Accel->Lock);
    Rdna2AccelUnbindLocked(Adapter);
    Accel->Ready = FALSE;
    Context = Accel->Context;
    Accel->Context = NULL;
    if (!Accel->Stuck)
        Rdna2AccelWaitPending(Accel, RDNA2_ACCEL_UNBIND_WAIT_MS);
    ExReleaseFastMutex(&Accel->Lock);

    if (Context)
        Adapter->Sched.DestroyContext(Context);

    if (Accel->Presents || Accel->Failures)
        Rdna2Log("rdna2: SDMA0 did %I64u presents (%I64u rects, %I64u Mpixels), %I64u failed\n",
                 Accel->Presents, Accel->Rects, Accel->Pixels >> 20, Accel->Failures);
}
