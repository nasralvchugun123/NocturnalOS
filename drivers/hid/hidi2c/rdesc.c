/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Minimal HID report descriptor parser
 * COPYRIGHT:   Copyright 2026 
 */

#include "hidi2c.h"

#define NDEBUG
#include <debug.h>

#define RDESC_MAX_FIELDS    1024
#define RDESC_MAX_USAGES    32
#define RDESC_MAX_DEPTH     16

typedef struct _RDESC_GLOBALS
{
    USHORT UsagePage;
    LONG LogicalMin, LogicalMax;
    ULONG ReportSize, ReportCount;
    UCHAR ReportId;
} RDESC_GLOBALS;

static
BOOLEAN
RdescAddField(PRDESC_INFO Info, PRDESC_FIELD Field)
{
    if (Info->FieldCount >= RDESC_MAX_FIELDS)
        return FALSE;
    Info->Fields[Info->FieldCount++] = *Field;
    return TRUE;
}

NTSTATUS
RdescParse(
    _In_reads_bytes_(Length) const UCHAR *Desc,
    _In_ ULONG Length,
    _Out_ PRDESC_INFO Info)
{
    RDESC_GLOBALS G, Stack[4];
    ULONG StackDepth = 0;
    ULONG Usages[RDESC_MAX_USAGES], UsageCount = 0;
    ULONG UsageMin = 0, UsageMax = 0;
    BOOLEAN HaveRange = FALSE;
    USHORT CollStack[RDESC_MAX_DEPTH];
    ULONG Depth = 0;
    ULONG Pos = 0;

    RtlZeroMemory(Info, sizeof(*Info));
    RtlZeroMemory(&G, sizeof(G));

    Info->Fields = ExAllocatePoolWithTag(NonPagedPool, RDESC_MAX_FIELDS * sizeof(RDESC_FIELD), HIDI2C_TAG);
    if (!Info->Fields)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* collection 0 stands for "top level" */
    Info->CollectionCount = 1;
    CollStack[0] = 0;

    while (Pos < Length)
    {
        UCHAR Prefix = Desc[Pos];
        ULONG Size, Type, Tag, Data = 0;
        LONG Signed;

        if (Prefix == 0xFE)
        {
            if (Pos + 2 >= Length)
                break;
            Pos += 3 + Desc[Pos + 1];
            continue;
        }

        Size = Prefix & 3;
        if (Size == 3)
            Size = 4;
        Type = (Prefix >> 2) & 3;
        Tag = Prefix >> 4;

        if (Pos + 1 + Size > Length)
            break;

        if (Size >= 1) Data = Desc[Pos + 1];
        if (Size >= 2) Data |= (ULONG)Desc[Pos + 2] << 8;
        if (Size == 4) Data |= ((ULONG)Desc[Pos + 3] << 16) | ((ULONG)Desc[Pos + 4] << 24);

        if (Size == 1) Signed = (CHAR)Data;
        else if (Size == 2) Signed = (SHORT)Data;
        else Signed = (LONG)Data;

        Pos += 1 + Size;

        if (Type == 1)          /* global */
        {
            switch (Tag)
            {
                case 0: G.UsagePage = (USHORT)Data; break;
                case 1: G.LogicalMin = Signed; break;
                case 2: G.LogicalMax = (G.LogicalMin < 0) ? Signed : (LONG)Data; break;
                case 7: G.ReportSize = Data; break;
                case 8: G.ReportId = (UCHAR)Data; Info->UsesReportIds = TRUE; break;
                case 9: G.ReportCount = Data; break;
                case 10: if (StackDepth < RTL_NUMBER_OF(Stack)) Stack[StackDepth++] = G; break;
                case 11: if (StackDepth) G = Stack[--StackDepth]; break;
            }
        }
        else if (Type == 2)     /* local */
        {
            if (Size < 4 && Tag <= 2)
                Data |= (ULONG)G.UsagePage << 16;

            switch (Tag)
            {
                case 0: if (UsageCount < RDESC_MAX_USAGES) Usages[UsageCount++] = Data; break;
                case 1: UsageMin = Data; HaveRange = TRUE; break;
                case 2: UsageMax = Data; HaveRange = TRUE; break;
            }
        }
        else if (Type == 0)     /* main */
        {
            if (Tag == 0xA)     /* collection */
            {
                ULONG Usage = UsageCount ? Usages[0] : (HaveRange ? UsageMin : 0);

                if (Info->CollectionCount < RTL_NUMBER_OF(Info->CollectionUsage) && Depth + 1 < RDESC_MAX_DEPTH)
                {
                    ULONG Index = Info->CollectionCount++;

                    Info->CollectionUsage[Index] = (USHORT)Usage;
                    Info->CollectionPage[Index] = (USHORT)(Usage >> 16);
                    Info->CollectionParent[Index] = CollStack[Depth];
                    CollStack[++Depth] = (USHORT)Index;
                }
            }
            else if (Tag == 0xC)
            {
                if (Depth)
                    Depth--;
            }
            else if (Tag == 8 || Tag == 9 || Tag == 0xB)
            {
                UCHAR Kind = (Tag == 8) ? RDESC_INPUT : (Tag == 9) ? RDESC_OUTPUT : RDESC_FEATURE;
                PUSHORT Bits = &Info->ReportBits[Kind][G.ReportId];
                BOOLEAN Constant = Data & 1, Variable = !!(Data & 2);
                RDESC_FIELD Field;
                ULONG i;

                RtlZeroMemory(&Field, sizeof(Field));
                Field.Kind = Kind;
                Field.ReportId = G.ReportId;
                Field.Collection = CollStack[Depth];
                Field.LogicalMin = G.LogicalMin;
                Field.LogicalMax = G.LogicalMax;
                Field.Variable = Variable;

                if (Constant || G.ReportSize > 32)
                {
                    *Bits += (USHORT)(G.ReportSize * G.ReportCount);
                }
                else if (Variable)
                {
                    for (i = 0; i < G.ReportCount; i++)
                    {
                        ULONG Usage;

                        if (HaveRange && UsageMin + i <= UsageMax)
                            Usage = UsageMin + i;
                        else if (UsageCount)
                            Usage = Usages[min(i, UsageCount - 1)];
                        else
                            Usage = 0;

                        Field.UsagePage = (USHORT)(Usage >> 16);
                        Field.Usage = (USHORT)Usage;
                        Field.BitOffset = *Bits;
                        Field.BitSize = (UCHAR)G.ReportSize;
                        *Bits += (USHORT)G.ReportSize;
                        RdescAddField(Info, &Field);
                    }
                }
                else
                {
                    ULONG Usage = UsageCount ? Usages[0] : (HaveRange ? UsageMin : 0);

                    Field.UsagePage = (USHORT)(Usage >> 16);
                    Field.Usage = (USHORT)Usage;
                    Field.BitOffset = *Bits;
                    Field.BitSize = (UCHAR)min(G.ReportSize * G.ReportCount, 32);
                    *Bits += (USHORT)(G.ReportSize * G.ReportCount);
                    RdescAddField(Info, &Field);
                }
            }

            UsageCount = 0;
            HaveRange = FALSE;
            UsageMin = UsageMax = 0;
        }
    }

    return STATUS_SUCCESS;
}

