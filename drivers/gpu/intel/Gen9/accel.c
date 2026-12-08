/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The blitter on the present path of win32k
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "gen9.h"
#include <pseh/pseh2.h>

#define NDEBUG
#include <debug.h>

/*
 * win32k composes the desktop into a shadow buffer in system memory and puts
 * the damaged rectangles on the scan out at every vertical blank. Here the
 * blitter does that copy instead of the processor:
 *
 *   BindPrimary    the scan out and the shadow buffer get mapped into the
 *                  region of the driver. The scan out uncached, since the
 *                  display engine does not snoop the LLC; the shadow buffer
 *                  write back, it is written by the processor and read
 *                  through the LLC. The frame buffer of the firmware is seen
 *                  by the processor through the aperture (GMADR): its GGTT
 *                  entries tell which pages of stolen memory it really is.
 *   PresentBlt     one XY_SRC_COPY_BLT per rectangle, all in one batch on
 *                  BCS through the GPU scheduler, then a wait for it.
 *   UnbindPrimary  the mappings go, the shadow pages get unlocked.
 *
 * win32k holds its device lock across a present, so nothing draws into the
 * shadow buffer while the blitter reads it. Whatever fails here, win32k
 * copies with the processor: the picture never depends on the blitter.
 */

#define GEN9_ACCEL_PRIORITY         7           /* the top band: late frames show */
#define GEN9_ACCEL_WAIT_MS          1000        /* then the processor copies; TDR is at 2 s */
#define GEN9_ACCEL_UNBIND_WAIT_MS   10000       /* TDR bounds it well before */
#define GEN9_ACCEL_MAX_DIM          8192
#define GEN9_ACCEL_MAX_RECTS        ((PAGE_SIZE / sizeof(ULONG) - 2) / GEN9_XY_SRC_COPY_BLT_DWORDS)
#define GEN9_ACCEL_VERIFY           32          /* simulator: presents compared pixel by pixel */
#define GEN9_ACCEL_REPORT_EVERY     2048

static LONGLONG Gen9AccelQpcFrequency;

/* HELPERS ********************************************************************/

/* The present before has left the batch. Accel lock held */
static
BOOLEAN
Gen9AccelWaitPending(
    _In_ PGEN9_ACCEL Accel,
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

/* Everything of the primary goes. Nothing on the engine uses it any more */
static
VOID
Gen9AccelReleasePrimary(
    _In_ PGEN9_ADAPTER Adapter)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;
    ULONG i;

    if (Accel->Front.PageCount)
    {
        Gen9UnmapPages(Adapter, &Accel->Front);
        if (Accel->Pfns)
        {
            for (i = 0; i < Accel->PfnsCount; i++)
                Gen9SimRemovePage(Adapter, Accel->Pfns[i], (PUCHAR)PAGE_ALIGN(Accel->FrontCpu) + i * PAGE_SIZE);
        }
    }

    if (Accel->Pfns)
    {
        ExFreePoolWithTag(Accel->Pfns, GEN9_TAG);
        Accel->Pfns = NULL;
        Accel->PfnsCount = 0;
    }

    if (Accel->ShadowMdl)
    {
        PMDL Mdl = Accel->ShadowMdl;

        if (Accel->Shadow.PageCount)
        {
            Gen9UnmapPages(Adapter, &Accel->Shadow);

            if (Adapter->Sim && (Mdl->MdlFlags & MDL_MAPPED_TO_SYSTEM_VA))
            {
                PPFN_NUMBER Pfns = MmGetMdlPfnArray(Mdl);
                PUCHAR SysVa = PAGE_ALIGN(Mdl->MappedSystemVa);
                ULONG Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(Mdl), MmGetMdlByteCount(Mdl));

                for (i = 0; i < Pages; i++)
                    Gen9SimRemovePage(Adapter, Pfns[i], SysVa + i * PAGE_SIZE);
            }
        }

        /* Unmaps the system view too, if there is one */
        MmUnlockPages(Mdl);
        IoFreeMdl(Mdl);
        Accel->ShadowMdl = NULL;
    }

    RtlZeroMemory(&Accel->Front, sizeof(Accel->Front));
    RtlZeroMemory(&Accel->Shadow, sizeof(Accel->Shadow));
    Accel->FrontCpu = NULL;
    Accel->ShadowCpu = NULL;
    Accel->Bound = FALSE;
}

