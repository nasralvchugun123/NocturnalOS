/*
 * PROJECT:   Registry manipulation library
 * LICENSE:   GPL - See COPYING in the top level directory
 * COPYRIGHT: Copyright 2005 Filip Navara <navaraf@reactos.org>
 *            Copyright 2005 Hartmut Birr
 *            Copyright 2001 - 2005 Eric Kohl
 */

#include "cmlib.h"

#if defined(CMLIB_HOST) || defined(_BLDR_)
#define HVP_BARRIER()
#else
#define HVP_BARRIER() KeMemoryBarrier()
#endif

PHBIN CMAPI
HvpAddBin(
    PHHIVE RegistryHive,
    ULONG Size,
    HSTORAGE_TYPE Storage)
{
    PHMAP_ENTRY BlockList;
    PHBIN Bin;
    ULONG BinSize;
    ULONG i;
    ULONG BitmapSize;
    ULONG BlockCount;
    ULONG OldBlockListSize;
    ULONG Capacity;
    PDUAL Dual;
    PHCELL Block;

    BinSize = ROUND_UP(Size + sizeof(HBIN), HBLOCK_SIZE);
    BlockCount = BinSize / HBLOCK_SIZE;

    Bin = RegistryHive->Allocate(BinSize, TRUE, TAG_CM);
    if (Bin == NULL)
        return NULL;
    RtlZeroMemory(Bin, BinSize);

    Bin->Signature = HV_HBIN_SIGNATURE;
    Bin->FileOffset = RegistryHive->Storage[Storage].Length *
                      HBLOCK_SIZE;
    Bin->Size = BinSize;

    /* Cell readers only hold the registry lock shared. They can be using the
       list right now, so a replaced one stays allocated until the hive unloads.
       Doubling keeps the number of those small. */
    OldBlockListSize = RegistryHive->Storage[Storage].Length;
    Dual = &RegistryHive->Storage[Storage];
    Capacity = (Dual->BlockListCapacity > OldBlockListSize) ? Dual->BlockListCapacity : OldBlockListSize;
    if (OldBlockListSize + BlockCount > Capacity)
    {
        Capacity = (Capacity * 2 > 32) ? Capacity * 2 : 32;
        if (Capacity < OldBlockListSize + BlockCount)
            Capacity = OldBlockListSize + BlockCount;

        BlockList = RegistryHive->Allocate(sizeof(HMAP_ENTRY) * Capacity, TRUE, TAG_CM);
        if (BlockList == NULL)
        {
            RegistryHive->Free(Bin, 0);
            return NULL;
        }

        if (OldBlockListSize > 0)
        {
            RtlCopyMemory(BlockList, Dual->BlockList,
                          OldBlockListSize * sizeof(HMAP_ENTRY));

            if (Dual->RetiredBlockListCount < sizeof(Dual->RetiredBlockLists) / sizeof(PVOID))
                Dual->RetiredBlockLists[Dual->RetiredBlockListCount++] = Dual->BlockList;
            else
                RegistryHive->Free(Dual->BlockList, 0);
        }

        Dual->BlockListCapacity = Capacity;
        HVP_BARRIER();
        Dual->BlockList = BlockList;
    }

    for (i = 0; i < BlockCount; i++)
    {
        Dual->BlockList[OldBlockListSize + i].BlockAddress = ((ULONG_PTR)Bin + (i * HBLOCK_SIZE));
        Dual->BlockList[OldBlockListSize + i].BinAddress = (ULONG_PTR)Bin;
    }

    HVP_BARRIER();
    Dual->Length += BlockCount;

    /* Initialize a free block in this heap. */
    Block = (PHCELL)(Bin + 1);
    Block->Size = (LONG)(BinSize - sizeof(HBIN));

    if (Storage == Stable)
    {
        /* Calculate bitmap size in bytes (always a multiple of 32 bits). */
        BitmapSize = ROUND_UP(RegistryHive->Storage[Stable].Length,
                              sizeof(ULONG) * 8) / 8;

        /* Grow bitmap if necessary. */
        if (BitmapSize > RegistryHive->DirtyVector.SizeOfBitMap / 8)
        {
            PULONG BitmapBuffer;

            BitmapBuffer = RegistryHive->Allocate(BitmapSize, TRUE, TAG_CM);
            RtlZeroMemory(BitmapBuffer, BitmapSize);
            if (RegistryHive->DirtyVector.SizeOfBitMap > 0)
            {
                ASSERT(RegistryHive->DirtyVector.Buffer);
                RtlCopyMemory(BitmapBuffer,
                              RegistryHive->DirtyVector.Buffer,
                              RegistryHive->DirtyVector.SizeOfBitMap / 8);
                RegistryHive->Free(RegistryHive->DirtyVector.Buffer, 0);
            }
            RtlInitializeBitMap(&RegistryHive->DirtyVector, BitmapBuffer,
                                BitmapSize * 8);
        }

        /* Mark new bin dirty. */
        RtlSetBits(&RegistryHive->DirtyVector,
                   Bin->FileOffset / HBLOCK_SIZE,
                   BlockCount);

        /* Update size in the base block */
        RegistryHive->BaseBlock->Length += BinSize;
    }

    return Bin;
}
