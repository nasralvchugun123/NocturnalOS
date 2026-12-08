/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Global GTT, the aliasing PPGTT and GPU visible memory
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "gen9.h"

#define NDEBUG
#include <debug.h>

/*
 * The firmware already uses the bottom of the GGTT: the frame buffer it
 * scans out lives in stolen memory, mapped from GGTT offset 0 up. This driver
 * takes the top GEN9_REGION_SIZE instead, points every entry of it at a
 * scratch page and hands pages out from a bitmap.
 *
 * Execlist contexts always run with a PPGTT. A legacy 32 bit one (four page
 * directories of 1 GB) mirrors the region at the same addresses, so a command
 * reaches the same memory whichever of the two it goes through. Everything
 * else of the PPGTT ends up in the scratch page.
 *
 * Gen9 big core has an LLC shared with the processor. GPU accesses through
 * PPAT 0/4 (write back, LLC) are coherent with cached processor mappings,
 * which is why the memory of the driver is MmCached. The display engine does
 * not snoop the LLC: what it scans out is mapped uncached (PPAT 3).
 */

static
ULONG
Gen9GgttPteBytes(
    _In_ USHORT Ggc)
{
    ULONG Ggms = (Ggc >> GEN9_GGC_GGMS_SHIFT) & GEN9_GGC_GGMS_MASK;

    /* 0: none, 1: 2 MB, 2: 4 MB, 3: 8 MB of 8 byte entries */
    return Ggms ? ((1u << Ggms) << 20) : 0;
}

static
ULONGLONG
Gen9StolenSize(
    _In_ USHORT Ggc)
{
    ULONG Gms = (Ggc >> GEN9_GGC_GMS_SHIFT) & GEN9_GGC_GMS_MASK;

    /* 0x00-0xEF: 32 MB steps from 0, 0xF0-0xFE: 4 MB steps from 4 MB */
    if (Gms < 0xF0)
        return (ULONGLONG)Gms * (32 * 1024 * 1024);
    return (ULONGLONG)(Gms - 0xF0 + 1) * (4 * 1024 * 1024);
}

static
ULONGLONG
Gen9GgttEncode(
    _In_ ULONGLONG Phys)
{
    /* GGTT entries have no caching bits: PPAT 0 applies */
    return (Phys & GEN9_PTE_ADDRESS_MASK) | GEN9_PAGE_PRESENT;
}

static
ULONGLONG
Gen9PteEncode(
    _In_ ULONGLONG Phys,
    _In_ GEN9_CACHE Cache)
{
    return (Phys & GEN9_PTE_ADDRESS_MASK) | GEN9_PAGE_PRESENT | GEN9_PAGE_RW |
           ((Cache == Gen9CacheNone) ? GEN9_PPAT_UNCACHED : GEN9_PPAT_CACHED);
}

static
ULONGLONG
Gen9PdeEncode(
    _In_ ULONGLONG Phys)
{
    return (Phys & GEN9_PTE_ADDRESS_MASK) | GEN9_PAGE_PRESENT | GEN9_PAGE_RW | GEN9_PPAT_CACHED_PDE;
}

static
VOID
Gen9GgttWrite(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Index,
    _In_ ULONGLONG Pte)
{
#ifdef _M_AMD64
    ((volatile ULONGLONG *)Adapter->Gsm)[Index] = Pte;
#else
    volatile ULONG *Entry = (volatile ULONG *)Adapter->Gsm + 2 * Index;

    /* The low half carries the present bit: it goes last */
    Entry[1] = (ULONG)(Pte >> 32);
    Entry[0] = (ULONG)Pte;
#endif
}

static
ULONGLONG
Gen9GgttRead(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Index)
{
#ifdef _M_AMD64
    return ((volatile ULONGLONG *)Adapter->Gsm)[Index];
#else
    volatile ULONG *Entry = (volatile ULONG *)Adapter->Gsm + 2 * Index;

    return ((ULONGLONG)Entry[1] << 32) | Entry[0];
#endif
}

static
VOID
Gen9GgttInvalidate(
    _In_ PGEN9_ADAPTER Adapter)
{
    /* An uncached write as well, it lands after the entries */
    Gen9Write(Adapter, GEN9_GFX_FLSH_CNTL, GEN9_GFX_FLSH_CNTL_EN);
}