/* Accel lock held */
static
VOID
Gen9AccelUnbindLocked(
    _In_ PGEN9_ADAPTER Adapter)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;

    if (!Accel->Bound)
        return;

    if (!Gen9AccelWaitPending(Accel, GEN9_ACCEL_UNBIND_WAIT_MS))
    {
        /* The blitter may still write there: better leak than corrupt */
        DPRINT1("Gen9: a present never retired, the primary stays mapped\n");
        Accel->Stuck = TRUE;
        Accel->Bound = FALSE;
        return;
    }

    Gen9AccelReleasePrimary(Adapter);

    DPRINT1("Gen9: primary unbound after %I64u presents on BCS\n", Accel->Presents);
}

/* A faulted or hung context refuses everything from then on: a new one. Accel lock held */
static
VOID
Gen9AccelRenewContext(
    _In_ PGEN9_ADAPTER Adapter)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;
    PVOID Context = NULL;
    NTSTATUS Status;

    if (Accel->Context)
    {
        Adapter->Sched.DestroyContext(Accel->Context);
        Accel->Context = NULL;
    }

    Status = Adapter->Sched.CreateContext(Adapter->Sched.Adapter, GEN9_ENGINE_BCS,
                                          GEN9_ACCEL_PRIORITY, &Context);
    if (NT_SUCCESS(Status))
    {
        Accel->Context = Context;
    }
    else
    {
        DPRINT1("Gen9: no new BCS context for the present (0x%lx)\n", Status);
        Accel->Ready = FALSE;
    }
}

/* BINDING ********************************************************************/

/* Is the aperture offset scanned out tiled? Then the blitter would write it wrong */
static
BOOLEAN
Gen9AccelScanOutIsLinear(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG ApertureOffset)
{
    ULONG i;

    for (i = 0; i < GEN9_PIPES; i++)
    {
        ULONG Ctl = Gen9Read(Adapter, GEN9_PLANE_CTL_1(i));
        ULONG Surface = Gen9Read(Adapter, GEN9_PLANE_SURF_1(i)) & ~(PAGE_SIZE - 1);

        if (!(Ctl & GEN9_PLANE_CTL_ENABLE) || Surface != (ApertureOffset & ~(PAGE_SIZE - 1)))
            continue;

        if (Ctl & GEN9_PLANE_CTL_TILED_MASK)
        {
            DPRINT1("Gen9: pipe %c scans the frame buffer out tiled (PLANE_CTL 0x%08lx)\n",
                    'A' + (CHAR)i, Ctl);
            return FALSE;
        }
    }

    return TRUE;
}

static
NTSTATUS
Gen9AccelMapFront(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ const RXGK_PRIMARY_DESC *Desc)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;
    PUCHAR Base = PAGE_ALIGN(Desc->FrontBits);
    ULONG Bytes = (Desc->Height - 1) * (ULONG)Desc->FrontPitch + Desc->Width * 4;
    ULONG Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(Desc->FrontBits, Bytes);
    ULONG i, InAperture = 0;
    ULONGLONG FirstAperture = 0;
    PPFN_NUMBER Pfns;
    NTSTATUS Status;

    Pfns = ExAllocatePoolWithTag(NonPagedPool, Pages * sizeof(PFN_NUMBER), GEN9_TAG);
    if (!Pfns)
        return STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; i < Pages; i++)
    {
        PHYSICAL_ADDRESS Phys = MmGetPhysicalAddress(Base + i * PAGE_SIZE);
        ULONGLONG Address = (ULONGLONG)Phys.QuadPart;

        if (!Address)
        {
            DPRINT1("Gen9: the scan out at %p has no physical page\n", Base + i * PAGE_SIZE);
            Status = STATUS_NOT_SUPPORTED;
            goto Fail;
        }

        if (Adapter->GmadrSize &&
            Address >= (ULONGLONG)Adapter->Gmadr.QuadPart &&
            Address < (ULONGLONG)Adapter->Gmadr.QuadPart + Adapter->GmadrSize)
        {
            /* Through the aperture: the GGTT entry has the page behind it */
            ULONG Offset = (ULONG)(Address - Adapter->Gmadr.QuadPart);
            ULONGLONG Pte = Gen9GgttLookup(Adapter, Offset);

            if (!(Pte & GEN9_PAGE_PRESENT))
            {
                DPRINT1("Gen9: aperture offset 0x%08lx of the scan out is not mapped\n", Offset);
                Status = STATUS_NOT_SUPPORTED;
                goto Fail;
            }

            if (!InAperture++)
                FirstAperture = Offset;
            Address = Pte & GEN9_PTE_ADDRESS_MASK;
        }
        else if (!Adapter->Sim)
        {
            /* Memory of another display adapter: not something this GT scans out */
            DPRINT1("Gen9: the scan out (0x%I64x) is not in the aperture of this GT\n", Address);
            Status = STATUS_NOT_SUPPORTED;
            goto Fail;
        }

        Pfns[i] = (PFN_NUMBER)(Address >> PAGE_SHIFT);
    }

    if (InAperture && InAperture != Pages)
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Fail;
    }

    if (InAperture && !Gen9AccelScanOutIsLinear(Adapter, (ULONG)FirstAperture))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto Fail;
    }

    Status = Gen9MapPages(Adapter, Pages, Pfns, Gen9CacheNone, &Accel->Front);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Accel->Pfns = Pfns;
    Accel->PfnsCount = Pages;
    Accel->FrontCpu = Desc->FrontBits;
    Accel->FrontInAperture = (InAperture != 0);
    Accel->FrontGpu = Accel->Front.GttOffset + BYTE_OFFSET(Desc->FrontBits);

    /* The simulated blitter writes the frame buffer through the view of the miniport */
    for (i = 0; i < Pages; i++)
        Gen9SimAddPage(Adapter, Pfns[i], Base + i * PAGE_SIZE);

    return STATUS_SUCCESS;

