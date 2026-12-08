/*
 * PROJECT:     NocturnalOS OS Loader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     x64 kernel address space, descriptor tables and the jump
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>
#include <osl.h>

DBG_DEFAULT_CHANNEL(WINDOWS);

/* GLOBALS ********************************************************************/

/* Kernel address space layout (xdk/amd64) */
#define OSL_PTE_BASE                0xFFFFF68000000000ULL
#define OSL_SHARED_USER_DATA        0xFFFFF78000000000ULL
#define OSL_HAL_VA_START            0xFFFFFFFFFFC00000ULL
#define OSL_APIC_BASE               0xFFFFFFFFFFFE0000ULL

#define OSL_PXI(Va)                 (((ULONGLONG)(Va) >> 39) & 0x1FF)
#define OSL_PPI(Va)                 (((ULONGLONG)(Va) >> 30) & 0x1FF)
#define OSL_PDI(Va)                 (((ULONGLONG)(Va) >> 21) & 0x1FF)
#define OSL_PTI(Va)                 (((ULONGLONG)(Va) >> 12) & 0x1FF)

#define PTE_VALID                   0x001ULL
#define PTE_WRITE                   0x002ULL
#define PTE_WRITE_THROUGH           0x008ULL
#define PTE_CACHE_DISABLE           0x010ULL
#define PTE_FRAME_MASK              0x000FFFFFFFFFF000ULL

/* Selectors the kernel expects (ndk/amd64/ketypes.h) */
#define OSL_GDT_ENTRIES             128
#define OSL_IDT_ENTRIES             256
#define OSL_SELECTOR_R0_CODE        0x10
#define OSL_SELECTOR_R0_DATA        0x18
#define OSL_SELECTOR_R3_CMCODE      0x20
#define OSL_SELECTOR_R3_DATA        0x28
#define OSL_SELECTOR_R3_CODE        0x30
#define OSL_SELECTOR_SYS_TSS        0x40
#define OSL_SELECTOR_R3_CMTEB       0x50

#define OSL_KERNEL_STACK_PAGES      16

/* Inside the transfer page */
#define OSL_TRANSFER_CODE_OFFSET    0x000
#define OSL_RETURN_STUB_OFFSET      0x300
#define OSL_TRANSFER_BLOCK_OFFSET   0x400

#include <pshpack1.h>
struct _OSL_TRANSFER_BLOCK
{
    ULONGLONG Cr3;              /* 0  */
    USHORT GdtLimit;            /* 8  */
    ULONGLONG GdtBase;          /* 10 */
    USHORT IdtLimit;            /* 18 */
    ULONGLONG IdtBase;          /* 20 */
    ULONG Reserved;             /* 28 */
    ULONGLONG KernelStack;      /* 32 */
    ULONGLONG KernelEntry;      /* 40 */
    ULONGLONG LoaderBlock;      /* 48 */
};
#include <poppack.h>

C_ASSERT(FIELD_OFFSET(OSL_TRANSFER_BLOCK, GdtLimit) == 8);
C_ASSERT(FIELD_OFFSET(OSL_TRANSFER_BLOCK, IdtLimit) == 18);
C_ASSERT(FIELD_OFFSET(OSL_TRANSFER_BLOCK, KernelStack) == 32);

/* oslxfer.S, copied into the transfer page */
extern UCHAR OslpTransferStub[];
extern UCHAR OslpTransferStubEnd[];
extern UCHAR OslpReturnStub[];
extern UCHAR OslpReturnStubEnd[];

static PUCHAR OslpTransferPage;
static PUCHAR OslpGdtIdt;
static PUCHAR OslpTss;
static PUCHAR OslpKernelStack;
static PUCHAR OslpSharedUserData;

static PULONGLONG OslpPml4;
static PUCHAR OslpTablePool;
static ULONG OslpTablePoolPages;
static ULONG OslpTablePoolUsed;

/* FUNCTIONS ******************************************************************/

static
PVOID
OslpAllocateZeroed(
    _In_ SIZE_T Size,
    _In_ TYPE_OF_MEMORY Type)
{
    PVOID Memory = BlMmAllocateMemory(Size, Type);

    if (!Memory)
        OslFatalError("Out of memory below 1 GB for the kernel's startup structures.");

    RtlZeroMemory(Memory, BL_PAGES(Size) << EFI_PAGE_SHIFT);
    return Memory;
}

