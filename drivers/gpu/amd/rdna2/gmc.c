/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The carve-out, GFXHUB apertures and the GART of VMID 0
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"

/*
 * The carve-out is system memory the firmware set aside: MC addresses
 * FbStart..FbEnd, physical FbPhys onwards. The processor maps the part the
 * driver owns straight at its physical address (no HDP in between), as
 * amdgpu does on APUs.
 *
 * The driver part goes right behind the frame buffer of the firmware, where
 * amdgpu puts its own buffers too; the top of the carve-out holds the IP
 * discovery table and what the firmware reserved.
 *
 * GFXHUB is set up like gfxhub_v2_1_gart_enable without the AGP aperture:
 * the carve-out through the system aperture, system pages through a flat
 * GART with snooped entries (the shadow buffer of win32k is cached memory).
 */

#define RDNA2_TOP_RESERVE           (16ULL * 1024 * 1024)
#define RDNA2_GART_FLUSH_ENG        17
#define RDNA2_PTE_FLAGS             (GPUVM_PTE_VALID | GPUVM_PTE_SYSTEM | GPUVM_PTE_SNOOPED | \
                                     GPUVM_PTE_READABLE | GPUVM_PTE_WRITEABLE | \
                                     GPUVM_PTE_EXECUTABLE | GPUVM_PTE_MTYPE(GPUVM_MTYPE_UC))

ULONGLONG
Rdna2VramPhys(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONGLONG Offset)
{
    return Adapter->FbPhys + Offset;
}