Fail:
    ExFreePoolWithTag(Pfns, GEN9_TAG);
    return Status;
}

static
NTSTATUS
Gen9AccelMapShadow(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ const RXGK_PRIMARY_DESC *Desc)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;
    ULONG Bytes = (Desc->Height - 1) * (ULONG)Desc->ShadowPitch + Desc->Width * 4;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG Pages, i;
    PMDL Mdl;

    Mdl = IoAllocateMdl(Desc->ShadowBits, Bytes, FALSE, FALSE, NULL);
    if (!Mdl)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* The shadow buffer is a section: its pages could move or go to the page file */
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
        DPRINT1("Gen9: the shadow buffer does not lock (0x%lx)\n", Status);
        IoFreeMdl(Mdl);
        return Status;
    }

    Accel->ShadowMdl = Mdl;
    Pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(Mdl), Bytes);

    Status = Gen9MapPages(Adapter, Pages, MmGetMdlPfnArray(Mdl), Gen9CacheLlc, &Accel->Shadow);
    if (!NT_SUCCESS(Status))
        return Status;

    Accel->ShadowCpu = Desc->ShadowBits;
    Accel->ShadowGpu = Accel->Shadow.GttOffset + BYTE_OFFSET(Desc->ShadowBits);

    if (Adapter->Sim)
    {
        /* The simulated blitter runs in its own threads: a system view of the pages for it */
        PUCHAR SysVa = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
        PPFN_NUMBER Pfns = MmGetMdlPfnArray(Mdl);

        if (!SysVa)
            return STATUS_INSUFFICIENT_RESOURCES;

        SysVa = PAGE_ALIGN(SysVa);
        for (i = 0; i < Pages; i++)
            Gen9SimAddPage(Adapter, Pfns[i], SysVa + i * PAGE_SIZE);
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
Gen9KmdBindPrimary(
    _In_ PVOID AdapterContext,
    _In_ const RXGK_PRIMARY_DESC *Desc)
{
    PGEN9_ADAPTER Adapter = AdapterContext;
    PGEN9_ACCEL Accel = &Adapter->Accel;
    NTSTATUS Status;

    PAGED_CODE();

    /* What XY_SRC_COPY_BLT of 32 bpp linear surfaces can do */
    if (Desc->Size != sizeof(*Desc) ||
        Desc->BitsPerPixel != 32 ||
        !Desc->Width || !Desc->Height ||
        Desc->Width > GEN9_ACCEL_MAX_DIM || Desc->Height > GEN9_ACCEL_MAX_DIM ||
        !Desc->FrontBits || !Desc->ShadowBits ||
        Desc->FrontPitch <= 0 || Desc->ShadowPitch <= 0 ||
        (Desc->FrontPitch & 3) || (Desc->ShadowPitch & 3) ||
        Desc->FrontPitch > GEN9_BLT_PITCH_MAX || Desc->ShadowPitch > GEN9_BLT_PITCH_MAX ||
        (ULONG)Desc->FrontPitch < Desc->Width * 4 || (ULONG)Desc->ShadowPitch < Desc->Width * 4 ||
        ((ULONG_PTR)Desc->FrontBits & 3) || ((ULONG_PTR)Desc->ShadowBits & 3))
    {
        DPRINT1("Gen9: a %lux%lu primary at %lu bpp (pitches %ld/%ld) is not for the blitter\n",
                Desc->Width, Desc->Height, Desc->BitsPerPixel, Desc->FrontPitch, Desc->ShadowPitch);
        return STATUS_NOT_SUPPORTED;
    }

    ExAcquireFastMutex(&Accel->Lock);

    if (!Accel->Ready)
    {
        Status = STATUS_DEVICE_NOT_READY;
        goto Exit;
    }

    Gen9AccelUnbindLocked(Adapter);
    if (Accel->Stuck)
    {
        Status = STATUS_DEVICE_HARDWARE_ERROR;
        goto Exit;
    }

    Status = Gen9AccelMapFront(Adapter, Desc);
    if (NT_SUCCESS(Status))
        Status = Gen9AccelMapShadow(Adapter, Desc);
    if (!NT_SUCCESS(Status))
    {
        Gen9AccelReleasePrimary(Adapter);
        goto Exit;
    }

    Accel->Width = Desc->Width;
    Accel->Height = Desc->Height;
    Accel->FrontPitch = (ULONG)Desc->FrontPitch;
    Accel->ShadowPitch = (ULONG)Desc->ShadowPitch;
    Accel->Verify = Adapter->Sim ? GEN9_ACCEL_VERIFY : 0;
    Accel->Bound = TRUE;

    DPRINT1("Gen9: primary %lux%lu on BCS: scan out at GPU 0x%08lx (%s, %lu pages), shadow at 0x%08lx (%lu pages)\n",
            Desc->Width, Desc->Height, Accel->FrontGpu,
            Accel->FrontInAperture ? "stolen memory behind the aperture" : "frame buffer of the host",
            Accel->Front.PageCount, Accel->ShadowGpu, Accel->Shadow.PageCount);

Exit:
    ExReleaseFastMutex(&Accel->Lock);
    return Status;
}

VOID
NTAPI
Gen9KmdUnbindPrimary(
    _In_ PVOID AdapterContext)
{
    PGEN9_ADAPTER Adapter = AdapterContext;
    PGEN9_ACCEL Accel = &Adapter->Accel;

    PAGED_CODE();

    ExAcquireFastMutex(&Accel->Lock);
    Gen9AccelUnbindLocked(Adapter);
    ExReleaseFastMutex(&Accel->Lock);
}

/* PRESENT ********************************************************************/

/* Simulator only: the rectangles of the scan out against the shadow buffer */
static
VOID
Gen9AccelVerify(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Count,
    _In_reads_(Count) const RECTL *Rects)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;
    ULONG i, BadRows = 0;
    LONG y;

    for (i = 0; i < Count; i++)
    {
        LONG Left = max(Rects[i].left, 0);
        LONG Top = max(Rects[i].top, 0);
        LONG Right = min(Rects[i].right, (LONG)Accel->Width);
        LONG Bottom = min(Rects[i].bottom, (LONG)Accel->Height);

        for (y = Top; y < Bottom; y++)
        {
            PUCHAR Front = Accel->FrontCpu + y * Accel->FrontPitch + Left * 4;
            PUCHAR Shadow = Accel->ShadowCpu + y * Accel->ShadowPitch + Left * 4;

            if (Right > Left && RtlCompareMemory(Front, Shadow, (Right - Left) * 4) != (SIZE_T)(Right - Left) * 4)
            {
                if (!BadRows)
                {
                    DPRINT1("Gen9: present %I64u: line %ld of (%ld,%ld)-(%ld,%ld) differs from the shadow buffer\n",
                            Accel->Presents, y, Left, Top, Right, Bottom);
                }
                BadRows++;
            }
        }
    }

    if (BadRows)
        Accel->VerifyErrors++;

    if (!Accel->Verify)
    {
        DPRINT1("Gen9: the first %lu presents compared with the shadow buffer: %lu wrong\n",
                GEN9_ACCEL_VERIFY, Accel->VerifyErrors);
    }
}