VOID
RdescFree(_Inout_ PRDESC_INFO Info)
{
    if (Info->Fields)
        ExFreePoolWithTag(Info->Fields, HIDI2C_TAG);
    Info->Fields = NULL;
    Info->FieldCount = 0;
}

PRDESC_FIELD
RdescFind(
    _In_ PRDESC_INFO Info,
    _In_ UCHAR Kind,
    _In_ USHORT Page,
    _In_ USHORT Usage,
    _In_ ULONG Start)
{
    ULONG i;

    for (i = Start; i < Info->FieldCount; i++)
    {
        PRDESC_FIELD Field = &Info->Fields[i];

        if (Field->Kind == Kind && Field->UsagePage == Page && Field->Usage == Usage)
            return Field;
    }
    return NULL;
}

BOOLEAN
RdescInCollection(
    _In_ PRDESC_INFO Info,
    _In_ PRDESC_FIELD Field,
    _In_ USHORT Page,
    _In_ USHORT Usage)
{
    ULONG Index = Field->Collection, Guard;

    for (Guard = 0; Index && Guard < RDESC_MAX_DEPTH; Guard++)
    {
        if (Info->CollectionPage[Index] == Page && Info->CollectionUsage[Index] == Usage)
            return TRUE;
        Index = Info->CollectionParent[Index];
    }
    return FALSE;
}

LONG
RdescGet(
    _In_ PRDESC_FIELD Field,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    ULONG Value = 0, i;

    if (!Field->BitSize || (ULONG)Field->BitOffset + Field->BitSize > Length * 8)
        return 0;

    for (i = 0; i < Field->BitSize; i++)
    {
        ULONG Bit = Field->BitOffset + i;

        if (Data[Bit >> 3] & (1 << (Bit & 7)))
            Value |= 1UL << i;
    }

    if (Field->LogicalMin < 0 && Field->BitSize < 32 && (Value & (1UL << (Field->BitSize - 1))))
        Value |= ~0UL << Field->BitSize;

    return (LONG)Value;
}

VOID
RdescSet(
    _In_ PRDESC_FIELD Field,
    _Inout_updates_bytes_(Length) PUCHAR Data,
    _In_ ULONG Length,
    _In_ LONG Value)
{
    ULONG i;

    if (!Field->BitSize || (ULONG)Field->BitOffset + Field->BitSize > Length * 8)
        return;

    for (i = 0; i < Field->BitSize; i++)
    {
        ULONG Bit = Field->BitOffset + i;

        if ((ULONG)Value & (1UL << i))
            Data[Bit >> 3] |= (UCHAR)(1 << (Bit & 7));
        else
            Data[Bit >> 3] &= (UCHAR)~(1 << (Bit & 7));
    }
}