static
VOID
Gen9PpgttWrite(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG GttOffset,
    _In_ ULONGLONG Pte)
{
    ULONG Pde = (GttOffset >> 21) & (GEN9_PDES - 1);
    PULONGLONG Table = Adapter->RegionPt[Pde - Adapter->RegionFirstPde].Cpu;

    Table[(GttOffset >> PAGE_SHIFT) & (GEN9_PTES - 1)] = Pte;
}

/* PAGE TABLE PAGES ***********************************************************/

static
NTSTATUS
Gen9AllocatePage(
    _In_ PGEN9_ADAPTER Adapter,
    _Out_ PGEN9_PAGE Page)
{
    PHYSICAL_ADDRESS Lowest, Highest, Boundary;

    Lowest.QuadPart = 0;
    Highest.QuadPart = GEN9_PHYSICAL_LIMIT;
    Boundary.QuadPart = 0;

    Page->Cpu = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, Lowest, Highest, Boundary, MmCached);
    if (!Page->Cpu)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Page->Cpu, PAGE_SIZE);
    Page->Phys = MmGetPhysicalAddress(Page->Cpu);
    Gen9SimAddMemory(Adapter, Page->Cpu, Page->Phys.QuadPart, PAGE_SIZE);
    return STATUS_SUCCESS;
}

static
VOID
Gen9FreePage(
    _In_ PGEN9_ADAPTER Adapter,
    _Inout_ PGEN9_PAGE Page)
{
    if (Page->Cpu)
    {
        Gen9SimRemoveMemory(Adapter, Page->Cpu, Page->Phys.QuadPart, PAGE_SIZE);
        MmFreeContiguousMemorySpecifyCache(Page->Cpu, PAGE_SIZE, MmCached);
    }
    Page->Cpu = NULL;
    Page->Phys.QuadPart = 0;
}

static
VOID
Gen9FillTable(
    _In_ PGEN9_PAGE Table,
    _In_ ULONGLONG Entry)
{
    PULONGLONG Entries = Table->Cpu;
    ULONG i;

    for (i = 0; i < PAGE_SIZE / sizeof(ULONGLONG); i++)
        Entries[i] = Entry;
}

static
VOID
Gen9PpgttFree(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG i;

    for (i = 0; i < GEN9_REGION_PTS; i++)
        Gen9FreePage(Adapter, &Adapter->RegionPt[i]);
    Gen9FreePage(Adapter, &Adapter->RegionPd);
    Gen9FreePage(Adapter, &Adapter->ScratchPd);
    Gen9FreePage(Adapter, &Adapter->ScratchPt);
    Gen9FreePage(Adapter, &Adapter->Scratch);
}