NTSTATUS
NTAPI
Gen9KmdPresentBlt(
    _In_ PVOID AdapterContext,
    _In_ ULONG Count,
    _In_reads_(Count) const RECTL *Rects)
{
    PGEN9_ADAPTER Adapter = AdapterContext;
    PGEN9_ACCEL Accel = &Adapter->Accel;
    RXGK_DMA_BUFFER Buffer;
    LARGE_INTEGER Timeout;
    ULONGLONG Pixels = 0;
    ULONG n = 0, i, Blits = 0, Us;
    NTSTATUS Status;
    PULONG Cs;

    if (!Count || Count > GEN9_ACCEL_MAX_RECTS || !Rects)
        return STATUS_INVALID_PARAMETER;

    ExAcquireFastMutex(&Accel->Lock);

    if (!Accel->Bound || !Accel->Ready)
    {
        Status = STATUS_INVALID_DEVICE_STATE;
        goto Exit;
    }

    /* The batch is still the one of a present that timed out */
    if (!Gen9AccelWaitPending(Accel, 0))
    {
        Status = STATUS_DEVICE_BUSY;
        goto Fail;
    }

    if (!Accel->Context)
    {
        Gen9AccelRenewContext(Adapter);
        if (!Accel->Context)
        {
            Status = STATUS_DEVICE_NOT_READY;
            goto Fail;
        }
    }

    Cs = Accel->Batch.Cpu;
    for (i = 0; i < Count; i++)
    {
        LONG Left = max(Rects[i].left, 0);
        LONG Top = max(Rects[i].top, 0);
        LONG Right = min(Rects[i].right, (LONG)Accel->Width);
        LONG Bottom = min(Rects[i].bottom, (LONG)Accel->Height);

        if (Right <= Left || Bottom <= Top)
            continue;

        /* Same coordinates on both sides: the surfaces are the same size */
        Cs[n++] = GEN9_XY_SRC_COPY_BLT_CMD | GEN9_BLT_WRITE_RGBA | (GEN9_XY_SRC_COPY_BLT_DWORDS - 2);
        Cs[n++] = GEN9_BLT_DEPTH_32 | GEN9_BLT_ROP_SRC_COPY | Accel->FrontPitch;
        Cs[n++] = ((ULONG)Top << 16) | (ULONG)Left;
        Cs[n++] = ((ULONG)Bottom << 16) | (ULONG)Right;
        Cs[n++] = Accel->FrontGpu;
        Cs[n++] = 0;
        Cs[n++] = ((ULONG)Top << 16) | (ULONG)Left;
        Cs[n++] = Accel->ShadowPitch;
        Cs[n++] = Accel->ShadowGpu;
        Cs[n++] = 0;

        Blits++;
        Pixels += (ULONGLONG)(Right - Left) * (Bottom - Top);
    }

    if (!Blits)
    {
        Status = STATUS_SUCCESS;
        goto Exit;
    }

    Cs[n++] = GEN9_MI_BATCH_BUFFER_END;
    if (n & 1)
        Cs[n++] = GEN9_MI_NOOP;

    RtlZeroMemory(&Buffer, sizeof(Buffer));
    Buffer.GpuAddress = Accel->Batch.GttOffset;
    Buffer.Length = n * sizeof(ULONG);
    Buffer.CpuAddress = Cs;

    /* The batch has to be in memory before the engine looks */
    KeMemoryBarrier();

    Status = Adapter->Sched.Submit(Accel->Context, &Buffer, &Accel->Done);
    if (!NT_SUCCESS(Status))
    {
        /* Refused right away (Done is signalled): a lost context takes no more */
        Gen9AccelRenewContext(Adapter);
        goto Fail;
    }

    Timeout.QuadPart = -10000LL * GEN9_ACCEL_WAIT_MS;
    if (KeWaitForSingleObject(&Accel->Done.Event, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        /* It still retires (TDR at the latest): the batch waits for that */
        Accel->Pending = TRUE;
        Status = STATUS_IO_TIMEOUT;
        goto Fail;
    }

    Status = Accel->Done.Status;
    if (!NT_SUCCESS(Status))
    {
        Gen9AccelRenewContext(Adapter);
        goto Fail;
    }

    Us = (ULONG)(((Accel->Done.CompletedQpc.QuadPart - Accel->Done.QueuedQpc.QuadPart) * 1000000) /
                 max(Gen9AccelQpcFrequency, 1));
    Accel->Presents++;
    Accel->Rects += Blits;
    Accel->Pixels += Pixels;
    Accel->TotalUs += Us;
    Accel->MaxUs = max(Accel->MaxUs, Us);

    if (Accel->Presents == 1 || (Accel->Presents % GEN9_ACCEL_REPORT_EVERY) == 0)
    {
        DPRINT1("Gen9: %I64u presents on BCS, %I64u rects, %I64u Mpixels, %I64u us average, %lu us at most, %I64u failed\n",
                Accel->Presents, Accel->Rects, Accel->Pixels >> 20,
                Accel->TotalUs / Accel->Presents, Accel->MaxUs, Accel->Failures);
    }

    if (Accel->Verify)
    {
        Accel->Verify--;
        Gen9AccelVerify(Adapter, Count, Rects);
    }

    goto Exit;

Fail:
    if (++Accel->Failures <= 8)
        DPRINT1("Gen9: a present on BCS failed (0x%lx), the processor copies it\n", Status);

Exit:
    ExReleaseFastMutex(&Accel->Lock);
    return Status;
}

/* SETUP **********************************************************************/

/* AddDevice */
VOID
Gen9AccelPrepare(
    _In_ PGEN9_ADAPTER Adapter)
{
    LARGE_INTEGER Frequency;

    RtlZeroMemory(&Adapter->Accel, sizeof(Adapter->Accel));
    ExInitializeFastMutex(&Adapter->Accel.Lock);

    KeQueryPerformanceCounter(&Frequency);
    Gen9AccelQpcFrequency = Frequency.QuadPart;
}

/* Once the engines are with the scheduler. PASSIVE_LEVEL */
NTSTATUS
Gen9AccelInitialize(
    _In_ PGEN9_ADAPTER Adapter)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;
    GEN9_OBJECT Batch;
    PVOID Context = NULL;
    NTSTATUS Status;

    PAGED_CODE();

    if (!Gen9Config.Accel || !Adapter->Registered)
        return STATUS_NOT_SUPPORTED;

    Status = Gen9AllocateObject(Adapter, PAGE_SIZE, &Batch);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = Adapter->Sched.CreateContext(Adapter->Sched.Adapter, GEN9_ENGINE_BCS,
                                          GEN9_ACCEL_PRIORITY, &Context);
    if (!NT_SUCCESS(Status))
    {
        Gen9FreeObject(Adapter, &Batch);
        return Status;
    }

    ExAcquireFastMutex(&Accel->Lock);
    Accel->Batch = Batch;
    Accel->Context = Context;
    Accel->Stuck = FALSE;
    Accel->Ready = TRUE;
    ExReleaseFastMutex(&Accel->Lock);

    DPRINT1("Gen9: BCS is ready for the present of win32k, batch at GPU 0x%08lx\n", Batch.GttOffset);
    return STATUS_SUCCESS;
}

