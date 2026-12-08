/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Loader heap, visible to the kernel
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(HEAP);

/* GLOBALS ********************************************************************/

/*
 * Boundary tag heap over page runs below the kernel visible limit. Loader
 * block structures, configuration data and the boot driver list come from
 * here and are read by the kernel through KSEG0, so the segments are
 * LoaderOsloaderHeap pages.
 */
typedef struct _BL_HEAP_BLOCK
{
    SIZE_T Size;            /* whole block, multiple of 16, bit 0 = busy */
    SIZE_T PreviousSize;    /* 0 for the first block of a segment */
} BL_HEAP_BLOCK, *PBL_HEAP_BLOCK;

typedef struct _BL_HEAP_FREE_BLOCK
{
    BL_HEAP_BLOCK Header;
    LIST_ENTRY Links;
} BL_HEAP_FREE_BLOCK, *PBL_HEAP_FREE_BLOCK;

C_ASSERT(sizeof(BL_HEAP_BLOCK) == 16);

#define BL_HEAP_BUSY                1
#define BL_HEAP_GRANULARITY         16
#define BL_HEAP_MIN_BLOCK           sizeof(BL_HEAP_FREE_BLOCK)
#define BL_HEAP_SEGMENT_PAGES       256     /* 1 MB */

static LIST_ENTRY BlpHeapFreeList = { &BlpHeapFreeList, &BlpHeapFreeList };

/* FUNCTIONS ******************************************************************/

static __inline SIZE_T
BlpHeapBlockSize(
    _In_ PBL_HEAP_BLOCK Block)
{
    return Block->Size & ~(SIZE_T)BL_HEAP_BUSY;
}

static __inline PBL_HEAP_BLOCK
BlpHeapNextBlock(
    _In_ PBL_HEAP_BLOCK Block)
{
    return (PBL_HEAP_BLOCK)((PUCHAR)Block + BlpHeapBlockSize(Block));
}

static
VOID
BlpHeapInsertFree(
    _In_ PBL_HEAP_BLOCK Block)
{
    PBL_HEAP_FREE_BLOCK Free = (PBL_HEAP_FREE_BLOCK)Block;

    Block->Size &= ~(SIZE_T)BL_HEAP_BUSY;
    InsertHeadList(&BlpHeapFreeList, &Free->Links);
}

static
BOOLEAN
BlpHeapGrow(
    _In_ SIZE_T Needed)
{
    PFN_NUMBER Pages;
    ULONGLONG Address;
    PBL_HEAP_BLOCK Block, Sentinel;
    SIZE_T Size;

    /* Room for the block and the end sentinel */
    Pages = max(BL_HEAP_SEGMENT_PAGES, BL_PAGES(Needed + sizeof(BL_HEAP_BLOCK)));
    if (!NT_SUCCESS(BlMmAllocatePages(LoaderOsloaderHeap, Pages, &Address)))
        return FALSE;

    Size = ((SIZE_T)Pages << EFI_PAGE_SHIFT) - sizeof(BL_HEAP_BLOCK);

    Block = (PBL_HEAP_BLOCK)(ULONG_PTR)Address;
    Block->Size = Size;
    Block->PreviousSize = 0;

    Sentinel = BlpHeapNextBlock(Block);
    Sentinel->Size = BL_HEAP_BUSY;
    Sentinel->PreviousSize = Size;

    BlpHeapInsertFree(Block);
    TRACE("Heap segment at 0x%I64x, %Iu pages\n", Address, Pages);
    return TRUE;
}

PVOID
BlMmAllocateHeap(
    _In_ SIZE_T Size)
{
    PLIST_ENTRY Entry;
    PBL_HEAP_FREE_BLOCK Free;
    PBL_HEAP_BLOCK Block, Rest, Next;
    SIZE_T Needed, BlockSize;
    BOOLEAN Grown = FALSE;

    if (Size == 0)
        Size = 1;

    Needed = (Size + sizeof(BL_HEAP_BLOCK) + BL_HEAP_GRANULARITY - 1) & ~(SIZE_T)(BL_HEAP_GRANULARITY - 1);
    if (Needed < BL_HEAP_MIN_BLOCK)
        Needed = BL_HEAP_MIN_BLOCK;
    if (Needed < Size)
        return NULL;

    for (;;)
    {
        for (Entry = BlpHeapFreeList.Flink; Entry != &BlpHeapFreeList; Entry = Entry->Flink)
        {
            Free = CONTAINING_RECORD(Entry, BL_HEAP_FREE_BLOCK, Links);
            Block = &Free->Header;
            BlockSize = BlpHeapBlockSize(Block);
            if (BlockSize < Needed)
                continue;

            RemoveEntryList(&Free->Links);

            /* Split when the rest can hold a free block of its own */
            if (BlockSize - Needed >= BL_HEAP_MIN_BLOCK + BL_HEAP_GRANULARITY)
            {
                Rest = (PBL_HEAP_BLOCK)((PUCHAR)Block + Needed);
                Rest->Size = BlockSize - Needed;
                Rest->PreviousSize = Needed;

                Next = BlpHeapNextBlock(Rest);
                Next->PreviousSize = Rest->Size;

                Block->Size = Needed;
                BlpHeapInsertFree(Rest);
            }

            Block->Size |= BL_HEAP_BUSY;
            RtlZeroMemory(Block + 1, BlpHeapBlockSize(Block) - sizeof(BL_HEAP_BLOCK));
            return Block + 1;
        }

        if (Grown || !BlpHeapGrow(Needed))
        {
            ERR("Out of heap memory (%Iu bytes)\n", Size);
            return NULL;
        }
        Grown = TRUE;
    }
}

VOID
BlMmFreeHeap(
    _In_opt_ PVOID Buffer)
{
    PBL_HEAP_BLOCK Block, Next, Previous;

    if (!Buffer)
        return;

    Block = (PBL_HEAP_BLOCK)Buffer - 1;
    if (!(Block->Size & BL_HEAP_BUSY))
    {
        ERR("Double free of heap block %p\n", Buffer);
        return;
    }
    Block->Size &= ~(SIZE_T)BL_HEAP_BUSY;

    /* Merge with the following block */
    Next = BlpHeapNextBlock(Block);
    if (!(Next->Size & BL_HEAP_BUSY))
    {
        RemoveEntryList(&((PBL_HEAP_FREE_BLOCK)Next)->Links);
        Block->Size += Next->Size;
    }

    /* And with the preceding one */
    if (Block->PreviousSize)
    {
        Previous = (PBL_HEAP_BLOCK)((PUCHAR)Block - Block->PreviousSize);
        if (!(Previous->Size & BL_HEAP_BUSY))
        {
            RemoveEntryList(&((PBL_HEAP_FREE_BLOCK)Previous)->Links);
            Previous->Size += Block->Size;
            Block = Previous;
        }
    }

    Next = BlpHeapNextBlock(Block);
    Next->PreviousSize = Block->Size;
    BlpHeapInsertFree(Block);
}

/* EOF */