static
NTSTATUS
Gen9PpgttInitialize(
    _In_ PGEN9_ADAPTER Adapter)
{
    PULONGLONG Pd;
    ULONG i;

    if (!NT_SUCCESS(Gen9AllocatePage(Adapter, &Adapter->Scratch)) ||
        !NT_SUCCESS(Gen9AllocatePage(Adapter, &Adapter->ScratchPt)) ||
        !NT_SUCCESS(Gen9AllocatePage(Adapter, &Adapter->ScratchPd)) ||
        !NT_SUCCESS(Gen9AllocatePage(Adapter, &Adapter->RegionPd)))
    {
        Gen9PpgttFree(Adapter);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (i = 0; i < GEN9_REGION_PTS; i++)
    {
        if (!NT_SUCCESS(Gen9AllocatePage(Adapter, &Adapter->RegionPt[i])))
        {
            Gen9PpgttFree(Adapter);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    /* Scratch all the way down */
    Gen9FillTable(&Adapter->ScratchPt, Gen9PteEncode(Adapter->Scratch.Phys.QuadPart, Gen9CacheLlc));
    Gen9FillTable(&Adapter->ScratchPd, Gen9PdeEncode(Adapter->ScratchPt.Phys.QuadPart));
    Gen9FillTable(&Adapter->RegionPd, Gen9PdeEncode(Adapter->ScratchPt.Phys.QuadPart));

    /* Real page tables where the region is */
    Pd = Adapter->RegionPd.Cpu;
    for (i = 0; i < GEN9_REGION_PTS; i++)
    {
        Gen9FillTable(&Adapter->RegionPt[i], Gen9PteEncode(Adapter->Scratch.Phys.QuadPart, Gen9CacheLlc));
        Pd[Adapter->RegionFirstPde + i] = Gen9PdeEncode(Adapter->RegionPt[i].Phys.QuadPart);
    }

    /* The four PDP registers of the context take the page directories as they are */
    for (i = 0; i < GEN9_PDPES; i++)
    {
        Adapter->Pdp[i] = (i == Adapter->RegionPdpe) ? Adapter->RegionPd.Phys.QuadPart :
                                                       Adapter->ScratchPd.Phys.QuadPart;
    }

    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

static
VOID
Gen9SetupPrivatePat(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONGLONG Pat;

    /* The table i915 programs on gen9 (bdw_setup_private_ppat) */
    Pat = GEN9_PPAT(0, GEN9_PPAT_WB | GEN9_PPAT_LLC) |
          GEN9_PPAT(1, GEN9_PPAT_WC | GEN9_PPAT_LLCELLC) |
          GEN9_PPAT(2, GEN9_PPAT_WB | GEN9_PPAT_ELLC_OVERRIDE) |
          GEN9_PPAT(3, GEN9_PPAT_UC) |
          GEN9_PPAT(4, GEN9_PPAT_WB | GEN9_PPAT_LLCELLC | GEN9_PPAT_AGE(0)) |
          GEN9_PPAT(5, GEN9_PPAT_WB | GEN9_PPAT_LLCELLC | GEN9_PPAT_AGE(1)) |
          GEN9_PPAT(6, GEN9_PPAT_WB | GEN9_PPAT_LLCELLC | GEN9_PPAT_AGE(2)) |
          GEN9_PPAT(7, GEN9_PPAT_WB | GEN9_PPAT_LLCELLC | GEN9_PPAT_AGE(3));

    Gen9Write(Adapter, GEN9_PRIVATE_PAT_LO, (ULONG)Pat);
    Gen9Write(Adapter, GEN9_PRIVATE_PAT_HI, (ULONG)(Pat >> 32));
}

/* THE REGION *****************************************************************/

static
NTSTATUS
Gen9RegionReserve(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG PageCount,
    _Out_ PULONG FirstPage)
{
    ULONG First;

    ExAcquireFastMutex(&Adapter->RegionLock);
    First = RtlFindClearBitsAndSet(&Adapter->RegionMap, PageCount, 0);
    ExReleaseFastMutex(&Adapter->RegionLock);

    if (First == 0xFFFFFFFF)
        return STATUS_INSUFFICIENT_RESOURCES;

    *FirstPage = First;
    return STATUS_SUCCESS;
}

static
VOID
Gen9RegionRelease(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG FirstPage,
    _In_ ULONG PageCount)
{
    ExAcquireFastMutex(&Adapter->RegionLock);
    RtlClearBits(&Adapter->RegionMap, FirstPage, PageCount);
    ExReleaseFastMutex(&Adapter->RegionLock);
}

/* One page of the region, in both tables */
static
VOID
Gen9RegionSetPage(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG GttOffset,
    _In_ ULONGLONG Phys,
    _In_ GEN9_CACHE Cache)
{
    Gen9GgttWrite(Adapter, GttOffset >> PAGE_SHIFT, Gen9GgttEncode(Phys));
    Gen9PpgttWrite(Adapter, GttOffset, Gen9PteEncode(Phys, Cache));
}

/* The entries reach memory before the GPU may look */
static
VOID
Gen9RegionFlush(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG GttOffset)
{
    /* Read back an entry before the invalidate */
    (VOID)Gen9GgttRead(Adapter, GttOffset >> PAGE_SHIFT);
    KeMemoryBarrier();
    Gen9GgttInvalidate(Adapter);
}

/* Back to scratch. The PPGTT TLBs get invalidated before the next batch */
static
VOID
Gen9RegionClear(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG GttOffset,
    _In_ ULONG PageCount)
{
    ULONG i;

    for (i = 0; i < PageCount; i++)
        Gen9RegionSetPage(Adapter, GttOffset + i * PAGE_SIZE, Adapter->Scratch.Phys.QuadPart, Gen9CacheLlc);
    Gen9RegionFlush(Adapter, GttOffset);
}

/* GLOBAL GTT *****************************************************************/

/* What the firmware scans out must stay below the region */
static
NTSTATUS
Gen9CheckScanOut(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG i;

    for (i = 0; i < GEN9_PIPES; i++)
    {
        ULONG Ctl = Gen9Read(Adapter, GEN9_PLANE_CTL_1(i));
        ULONG Surface = Gen9Read(Adapter, GEN9_PLANE_SURF_1(i)) & ~(PAGE_SIZE - 1);
        ULONG Size = Gen9Read(Adapter, GEN9_PLANE_SIZE_1(i));
        ULONG Stride = Gen9Read(Adapter, GEN9_PLANE_STRIDE_1(i)) & GEN9_PLANE_STRIDE_MASK;
        ULONG Tiling = (Ctl & GEN9_PLANE_CTL_TILED_MASK) >> 10;
        ULONG Height = ((Size >> 16) & 0x1FFF) + 1;
        ULONGLONG End;

        if (!(Ctl & GEN9_PLANE_CTL_ENABLE) && !Surface)
            continue;

        /* Stride units: 64 bytes linear, 512 X tiled, 128 Y tiled (skl_plane_stride_mult) */
        Stride *= (Tiling == 0) ? 64 : (Tiling == 1) ? 512 : 128;
        End = (ULONGLONG)Surface + (ULONGLONG)Stride * Height;

        DPRINT1("Gen9: pipe %c scans out %s GGTT 0x%08lx-0x%08I64x (stride %lu, %lu lines, tiling %lu)\n",
                'A' + (CHAR)i, (Ctl & GEN9_PLANE_CTL_ENABLE) ? "from" : "(plane off)",
                Surface, End - 1, Stride, Height, Tiling);

        if (End > Adapter->RegionBase)
        {
            DPRINT1("Gen9: that reaches into the driver region, not touching the GGTT\n");
            return STATUS_CONFLICTING_ADDRESSES;
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS
Gen9GttInitialize(
    _In_ PGEN9_ADAPTER Adapter)
{
    PHYSICAL_ADDRESS GsmPhys;
    ULONG PteBytes, i, Present = 0, FirstIndex;
    NTSTATUS Status;

    PteBytes = Gen9GgttPteBytes(Adapter->Ggc);
    if (!PteBytes)
    {
        DPRINT1("Gen9: the firmware gave the GGTT no space (GGC 0x%04x)\n", Adapter->Ggc);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

#if GEN9_SIMULATOR
    if (Adapter->Sim)
    {
        Adapter->Gsm = Gen9SimGsm(Adapter, PteBytes);
    }
    else
#endif
    {
        /* Gen8+: GTTMMADR is 16 MB and the GGTT starts at its middle */
        GsmPhys.QuadPart = Adapter->Bar0.QuadPart + GEN9_GTT_OFFSET;
        Adapter->Gsm = MmMapIoSpace(GsmPhys, PteBytes, MmNonCached);
    }
    if (!Adapter->Gsm)
        return STATUS_INSUFFICIENT_RESOURCES;

    Adapter->GsmSize = PteBytes;
    Adapter->GttEntries = PteBytes / sizeof(ULONGLONG);
    Adapter->GgttSize = (ULONGLONG)Adapter->GttEntries * PAGE_SIZE;
    Adapter->StolenBase = Adapter->Bdsm & GEN9_BDSM_MASK;
    Adapter->StolenSize = Gen9StolenSize(Adapter->Ggc);

    if (Adapter->GgttSize < 2ULL * GEN9_REGION_SIZE)
    {
        DPRINT1("Gen9: a GGTT of %I64u MB leaves no room for the driver\n", Adapter->GgttSize >> 20);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Fail;
    }

    Adapter->RegionBase = (ULONG)(Adapter->GgttSize - GEN9_REGION_SIZE);
    Adapter->RegionPdpe = Adapter->RegionBase >> 30;
    Adapter->RegionFirstPde = (Adapter->RegionBase >> 21) & (GEN9_PDES - 1);

    DPRINT1("Gen9: GGTT %I64u MB, stolen memory %I64u MB at 0x%I64x, driver region 0x%08lx-0x%08lx\n",
            Adapter->GgttSize >> 20, Adapter->StolenSize >> 20, Adapter->StolenBase,
            Adapter->RegionBase, Adapter->RegionBase + GEN9_REGION_SIZE - 1);

    Status = Gen9CheckScanOut(Adapter);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Adapter->RegionBits = ExAllocatePoolWithTag(NonPagedPool, GEN9_REGION_PAGES / 8, GEN9_TAG);
    if (!Adapter->RegionBits)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }
    RtlInitializeBitMap(&Adapter->RegionMap, Adapter->RegionBits, GEN9_REGION_PAGES);
    RtlClearAllBits(&Adapter->RegionMap);

    Status = Gen9PpgttInitialize(Adapter);
    if (!NT_SUCCESS(Status))
        goto Fail;

    /* The whole region on scratch */
    FirstIndex = Adapter->RegionBase >> PAGE_SHIFT;
    for (i = 0; i < GEN9_REGION_PAGES; i++)
    {
        if (Gen9GgttRead(Adapter, FirstIndex + i) & GEN9_PAGE_PRESENT)
            Present++;
        Gen9GgttWrite(Adapter, FirstIndex + i, Gen9GgttEncode(Adapter->Scratch.Phys.QuadPart));
    }
    Gen9RegionFlush(Adapter, Adapter->RegionBase + GEN9_REGION_SIZE - PAGE_SIZE);

    if (Present)
        DPRINT1("Gen9: %lu entries of the region were in use by the firmware\n", Present);

    Gen9SetupPrivatePat(Adapter);
    return STATUS_SUCCESS;

Fail:
    Gen9GttShutdown(Adapter);
    return Status;
}

VOID
Gen9GttShutdown(
    _In_ PGEN9_ADAPTER Adapter)
{
    ULONG i, FirstIndex;

    if (Adapter->Gsm && Adapter->RegionBits)
    {
        /* Nothing may point at pages that are about to go */
        FirstIndex = Adapter->RegionBase >> PAGE_SHIFT;
        for (i = 0; i < GEN9_REGION_PAGES; i++)
            Gen9GgttWrite(Adapter, FirstIndex + i, 0);
        (VOID)Gen9GgttRead(Adapter, FirstIndex);
        Gen9GgttInvalidate(Adapter);
    }

    Gen9PpgttFree(Adapter);

    if (Adapter->RegionBits)
    {
        ExFreePoolWithTag(Adapter->RegionBits, GEN9_TAG);
        Adapter->RegionBits = NULL;
    }

    if (Adapter->Gsm)
    {
        /* The simulator owns its table */
        if (!Adapter->Sim)
            MmUnmapIoSpace(Adapter->Gsm, Adapter->GsmSize);
        Adapter->Gsm = NULL;
    }
}

BOOLEAN
Gen9GttRangeIsOurs(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONGLONG Address,
    _In_ ULONG Length)
{
    return Length != 0 &&
           Address >= Adapter->RegionBase &&
           Address + Length <= (ULONGLONG)Adapter->RegionBase + GEN9_REGION_SIZE;
}

/* The GGTT entry of an offset, 0 outside the GGTT */
ULONGLONG
Gen9GgttLookup(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG GttOffset)
{
    ULONG Index = GttOffset >> PAGE_SHIFT;

    if (!Adapter->Gsm || Index >= Adapter->GttEntries)
        return 0;

    return Gen9GgttRead(Adapter, Index);
}

/* OBJECTS ********************************************************************/

NTSTATUS
Gen9AllocateObject(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Size,
    _Out_ PGEN9_OBJECT Object)
{
    PHYSICAL_ADDRESS Lowest, Highest, Boundary;
    NTSTATUS Status;
    ULONG i, First;

    PAGED_CODE();

    RtlZeroMemory(Object, sizeof(*Object));
    if (!Size)
        return STATUS_INVALID_PARAMETER;

    Object->PageCount = BYTES_TO_PAGES(Size);
    Object->Size = Object->PageCount * PAGE_SIZE;

    Lowest.QuadPart = 0;
    Highest.QuadPart = GEN9_PHYSICAL_LIMIT;
    Boundary.QuadPart = 0;
    Object->Cpu = MmAllocateContiguousMemorySpecifyCache(Object->Size, Lowest, Highest, Boundary, MmCached);
    if (!Object->Cpu)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Object->Cpu, Object->Size);
    Object->Phys = MmGetPhysicalAddress(Object->Cpu);

    Status = Gen9RegionReserve(Adapter, Object->PageCount, &First);
    if (!NT_SUCCESS(Status))
    {
        MmFreeContiguousMemorySpecifyCache(Object->Cpu, Object->Size, MmCached);
        RtlZeroMemory(Object, sizeof(*Object));
        return Status;
    }

    Object->FirstPage = First;
    Object->GttOffset = Adapter->RegionBase + First * PAGE_SIZE;

    Gen9SimAddMemory(Adapter, Object->Cpu, Object->Phys.QuadPart, Object->Size);

    for (i = 0; i < Object->PageCount; i++)
    {
        Gen9RegionSetPage(Adapter,
                          Object->GttOffset + i * PAGE_SIZE,
                          Object->Phys.QuadPart + (ULONGLONG)i * PAGE_SIZE,
                          Gen9CacheLlc);
    }
    Gen9RegionFlush(Adapter, Object->GttOffset + (Object->PageCount - 1) * PAGE_SIZE);

    return STATUS_SUCCESS;
}

VOID
Gen9FreeObject(
    _In_ PGEN9_ADAPTER Adapter,
    _Inout_ PGEN9_OBJECT Object)
{
    PAGED_CODE();

    if (!Object->Cpu)
        return;

    Gen9RegionClear(Adapter, Object->GttOffset, Object->PageCount);
    Gen9RegionRelease(Adapter, Object->FirstPage, Object->PageCount);
    Gen9SimRemoveMemory(Adapter, Object->Cpu, Object->Phys.QuadPart, Object->Size);

    MmFreeContiguousMemorySpecifyCache(Object->Cpu, Object->Size, MmCached);
    RtlZeroMemory(Object, sizeof(*Object));
}

/* Pages the driver does not own, one by one, in a range of the region */
NTSTATUS
Gen9MapPages(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG PageCount,
    _In_reads_(PageCount) const PFN_NUMBER *Pfns,
    _In_ GEN9_CACHE Cache,
    _Out_ PGEN9_RANGE Range)
{
    NTSTATUS Status;
    ULONG i, First;

    PAGED_CODE();

    RtlZeroMemory(Range, sizeof(*Range));
    if (!PageCount || PageCount > GEN9_REGION_PAGES)
        return STATUS_INVALID_PARAMETER;

    Status = Gen9RegionReserve(Adapter, PageCount, &First);
    if (!NT_SUCCESS(Status))
        return Status;

    Range->FirstPage = First;
    Range->PageCount = PageCount;
    Range->GttOffset = Adapter->RegionBase + First * PAGE_SIZE;

    for (i = 0; i < PageCount; i++)
    {
        Gen9RegionSetPage(Adapter,
                          Range->GttOffset + i * PAGE_SIZE,
                          (ULONGLONG)Pfns[i] << PAGE_SHIFT,
                          Cache);
    }
    Gen9RegionFlush(Adapter, Range->GttOffset + (PageCount - 1) * PAGE_SIZE);

    return STATUS_SUCCESS;
}

VOID
Gen9UnmapPages(
    _In_ PGEN9_ADAPTER Adapter,
    _Inout_ PGEN9_RANGE Range)
{
    PAGED_CODE();

    if (!Range->PageCount)
        return;

    Gen9RegionClear(Adapter, Range->GttOffset, Range->PageCount);
    Gen9RegionRelease(Adapter, Range->FirstPage, Range->PageCount);
    RtlZeroMemory(Range, sizeof(*Range));
}
