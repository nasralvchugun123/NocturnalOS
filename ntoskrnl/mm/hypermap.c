/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Hyperspace: short lived per-processor mappings of physical pages
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * Every address space has its own hyperspace. The first page table of it
 * holds MI_HYPERSPACE_PTES mapping slots, MI_HYPERSPACE_SLOTS_PER_CPU of them
 * per processor. A slot is only used at DISPATCH_LEVEL, so the thread can not
 * move to another processor or address space while it holds one, and only a
 * local INVLPG is needed when it is released.
 */

/* GLOBALS *******************************************************************/

#define MI_HYPERSPACE_MAX_CPUS              (MI_HYPERSPACE_PTES / MI_HYPERSPACE_SLOTS_PER_CPU)

C_ASSERT(MI_HYPERSPACE_SLOTS_PER_CPU <= 8);

static UCHAR MiHyperSpaceSlotsInUse[MI_HYPERSPACE_MAX_CPUS];
static PMMPTE MiFirstMappingPte;

/* INITIALIZATION ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
MiInitializeHyperSpace(VOID)
{
    ULONG i;

    MiFirstMappingPte = MiGetPteAddress((PVOID)MI_MAPPING_RANGE_START);

    //
    // The boot code made the page table valid; every slot starts empty
    //
    ASSERT(MiIsPdeForAddressValid((PVOID)MI_MAPPING_RANGE_START));
    for (i = 0; i < MI_HYPERSPACE_PTES; i++)
    {
        MI_ERASE_PTE(&MiFirstMappingPte[i]);
    }
    KeFlushCurrentTb();

    RtlZeroMemory(MiHyperSpaceSlotsInUse, sizeof(MiHyperSpaceSlotsInUse));
}

/* MAPPING *******************************************************************/

PVOID
NTAPI
MiMapPageInHyperSpaceAtDpc(
    _In_opt_ PEPROCESS Process,
    _In_ PFN_NUMBER PageFrameIndex)
{
    ULONG Cpu, Slot;
    UCHAR InUse;
    PMMPTE PointerPte;
    MMPTE TempPte;

    UNREFERENCED_PARAMETER(Process);
    ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);

    Cpu = KeGetCurrentProcessorNumber();
    ASSERT(Cpu < MI_HYPERSPACE_MAX_CPUS);

    InUse = MiHyperSpaceSlotsInUse[Cpu];
    for (Slot = 0; Slot < MI_HYPERSPACE_SLOTS_PER_CPU; Slot++)
    {
        if (!(InUse & (1 << Slot))) break;
    }

    if (Slot == MI_HYPERSPACE_SLOTS_PER_CPU)
    {
        KeBugCheckEx(MEMORY_MANAGEMENT, 0x3451, Cpu, PageFrameIndex, InUse);
    }

    MiHyperSpaceSlotsInUse[Cpu] = InUse | (UCHAR)(1 << Slot);

    PointerPte = &MiFirstMappingPte[Cpu * MI_HYPERSPACE_SLOTS_PER_CPU + Slot];
    ASSERT(PointerPte->u.Long == 0);

    MI_MAKE_VALID_KERNEL_PTE(&TempPte, PageFrameIndex, MM_READWRITE);
    MI_WRITE_VALID_PTE(PointerPte, TempPte);

    return MiGetVirtualAddressMappedByPte(PointerPte);
}

VOID
NTAPI
MiUnmapPageInHyperSpaceFromDpc(
    _In_opt_ PEPROCESS Process,
    _In_ PVOID Address)
{
    PMMPTE PointerPte;
    ULONG Index, Cpu;

    UNREFERENCED_PARAMETER(Process);
    ASSERT(KeGetCurrentIrql() >= DISPATCH_LEVEL);

    PointerPte = MiGetPteAddress(Address);
    Index = (ULONG)(PointerPte - MiFirstMappingPte);
    ASSERT(Index < MI_HYPERSPACE_PTES);

    Cpu = KeGetCurrentProcessorNumber();
    ASSERT((Index / MI_HYPERSPACE_SLOTS_PER_CPU) == Cpu);

    MI_ERASE_PTE(PointerPte);
    MiFlushTbEntryLocal(Address);

    MiHyperSpaceSlotsInUse[Cpu] &= (UCHAR)~(1 << (Index % MI_HYPERSPACE_SLOTS_PER_CPU));
}

PVOID
NTAPI
MiMapPageInHyperSpace(
    _In_opt_ PEPROCESS Process,
    _In_ PFN_NUMBER PageFrameIndex,
    _Out_ PKIRQL OldIrql)
{
    KeRaiseIrql(DISPATCH_LEVEL, OldIrql);
    return MiMapPageInHyperSpaceAtDpc(Process, PageFrameIndex);
}

VOID
NTAPI
MiUnmapPageInHyperSpace(
    _In_opt_ PEPROCESS Process,
    _In_ PVOID Address,
    _In_ KIRQL OldIrql)
{
    MiUnmapPageInHyperSpaceFromDpc(Process, Address);
    KeLowerIrql(OldIrql);
}

/* MULTI-PAGE MAPPINGS *******************************************************/

PVOID
NTAPI
MiMapPagesInZeroSpace(
    _In_ PPFN_NUMBER PageArray,
    _In_ PFN_NUMBER NumberOfPages)
{
    //
    // Large runs go through system PTEs; their release is batched
    //
    return MiMapPagesToSystemPtes(PageArray, NumberOfPages, MM_READWRITE, MiCached);
}

VOID
NTAPI
MiUnmapPagesInZeroSpace(
    _In_ PVOID VirtualAddress,
    _In_ PFN_NUMBER NumberOfPages)
{
    MiUnmapSystemPtes(VirtualAddress, NumberOfPages);
}

/* PHYSICAL PAGE ACCESS ******************************************************/

VOID
NTAPI
MiZeroPhysicalPage(
    _In_ PFN_NUMBER PageFrameIndex)
{
    KIRQL OldIrql;
    PVOID Va;

    Va = MiMapPageInHyperSpace(NULL, PageFrameIndex, &OldIrql);
    RtlZeroMemory(Va, PAGE_SIZE);
    MiUnmapPageInHyperSpace(NULL, Va, OldIrql);
}

VOID
NTAPI
MiCopyPhysicalPage(
    _In_ PFN_NUMBER DestinationPage,
    _In_ PFN_NUMBER SourcePage)
{
    KIRQL OldIrql;
    PVOID Source, Destination;

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    Source = MiMapPageInHyperSpaceAtDpc(NULL, SourcePage);
    Destination = MiMapPageInHyperSpaceAtDpc(NULL, DestinationPage);

    RtlCopyMemory(Destination, Source, PAGE_SIZE);

    MiUnmapPageInHyperSpaceFromDpc(NULL, Destination);
    MiUnmapPageInHyperSpaceFromDpc(NULL, Source);
    KeLowerIrql(OldIrql);
}

VOID
NTAPI
MiCopyFromPhysicalPage(
    _Out_ PVOID Destination,
    _In_ PFN_NUMBER SourcePage,
    _In_ ULONG Offset,
    _In_ ULONG Length)
{
    KIRQL OldIrql;
    PVOID Source;

    ASSERT(Offset + Length <= PAGE_SIZE);

    Source = MiMapPageInHyperSpace(NULL, SourcePage, &OldIrql);
    RtlCopyMemory(Destination, (PUCHAR)Source + Offset, Length);
    MiUnmapPageInHyperSpace(NULL, Source, OldIrql);
}

/* EOF */