/* After the scheduler stopped the adapter (dxgkrnl unbound the primary then) */
VOID
Gen9AccelShutdown(
    _In_ PGEN9_ADAPTER Adapter)
{
    PGEN9_ACCEL Accel = &Adapter->Accel;
    GEN9_OBJECT Batch;
    PVOID Context;
    BOOLEAN Stuck;

    PAGED_CODE();

    ExAcquireFastMutex(&Accel->Lock);
    Gen9AccelUnbindLocked(Adapter);
    Accel->Ready = FALSE;
    Batch = Accel->Batch;
    RtlZeroMemory(&Accel->Batch, sizeof(Accel->Batch));
    Context = Accel->Context;
    Accel->Context = NULL;
    Stuck = Accel->Stuck || !Gen9AccelWaitPending(Accel, GEN9_ACCEL_UNBIND_WAIT_MS);
    ExReleaseFastMutex(&Accel->Lock);

    /* Waits for what is still on the engine */
    if (Context)
        Adapter->Sched.DestroyContext(Context);

    if (!Stuck)
        Gen9FreeObject(Adapter, &Batch);

    if (Accel->Presents || Accel->Failures)
    {
        DPRINT1("Gen9: BCS did %I64u presents (%I64u rects, %I64u Mpixels), %I64u failed\n",
                Accel->Presents, Accel->Rects, Accel->Pixels >> 20, Accel->Failures);
    }
}