static
VOID
OslpSetGdtEntry(
    _In_ ULONG Selector,
    _In_ ULONGLONG Value)
{
    *(PULONGLONG)(OslpGdtIdt + Selector) = Value;
}

/* Everything the processor needs at the jump, allocated while we still can */
VOID
OslPrepareArchitecture(VOID)
{
    PLOADER_PARAMETER_BLOCK LoaderBlock = &OslLoaderBlock->LoaderBlock;
    POSL_TRANSFER_BLOCK Transfer;
    ULONGLONG TssBase, TssLimit;
    SIZE_T StubSize = OslpTransferStubEnd - OslpTransferStub;
    SIZE_T ReturnSize = OslpReturnStubEnd - OslpReturnStub;
    PLDR_DATA_TABLE_ENTRY Kernel;

    if (StubSize > OSL_RETURN_STUB_OFFSET || ReturnSize > OSL_TRANSFER_BLOCK_OFFSET - OSL_RETURN_STUB_OFFSET)
        OslFatalError("Transfer stub does not fit its page.");

    /*
     * Not LoaderOsloaderStack: the kernel frees that type while building its
     * PFN database, and a frame both free and mapped corrupts the free lists.
     */
    OslpKernelStack = OslpAllocateZeroed(OSL_KERNEL_STACK_PAGES * EFI_PAGE_SIZE, LoaderStartupKernelStack);
    OslpSharedUserData = OslpAllocateZeroed(EFI_PAGE_SIZE, LoaderStartupPcrPage);
    OslpTss = OslpAllocateZeroed(EFI_PAGE_SIZE, LoaderMemoryData);
    OslpGdtIdt = OslpAllocateZeroed(OSL_GDT_ENTRIES * 8 + OSL_IDT_ENTRIES * 16, LoaderMemoryData);
    /* Executed under the firmware's page tables: must be loader code */
    OslpTransferPage = OslpAllocateZeroed(EFI_PAGE_SIZE, LoaderSystemCode);

    /* GDT as the kernel expects it */
    OslpSetGdtEntry(OSL_SELECTOR_R0_CODE, 0x00209B0000000000ULL);
    OslpSetGdtEntry(OSL_SELECTOR_R0_DATA, 0x00CF93000000FFFFULL);
    OslpSetGdtEntry(OSL_SELECTOR_R3_CMCODE, 0x00CFFB000000FFFFULL);
    OslpSetGdtEntry(OSL_SELECTOR_R3_DATA, 0x00CFF3000000FFFFULL);
    OslpSetGdtEntry(OSL_SELECTOR_R3_CODE, 0x0020FB0000000000ULL);
    OslpSetGdtEntry(OSL_SELECTOR_R3_CMTEB, 0xFF40F3FD50003C00ULL);

    /* 16 byte available 64-bit TSS descriptor */
    TssBase = (ULONG_PTR)OslPaToVa(OslpTss);
    TssLimit = sizeof(KTSS64) - 1;
    OslpSetGdtEntry(OSL_SELECTOR_SYS_TSS,
                    (TssLimit & 0xFFFF) |
                    ((TssBase & 0xFFFFFF) << 16) |
                    (0x89ULL << 40) |
                    (((TssLimit >> 16) & 0xF) << 48) |
                    (((TssBase >> 24) & 0xFF) << 56));
    OslpSetGdtEntry(OSL_SELECTOR_SYS_TSS + 8, TssBase >> 32);

    /* Code that switches address space and jumps, and the debug print stub */
    RtlCopyMemory(OslpTransferPage + OSL_TRANSFER_CODE_OFFSET, OslpTransferStub, StubSize);
    RtlCopyMemory(OslpTransferPage + OSL_RETURN_STUB_OFFSET, OslpReturnStub, ReturnSize);

    Kernel = CONTAINING_RECORD(LoaderBlock->LoadOrderListHead.Flink, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);

    Transfer = (POSL_TRANSFER_BLOCK)(OslpTransferPage + OSL_TRANSFER_BLOCK_OFFSET);
    Transfer->GdtLimit = OSL_GDT_ENTRIES * 8 - 1;
    Transfer->GdtBase = (ULONG_PTR)OslPaToVa(OslpGdtIdt);
    Transfer->IdtLimit = OSL_IDT_ENTRIES * 16 - 1;
    Transfer->IdtBase = (ULONG_PTR)OslPaToVa(OslpGdtIdt + OSL_GDT_ENTRIES * 8);
    Transfer->KernelStack = (ULONG_PTR)OslPaToVa(OslpKernelStack + OSL_KERNEL_STACK_PAGES * EFI_PAGE_SIZE);
    Transfer->KernelEntry = (ULONG_PTR)Kernel->EntryPoint;
    Transfer->LoaderBlock = (ULONG_PTR)OslPaToVa(LoaderBlock);

    /* The kernel calls this as its early debug print */
    LoaderBlock->u.I386.CommonDataArea = OslPaToVa(OslpTransferPage + OSL_RETURN_STUB_OFFSET);
    LoaderBlock->u.I386.MachineType = MACHINE_TYPE_ISA;

    TRACE("Kernel entry %p, stack %p\n", (PVOID)Transfer->KernelEntry, (PVOID)Transfer->KernelStack);
}

