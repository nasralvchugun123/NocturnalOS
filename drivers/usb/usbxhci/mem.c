/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     DMA memory helpers
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#include "usbxhci.h"

#define NDEBUG
#include <debug.h>
#define XHCI_DIAG_SOURCE_CATEGORY XHCI_DIAG_CAT_MEMORY
#undef DPRINT
#undef DPRINT1
#define DPRINT(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_TRACE, __VA_ARGS__)
#define DPRINT1(...) XhciDiagPrint(XHCI_DIAG_SOURCE_CATEGORY, XHCI_DIAG_LEVEL_INFO, __VA_ARGS__)


/*
 * All xHCI structures are allocated below 4 GiB. That keeps the driver
 * independent of HCCPARAMS1.AC64 and costs nothing on a desktop machine.
 * A non-zero BoundaryBytes makes sure the block never crosses that boundary
 * (TRB buffers must not cross a 64 KiB boundary).
 */
NTSTATUS
XhciDmaAlloc(
    _Out_ PXHCI_DMA Dma,
    _In_ SIZE_T Size,
    _In_ MEMORY_CACHING_TYPE Cache,
    _In_ ULONG BoundaryBytes)
{
    PHYSICAL_ADDRESS Low, High, Boundary;

    RtlZeroMemory(Dma, sizeof(*Dma));

    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFULL;
    Boundary.QuadPart = BoundaryBytes;

    Dma->Va = MmAllocateContiguousMemorySpecifyCache(Size, Low, High, Boundary, Cache);
    if (!Dma->Va)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Dma->Va, Size);
    Dma->Pa = MmGetPhysicalAddress(Dma->Va);
    Dma->Size = Size;
    Dma->Cache = Cache;
    return STATUS_SUCCESS;
}

VOID
XhciDmaFree(
    _Inout_ PXHCI_DMA Dma)
{
    if (Dma->Va)
        MmFreeContiguousMemorySpecifyCache(Dma->Va, Dma->Size, Dma->Cache);

    RtlZeroMemory(Dma, sizeof(*Dma));
}

VOID
XhciBouncePoolInit(
    _In_ PXHCI_FDO Fdo)
{
    ULONG i, Missing = 0;

    KeInitializeSpinLock(&Fdo->BounceLock);
    Fdo->BounceSmall.Next = NULL;
    Fdo->BounceLarge.Next = NULL;

    for (i = 0; i < RTL_NUMBER_OF(Fdo->BouncePool); i++)
    {
        BOOLEAN Small = (i < XHCI_BOUNCE_SMALL_COUNT);
        PXHCI_BOUNCE Bounce = &Fdo->BouncePool[i];

        if (!NT_SUCCESS(XhciDmaAlloc(&Bounce->Dma,
                                     Small ? PAGE_SIZE : XHCI_MAX_TRANSFER,
                                     MmCached,
                                     0x10000)))
        {
            Missing++;
            continue;
        }

        PushEntryList(Small ? &Fdo->BounceSmall : &Fdo->BounceLarge, &Bounce->Link);
    }

    if (Missing)
        DPRINT1("xHCI: %lu bounce buffers could not be allocated\n", Missing);
}

VOID
XhciBouncePoolFree(
    _In_ PXHCI_FDO Fdo)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Fdo->BouncePool); i++)
        XhciDmaFree(&Fdo->BouncePool[i].Dma);

    Fdo->BounceSmall.Next = NULL;
    Fdo->BounceLarge.Next = NULL;
}

PXHCI_BOUNCE
XhciBounceGet(
    _In_ PXHCI_FDO Fdo,
    _In_ ULONG Length)
{
    PSINGLE_LIST_ENTRY Entry = NULL;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Fdo->BounceLock, &OldIrql);
    if (Length <= PAGE_SIZE)
        Entry = PopEntryList(&Fdo->BounceSmall);
    if (!Entry)
        Entry = PopEntryList(&Fdo->BounceLarge);
    KeReleaseSpinLock(&Fdo->BounceLock, OldIrql);

    return Entry ? CONTAINING_RECORD(Entry, XHCI_BOUNCE, Link) : NULL;
}

VOID
XhciBouncePut(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_BOUNCE Bounce)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Fdo->BounceLock, &OldIrql);
    PushEntryList((Bounce->Dma.Size <= PAGE_SIZE) ? &Fdo->BounceSmall : &Fdo->BounceLarge,
                  &Bounce->Link);
    KeReleaseSpinLock(&Fdo->BounceLock, OldIrql);
}