NTSTATUS
Rdna2VramAllocate(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Size,
    _In_ ULONG Alignment,
    _Out_ PRDNA2_VRAM Vram)
{
    ULONGLONG Offset;
    ULONG Start;

    RtlZeroMemory(Vram, sizeof(*Vram));

    if (!Adapter->RegionCpu || !Size)
        return STATUS_DEVICE_NOT_READY;

    if (Alignment < PAGE_SIZE)
        Alignment = PAGE_SIZE;

    /* Aligned in the carve-out, not just in the region */
    Offset = Adapter->RegionOffset + Adapter->RegionUsed;
    Offset = (Offset + Alignment - 1) & ~((ULONGLONG)Alignment - 1);
    Start = (ULONG)(Offset - Adapter->RegionOffset);
    Size = ROUND_TO_PAGES(Size);

    if ((ULONGLONG)Start + Size > Adapter->RegionSize)
    {
        Rdna2Log("rdna2: the region is full (%lu of %lu KB used, %lu KB more wanted)\n",
                 Adapter->RegionUsed >> 10, Adapter->RegionSize >> 10, Size >> 10);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Adapter->RegionUsed = Start + Size;
    Vram->Offset = Offset;
    Vram->Mc = Adapter->FbStart + Offset;
    Vram->Cpu = Adapter->RegionCpu + Start;
    Vram->Size = Size;
    RtlZeroMemory(Vram->Cpu, Size);
    return STATUS_SUCCESS;
}

BOOLEAN
Rdna2VramRangeIsOurs(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONGLONG Mc,
    _In_ ULONG Length)
{
    ULONGLONG Start = Adapter->FbStart + Adapter->RegionOffset;

    return Length && Mc >= Start && Mc + Length <= Start + Adapter->RegionUsed;
}

/* GART ***********************************************************************/

static
NTSTATUS
Rdna2GartFlush(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONG Distance = mmGCVM_INVALIDATE_ENG1_REQ - mmGCVM_INVALIDATE_ENG0_REQ;
    ULONG Req = 0;

    Req = FSET(Req, GCVM_INVALIDATE_ENG0_REQ, PER_VMID_INVALIDATE_REQ, 1);
    Req = FSET(Req, GCVM_INVALIDATE_ENG0_REQ, FLUSH_TYPE, 0);
    Req = FSET(Req, GCVM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PTES, 1);
    Req = FSET(Req, GCVM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PDE0, 1);
    Req = FSET(Req, GCVM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PDE1, 1);
    Req = FSET(Req, GCVM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PDE2, 1);
    Req = FSET(Req, GCVM_INVALIDATE_ENG0_REQ, INVALIDATE_L1_PTES, 1);

    KeMemoryBarrier();
    Rdna2Write(Adapter, RDNA2_REG(Adapter, Gc, mmGCVM_INVALIDATE_ENG0_REQ) + Distance * RDNA2_GART_FLUSH_ENG, Req);

    if (!Rdna2WaitReg(Adapter, RDNA2_REG(Adapter, Gc, mmGCVM_INVALIDATE_ENG0_ACK) + Distance * RDNA2_GART_FLUSH_ENG,
                      1, 1, 100000))
    {
        Rdna2Log("rdna2: GART TLB flush not acknowledged\n");
        return STATUS_IO_TIMEOUT;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
Rdna2GartMap(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG PageCount,
    _In_reads_(PageCount) const PFN_NUMBER *Pfns,
    _Out_ PRDNA2_GART_RANGE Range)
{
    volatile ULONGLONG *Pte = (volatile ULONGLONG *)Adapter->GartTable.Cpu;
    ULONG First, i;
    NTSTATUS Status;

    RtlZeroMemory(Range, sizeof(*Range));

    if (!Adapter->GmcReady || !PageCount)
        return STATUS_DEVICE_NOT_READY;

    ExAcquireFastMutex(&Adapter->GartLock);
    First = RtlFindClearBitsAndSet(&Adapter->GartMap, PageCount, 0);
    ExReleaseFastMutex(&Adapter->GartLock);

    if (First == 0xFFFFFFFF)
        return STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0; i < PageCount; i++)
        Pte[First + i] = (((ULONGLONG)Pfns[i] << PAGE_SHIFT) & GPUVM_PTE_ADDRESS_MASK) | RDNA2_PTE_FLAGS;

    Status = Rdna2GartFlush(Adapter);
    if (!NT_SUCCESS(Status))
    {
        for (i = 0; i < PageCount; i++)
            Pte[First + i] = 0;
        ExAcquireFastMutex(&Adapter->GartLock);
        RtlClearBits(&Adapter->GartMap, First, PageCount);
        ExReleaseFastMutex(&Adapter->GartLock);
        return Status;
    }

    Range->FirstPage = First;
    Range->PageCount = PageCount;
    Range->Mc = Adapter->GartStart + (ULONGLONG)First * PAGE_SIZE;
    return STATUS_SUCCESS;
}

VOID
Rdna2GartUnmap(
    _In_ PRDNA2_ADAPTER Adapter,
    _Inout_ PRDNA2_GART_RANGE Range)
{
    volatile ULONGLONG *Pte = (volatile ULONGLONG *)Adapter->GartTable.Cpu;
    ULONG i;

    if (!Range->PageCount)
        return;

    for (i = 0; i < Range->PageCount; i++)
        Pte[Range->FirstPage + i] = 0;
    Rdna2GartFlush(Adapter);

    ExAcquireFastMutex(&Adapter->GartLock);
    RtlClearBits(&Adapter->GartMap, Range->FirstPage, Range->PageCount);
    ExReleaseFastMutex(&Adapter->GartLock);

    RtlZeroMemory(Range, sizeof(*Range));
}

VOID
Rdna2GmcReportFault(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONG Status = RREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_STATUS);

    if (!Status)
        return;

    Rdna2Log("rdna2: GCVM fault: status 0x%08lx (client %lu, vmid %lu, %s, mapping %lu, permission 0x%lx), "
             "page 0x%lx%08lx\n",
             Status,
             FGET(Status, GCVM_L2_PROTECTION_FAULT_STATUS, CID),
             FGET(Status, GCVM_L2_PROTECTION_FAULT_STATUS, VMID),
             FGET(Status, GCVM_L2_PROTECTION_FAULT_STATUS, RW) ? "write" : "read",
             FGET(Status, GCVM_L2_PROTECTION_FAULT_STATUS, MAPPING_ERROR),
             FGET(Status, GCVM_L2_PROTECTION_FAULT_STATUS, PERMISSION_FAULTS),
             RREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_ADDR_HI32),
             RREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_ADDR_LO32));

    WREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_CNTL,
         FSET(RREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_CNTL), GCVM_L2_PROTECTION_FAULT_CNTL,
              CLEAR_PROTECTION_FAULT_STATUS_ADDR, 1));
}