static
PULONGLONG
OslpAllocateTable(VOID)
{
    PULONGLONG Table;

    if (OslpTablePoolUsed >= OslpTablePoolPages)
        OslFatalError("Page table pool exhausted.");

    Table = (PULONGLONG)(OslpTablePool + (SIZE_T)OslpTablePoolUsed++ * EFI_PAGE_SIZE);
    return Table;
}

static
PULONGLONG
OslpGetTable(
    _In_ PULONGLONG Parent,
    _In_ ULONG Index)
{
    if (!(Parent[Index] & PTE_VALID))
    {
        PULONGLONG Table = OslpAllocateTable();

        Parent[Index] = ((ULONG_PTR)Table & PTE_FRAME_MASK) | PTE_VALID | PTE_WRITE;
        return Table;
    }

    return (PULONGLONG)(ULONG_PTR)(Parent[Index] & PTE_FRAME_MASK);
}

static
PULONGLONG
OslpGetPte(
    _In_ ULONGLONG Virtual)
{
    PULONGLONG Pdpt = OslpGetTable(OslpPml4, (ULONG)OSL_PXI(Virtual));
    PULONGLONG Pd = OslpGetTable(Pdpt, (ULONG)OSL_PPI(Virtual));
    PULONGLONG Pt = OslpGetTable(Pd, (ULONG)OSL_PDI(Virtual));

    return &Pt[OSL_PTI(Virtual)];
}

static
VOID
OslpMapPage(
    _In_ ULONGLONG Virtual,
    _In_ ULONGLONG Physical,
    _In_ ULONGLONG Attributes)
{
    *OslpGetPte(Virtual) = (Physical & PTE_FRAME_MASK) | PTE_VALID | PTE_WRITE | Attributes;
}

/*
 * The kernel's view: the self map, KSEG0 for everything it reads, the user
 * shared page, the local APIC and the HAL's page tables. Plus one identity
 * mapped page so the jump survives the CR3 switch; the kernel drops all
 * user half mappings itself.
 */
VOID
OslBuildAddressSpace(VOID)
{
    const BL_MEMORY_ALLOCATION *Allocations;
    ULONG Count, Index, Regions = 0;
    ULONG RegionBitmap[512 / 32];
    ULONGLONG Address;
    POSL_TRANSFER_BLOCK Transfer;
    int CpuInfo[4];

    /* One page table per 2 MB touched in KSEG0, plus the fixed ones */
    RtlZeroMemory(RegionBitmap, sizeof(RegionBitmap));
    Allocations = BlMmGetAllocations(&Count);
    for (Index = 0; Index < Count; Index++)
    {
        ULONGLONG First, Last, Region;

        if (!BlMmIsKernelVisibleType(Allocations[Index].MemoryType))
            continue;

        First = ((ULONGLONG)Allocations[Index].BasePage << EFI_PAGE_SHIFT) >> 21;
        Last = (((ULONGLONG)(Allocations[Index].BasePage + Allocations[Index].PageCount) << EFI_PAGE_SHIFT) - 1) >> 21;
        for (Region = First; Region <= Last && Region < 512; Region++)
            RegionBitmap[Region / 32] |= 1UL << (Region % 32);
    }
    for (Index = 0; Index < 512; Index++)
    {
        if (RegionBitmap[Index / 32] & (1UL << (Index % 32)))
            Regions++;
    }

    /* PML4, KSEG0 PDPT + PD, identity 3, shared data 3, HAL/APIC 4, the pool itself 2 */
    OslpTablePoolPages = Regions + 1 + 2 + 3 + 3 + 4 + 2 + 4;
    OslpTablePool = OslpAllocateZeroed((SIZE_T)OslpTablePoolPages * EFI_PAGE_SIZE, LoaderMemoryData);
    OslpTablePoolUsed = 0;

    /* From here on the set of kernel visible memory is final */
    BlMmFreezeAllocations();

    OslpPml4 = OslpAllocateTable();
    OslpPml4[OSL_PXI(OSL_PTE_BASE)] = ((ULONG_PTR)OslpPml4 & PTE_FRAME_MASK) | PTE_VALID | PTE_WRITE;

    Allocations = BlMmGetAllocations(&Count);
    for (Index = 0; Index < Count; Index++)
    {
        ULONGLONG Base = (ULONGLONG)Allocations[Index].BasePage << EFI_PAGE_SHIFT;
        ULONGLONG Size = (ULONGLONG)Allocations[Index].PageCount << EFI_PAGE_SHIFT;

        if (!BlMmIsKernelVisibleType(Allocations[Index].MemoryType))
            continue;

        /* The kernel hands these to its free lists, they must not stay mapped */
        if (Allocations[Index].MemoryType == LoaderLoadedProgram ||
            Allocations[Index].MemoryType == LoaderOsloaderStack)
        {
            OslFatalError("Loader memory of type %d would be both free and mapped.", Allocations[Index].MemoryType);
        }

        for (Address = Base; Address < Base + Size; Address += EFI_PAGE_SIZE)
            OslpMapPage(Address | OSL_KSEG0_BASE, Address, 0);
    }

    OslpMapPage((ULONG_PTR)OslpTransferPage, (ULONG_PTR)OslpTransferPage, 0);
    OslpMapPage(OSL_SHARED_USER_DATA, (ULONG_PTR)OslpSharedUserData, 0);

    /* Local APIC, uncached */
    __cpuid(CpuInfo, 1);
    if (CpuInfo[3] & (1 << 9))
    {
        ULONGLONG ApicPhysical = __readmsr(0x1B) & 0x000FFFFFFFFFF000ULL;

        OslpMapPage(OSL_APIC_BASE, ApicPhysical, PTE_CACHE_DISABLE | PTE_WRITE_THROUGH);
    }

    /* Page tables for the HAL's 4 MB of fixed mappings */
    OslpGetTable(OslpGetTable(OslpGetTable(OslpPml4, (ULONG)OSL_PXI(OSL_HAL_VA_START)),
                              (ULONG)OSL_PPI(OSL_HAL_VA_START)),
                 (ULONG)OSL_PDI(OSL_HAL_VA_START));
    OslpGetTable(OslpGetTable(OslpGetTable(OslpPml4, (ULONG)OSL_PXI(OSL_HAL_VA_START)),
                              (ULONG)OSL_PPI(OSL_HAL_VA_START)),
                 (ULONG)OSL_PDI(OSL_HAL_VA_START + 0x200000));

    Transfer = (POSL_TRANSFER_BLOCK)(OslpTransferPage + OSL_TRANSFER_BLOCK_OFFSET);
    Transfer->Cr3 = (ULONG_PTR)OslpPml4;

    TRACE("Address space: %lu KSEG0 page tables, %lu of %lu pool pages used\n",
          Regions, OslpTablePoolUsed, OslpTablePoolPages);
}

DECLSPEC_NORETURN
VOID
OslTransferToKernel(VOID)
{
    VOID (*Transfer)(POSL_TRANSFER_BLOCK) = (PVOID)(OslpTransferPage + OSL_TRANSFER_CODE_OFFSET);

    _disable();
    Transfer((POSL_TRANSFER_BLOCK)(OslpTransferPage + OSL_TRANSFER_BLOCK_OFFSET));

    for (;;)
        __halt();
}

/* EOF */