/* GFXHUB *********************************************************************/

static
VOID
Rdna2GfxhubProgram(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONGLONG GartEnd = Adapter->GartStart + RDNA2_GART_SIZE - 1;
    ULONGLONG TablePa = Rdna2VramPhys(Adapter, Adapter->GartTable.Offset) | GPUVM_PTE_VALID;
    ULONGLONG ScratchPa = Rdna2VramPhys(Adapter, Adapter->Scratch.Offset);
    ULONG Distance, Tmp, i;

    /* GART aperture of VMID 0 */
    WREG(Adapter, Gc, mmGCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32, (ULONG)TablePa);
    WREG(Adapter, Gc, mmGCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32, (ULONG)(TablePa >> 32));
    WREG(Adapter, Gc, mmGCVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32, (ULONG)(Adapter->GartStart >> 12));
    WREG(Adapter, Gc, mmGCVM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32, (ULONG)(Adapter->GartStart >> 44));
    WREG(Adapter, Gc, mmGCVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32, (ULONG)(GartEnd >> 12));
    WREG(Adapter, Gc, mmGCVM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32, (ULONG)(GartEnd >> 44));

    /* System aperture: the carve-out; no AGP (bottom above top) */
    WREG(Adapter, Gc, mmGCMC_VM_AGP_BASE, 0);
    WREG(Adapter, Gc, mmGCMC_VM_AGP_BOT, 0xFFFFFF);
    WREG(Adapter, Gc, mmGCMC_VM_AGP_TOP, 0);
    WREG(Adapter, Gc, mmGCMC_VM_SYSTEM_APERTURE_LOW_ADDR, (ULONG)(Adapter->FbStart >> 18));
    WREG(Adapter, Gc, mmGCMC_VM_SYSTEM_APERTURE_HIGH_ADDR, (ULONG)(Adapter->FbEnd >> 18));
    WREG(Adapter, Gc, mmGCMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB, (ULONG)(ScratchPa >> 12));
    WREG(Adapter, Gc, mmGCMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB, (ULONG)(ScratchPa >> 44));
    WREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32, (ULONG)(ScratchPa >> 12));
    WREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32, (ULONG)(ScratchPa >> 44));

    Tmp = RREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_CNTL2);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL2, ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY, 1);
    WREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_CNTL2, Tmp);

    /* L1 TLB */
    Tmp = RREG(Adapter, Gc, mmGCMC_VM_MX_L1_TLB_CNTL);
    Tmp = FSET(Tmp, GCMC_VM_MX_L1_TLB_CNTL, ENABLE_L1_TLB, 1);
    Tmp = FSET(Tmp, GCMC_VM_MX_L1_TLB_CNTL, SYSTEM_ACCESS_MODE, 3);
    Tmp = FSET(Tmp, GCMC_VM_MX_L1_TLB_CNTL, ENABLE_ADVANCED_DRIVER_MODEL, 1);
    Tmp = FSET(Tmp, GCMC_VM_MX_L1_TLB_CNTL, SYSTEM_APERTURE_UNMAPPED_ACCESS, 0);
    Tmp = FSET(Tmp, GCMC_VM_MX_L1_TLB_CNTL, MTYPE, GPUVM_MTYPE_UC);
    WREG(Adapter, Gc, mmGCMC_VM_MX_L1_TLB_CNTL, Tmp);

    /* L2 */
    Tmp = RREG(Adapter, Gc, mmGCVM_L2_CNTL);
    Tmp = FSET(Tmp, GCVM_L2_CNTL, ENABLE_L2_CACHE, 1);
    Tmp = FSET(Tmp, GCVM_L2_CNTL, ENABLE_L2_FRAGMENT_PROCESSING, 0);
    Tmp = FSET(Tmp, GCVM_L2_CNTL, ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY, 1);
    Tmp = FSET(Tmp, GCVM_L2_CNTL, L2_PDE0_CACHE_TAG_GENERATION_MODE, 0);
    Tmp = FSET(Tmp, GCVM_L2_CNTL, PDE_FAULT_CLASSIFICATION, 0);
    Tmp = FSET(Tmp, GCVM_L2_CNTL, CONTEXT1_IDENTITY_ACCESS_MODE, 1);
    Tmp = FSET(Tmp, GCVM_L2_CNTL, IDENTITY_MODE_FRAGMENT_SIZE, 0);
    WREG(Adapter, Gc, mmGCVM_L2_CNTL, Tmp);

    Tmp = RREG(Adapter, Gc, mmGCVM_L2_CNTL2);
    Tmp = FSET(Tmp, GCVM_L2_CNTL2, INVALIDATE_ALL_L1_TLBS, 1);
    Tmp = FSET(Tmp, GCVM_L2_CNTL2, INVALIDATE_L2_CACHE, 1);
    WREG(Adapter, Gc, mmGCVM_L2_CNTL2, Tmp);

    Tmp = mmGCVM_L2_CNTL3_DEFAULT;
    Tmp = FSET(Tmp, GCVM_L2_CNTL3, BANK_SELECT, 9);
    Tmp = FSET(Tmp, GCVM_L2_CNTL3, L2_CACHE_BIGK_FRAGMENT_SIZE, 6);
    WREG(Adapter, Gc, mmGCVM_L2_CNTL3, Tmp);

    Tmp = mmGCVM_L2_CNTL4_DEFAULT;
    Tmp = FSET(Tmp, GCVM_L2_CNTL4, VMC_TAP_PDE_REQUEST_PHYSICAL, 0);
    Tmp = FSET(Tmp, GCVM_L2_CNTL4, VMC_TAP_PTE_REQUEST_PHYSICAL, 0);
    WREG(Adapter, Gc, mmGCVM_L2_CNTL4, Tmp);

    Tmp = mmGCVM_L2_CNTL5_DEFAULT;
    Tmp = FSET(Tmp, GCVM_L2_CNTL5, L2_CACHE_SMALLK_FRAGMENT_SIZE, 0);
    WREG(Adapter, Gc, mmGCVM_L2_CNTL5, Tmp);

    /* VMID 0: one flat level */
    Tmp = RREG(Adapter, Gc, mmGCVM_CONTEXT0_CNTL);
    Tmp = FSET(Tmp, GCVM_CONTEXT0_CNTL, ENABLE_CONTEXT, 1);
    Tmp = FSET(Tmp, GCVM_CONTEXT0_CNTL, PAGE_TABLE_DEPTH, 0);
    Tmp = FSET(Tmp, GCVM_CONTEXT0_CNTL, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT, 0);
    WREG(Adapter, Gc, mmGCVM_CONTEXT0_CNTL, Tmp);

    /* Invalidation engines cover the whole address space */
    Distance = mmGCVM_INVALIDATE_ENG1_ADDR_RANGE_LO32 - mmGCVM_INVALIDATE_ENG0_ADDR_RANGE_LO32;
    for (i = 0; i < 18; i++)
    {
        Rdna2Write(Adapter, RDNA2_REG(Adapter, Gc, mmGCVM_INVALIDATE_ENG0_ADDR_RANGE_LO32) + i * Distance, 0xFFFFFFFF);
        Rdna2Write(Adapter, RDNA2_REG(Adapter, Gc, mmGCVM_INVALIDATE_ENG0_ADDR_RANGE_HI32) + i * Distance, 0x1F);
    }

    /* Faults go to the default page instead of hanging the client */
    Tmp = RREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_CNTL);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, RANGE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, PDE0_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, PDE1_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, PDE2_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, TRANSLATE_FURTHER_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, NACK_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, VALID_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, READ_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, WRITE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    Tmp = FSET(Tmp, GCVM_L2_PROTECTION_FAULT_CNTL, EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    WREG(Adapter, Gc, mmGCVM_L2_PROTECTION_FAULT_CNTL, Tmp);
}

/* BRING UP *******************************************************************/

static
NTSTATUS
Rdna2MapRegion(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PHYSICAL_ADDRESS Phys;
    ULONGLONG Start, GopEnd = 0;

    if (Adapter->Display.Found &&
        Adapter->Display.SurfaceMc >= Adapter->FbStart && Adapter->Display.SurfaceMc <= Adapter->FbEnd)
    {
        GopEnd = Adapter->Display.SurfaceMc - Adapter->FbStart +
                 (ULONGLONG)Adapter->Display.PitchPixels * 4 * Adapter->Display.VActive;
    }
    else
    {
        /* Nothing known about the scan out: keep well clear of the bottom */
        GopEnd = 32ULL * 1024 * 1024;
    }

    Start = (GopEnd + 0x1FFFFF) & ~0x1FFFFFULL;
    if (Start + RDNA2_REGION_SIZE + RDNA2_TOP_RESERVE > Adapter->VramSize)
    {
        Rdna2Log("rdna2: no room for %lu MB behind the frame buffer (ends at %I64u MB of %I64u MB)\n",
                 RDNA2_REGION_SIZE >> 20, GopEnd >> 20, Adapter->VramSize >> 20);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Adapter->RegionOffset = Start;
    Adapter->RegionSize = RDNA2_REGION_SIZE;
    Adapter->RegionUsed = 0;

    if (Adapter->FbPhys)
    {
        Phys.QuadPart = (LONGLONG)Rdna2VramPhys(Adapter, Start);
        Adapter->RegionCpu = MmMapIoSpace(Phys, RDNA2_REGION_SIZE, MmNonCached);
        Adapter->RegionThroughBar = FALSE;
    }

    if (!Adapter->RegionCpu && Start + RDNA2_REGION_SIZE <= Adapter->VramBarSize)
    {
        Phys.QuadPart = Adapter->VramBar.QuadPart + (LONGLONG)Start;
        Adapter->RegionCpu = MmMapIoSpace(Phys, RDNA2_REGION_SIZE, MmNonCached);
        Adapter->RegionThroughBar = TRUE;
    }

    if (!Adapter->RegionCpu)
        return STATUS_INSUFFICIENT_RESOURCES;

    Rdna2Log("rdna2: driver region at carve-out offset %I64u MB (%lu MB), mapped through %s\n",
             Start >> 20, RDNA2_REGION_SIZE >> 20, Adapter->RegionThroughBar ? "BAR 0" : "its physical address");
    return STATUS_SUCCESS;
}

NTSTATUS
Rdna2GmcReadLayout(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PAGED_CODE();

    Adapter->FbStart = (ULONGLONG)FGET(RREG(Adapter, Gc, mmGCMC_VM_FB_LOCATION_BASE),
                                       GCMC_VM_FB_LOCATION_BASE, FB_BASE) << 24;
    Adapter->FbEnd = ((ULONGLONG)FGET(RREG(Adapter, Gc, mmGCMC_VM_FB_LOCATION_TOP),
                                      GCMC_VM_FB_LOCATION_TOP, FB_TOP) << 24) | 0xFFFFFF;
    Adapter->FbPhys = (ULONGLONG)FGET(RREG(Adapter, Gc, mmGCMC_VM_FB_OFFSET), GCMC_VM_FB_OFFSET, FB_OFFSET) << 24;

    Rdna2Log("rdna2: carve-out MC 0x%I64x-0x%I64x, physical 0x%I64x, %I64u MB; BAR 0 0x%I64x (%I64u MB)\n",
             Adapter->FbStart, Adapter->FbEnd, Adapter->FbPhys, Adapter->VramSize >> 20,
             Adapter->VramBar.QuadPart, Adapter->VramBarSize >> 20);

    if (Adapter->FbEnd <= Adapter->FbStart || Adapter->FbEnd - Adapter->FbStart + 1 < Adapter->VramSize)
    {
        Rdna2Log("rdna2: the FB location does not cover the carve-out\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (!Adapter->FbPhys)
    {
        /* The page table base has to be a physical address */
        Rdna2Log("rdna2: no FB offset, the carve-out has no known physical address\n");
        return STATUS_NOT_SUPPORTED;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
Rdna2GmcInitialize(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONG Bitmap;
    NTSTATUS Status;

    PAGED_CODE();

    Status = Rdna2MapRegion(Adapter);
    if (!NT_SUCCESS(Status))
        return Status;

    /* GART: below the carve-out if there is room, else above it on a 4 GB boundary */
    if (Adapter->FbStart >= RDNA2_GART_SIZE)
        Adapter->GartStart = 0;
    else
        Adapter->GartStart = (Adapter->FbEnd + 0x100000000ULL) & ~0xFFFFFFFFULL;

    Status = Rdna2VramAllocate(Adapter, PAGE_SIZE, PAGE_SIZE, &Adapter->Scratch);
    if (NT_SUCCESS(Status))
        Status = Rdna2VramAllocate(Adapter, RDNA2_GART_PAGES * sizeof(ULONGLONG), PAGE_SIZE, &Adapter->GartTable);
    if (!NT_SUCCESS(Status))
        return Status;

    Bitmap = (RDNA2_GART_PAGES + 31) / 32 * sizeof(ULONG);
    Adapter->GartBits = ExAllocatePoolWithTag(NonPagedPool, Bitmap, RDNA2_TAG);
    if (!Adapter->GartBits)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlInitializeBitMap(&Adapter->GartMap, Adapter->GartBits, RDNA2_GART_PAGES);
    RtlClearAllBits(&Adapter->GartMap);

    Rdna2Log("rdna2: GFXHUB before: CONTEXT0_CNTL 0x%08lx, MX_L1_TLB_CNTL 0x%08lx, L2_CNTL 0x%08lx, "
             "aperture 0x%lx-0x%lx, AGP 0x%lx-0x%lx\n",
             RREG(Adapter, Gc, mmGCVM_CONTEXT0_CNTL), RREG(Adapter, Gc, mmGCMC_VM_MX_L1_TLB_CNTL),
             RREG(Adapter, Gc, mmGCVM_L2_CNTL), RREG(Adapter, Gc, mmGCMC_VM_SYSTEM_APERTURE_LOW_ADDR),
             RREG(Adapter, Gc, mmGCMC_VM_SYSTEM_APERTURE_HIGH_ADDR), RREG(Adapter, Gc, mmGCMC_VM_AGP_BOT),
             RREG(Adapter, Gc, mmGCMC_VM_AGP_TOP));

    Rdna2GfxhubProgram(Adapter);
    Adapter->GmcReady = TRUE;

    Status = Rdna2GartFlush(Adapter);
    if (!NT_SUCCESS(Status))
    {
        Adapter->GmcReady = FALSE;
        return Status;
    }

    Rdna2Log("rdna2: GART %I64u MB at MC 0x%I64x, table at 0x%I64x\n",
             RDNA2_GART_SIZE >> 20, Adapter->GartStart, Adapter->GartTable.Mc);
    return STATUS_SUCCESS;
}

VOID
Rdna2GmcShutdown(
    _In_ PRDNA2_ADAPTER Adapter)
{
    /* GFXHUB stays programmed: the engines that used it are stopped */
    Adapter->GmcReady = FALSE;

    if (Adapter->GartBits)
    {
        ExFreePoolWithTag(Adapter->GartBits, RDNA2_TAG);
        Adapter->GartBits = NULL;
    }

    if (Adapter->RegionCpu)
    {
        MmUnmapIoSpace(Adapter->RegionCpu, Adapter->RegionSize);
        Adapter->RegionCpu = NULL;
    }

    Adapter->RegionUsed = 0;
}
