/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Register access and the IP discovery table
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"

/* Above BAR 5 the registers go through PCIE_INDEX2/DATA2 of NBIO */

ULONG
Rdna2Read(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Dword)
{
    KIRQL OldIrql;
    ULONG Value;

    if ((ULONGLONG)Dword * 4 < Adapter->MmioSize)
        return READ_REGISTER_ULONG((PULONG)(Adapter->Mmio + Dword * 4));

    KeAcquireSpinLock(&Adapter->IndirectLock, &OldIrql);
    WRITE_REGISTER_ULONG((PULONG)(Adapter->Mmio + RDNA2_PCIE_INDEX2 * 4), Dword * 4);
    (VOID)READ_REGISTER_ULONG((PULONG)(Adapter->Mmio + RDNA2_PCIE_INDEX2 * 4));
    Value = READ_REGISTER_ULONG((PULONG)(Adapter->Mmio + RDNA2_PCIE_DATA2 * 4));
    KeReleaseSpinLock(&Adapter->IndirectLock, OldIrql);
    return Value;
}

VOID
Rdna2Write(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Dword,
    _In_ ULONG Value)
{
    KIRQL OldIrql;

    if ((ULONGLONG)Dword * 4 < Adapter->MmioSize)
    {
        WRITE_REGISTER_ULONG((PULONG)(Adapter->Mmio + Dword * 4), Value);
        return;
    }

    KeAcquireSpinLock(&Adapter->IndirectLock, &OldIrql);
    WRITE_REGISTER_ULONG((PULONG)(Adapter->Mmio + RDNA2_PCIE_INDEX2 * 4), Dword * 4);
    (VOID)READ_REGISTER_ULONG((PULONG)(Adapter->Mmio + RDNA2_PCIE_INDEX2 * 4));
    WRITE_REGISTER_ULONG((PULONG)(Adapter->Mmio + RDNA2_PCIE_DATA2 * 4), Value);
    (VOID)READ_REGISTER_ULONG((PULONG)(Adapter->Mmio + RDNA2_PCIE_DATA2 * 4));
    KeReleaseSpinLock(&Adapter->IndirectLock, OldIrql);
}

BOOLEAN
Rdna2WaitReg(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Dword,
    _In_ ULONG Mask,
    _In_ ULONG Value,
    _In_ ULONG TimeoutUs)
{
    ULONG Waited = 0;

    for (;;)
    {
        if ((Rdna2Read(Adapter, Dword) & Mask) == Value)
            return TRUE;
        if (Waited >= TimeoutUs)
            return FALSE;

        if (KeGetCurrentIrql() < DISPATCH_LEVEL && Waited >= 1000)
        {
            Rdna2SleepMs(1);
            Waited += 1000;
        }
        else
        {
            KeStallExecutionProcessor(10);
            Waited += 10;
        }
    }
}

/* DISCOVERY ******************************************************************/

typedef struct _RDNA2_HWID_MAP
{
    USHORT HwId;
    RDNA2_IP_ID Ip;
    PCSTR Name;
} RDNA2_HWID_MAP;

/* soc15_hw_ip.h */
static const RDNA2_HWID_MAP Rdna2HwIds[] =
{
    {  11, Rdna2IpGc,     "GC"     },
    {  42, Rdna2IpSdma0,  "SDMA0"  },
    {  34, Rdna2IpMmhub,  "MMHUB"  },
    {  35, Rdna2IpAthub,  "ATHUB"  },
    { 108, Rdna2IpNbio,   "NBIO"   },
    { 255, Rdna2IpMp0,    "MP0"    },
    {   1, Rdna2IpMp1,    "MP1"    },
    { 271, Rdna2IpDcn,    "DCN"    },
    {  40, Rdna2IpOsssys, "OSSSYS" },
    {  41, Rdna2IpHdp,    "HDP"    },
    {   4, Rdna2IpSmuio,  "SMUIO"  },
    {  12, Rdna2IpVcn,    "VCN"    },
};

static
USHORT
Rdna2Checksum(
    _In_reads_bytes_(Size) const UCHAR *Data,
    _In_ ULONG Size)
{
    USHORT Sum = 0;
    ULONG i;

    for (i = 0; i < Size; i++)
        Sum += Data[i];
    return Sum;
}

/* The table sits 64 KB below the top of the carve-out; MM_INDEX reads it before anything is mapped */
static
NTSTATUS
Rdna2ReadDiscovery(
    _In_ PRDNA2_ADAPTER Adapter,
    _Out_writes_bytes_(DISCOVERY_TMR_SIZE) PUCHAR Binary)
{
    ULONGLONG Pos;
    ULONG i;

    /* The bootloader of the PSP says when the table is there */
    if (!Rdna2WaitReg(Adapter, RDNA2_MP0_C2PMSG_33, 0x80000000, 0x80000000, 1000000))
        Rdna2Log("rdna2: MP0 C2PMSG_33 never got ready (0x%08lx), reading anyway\n",
                 Rdna2Read(Adapter, RDNA2_MP0_C2PMSG_33));

    Adapter->VramSize = (ULONGLONG)Rdna2Read(Adapter, RDNA2_RCC_CONFIG_MEMSIZE) << 20;
    if (Adapter->VramSize < 64 * 1024 * 1024 || Adapter->VramSize > (64ULL << 30))
    {
        Rdna2Log("rdna2: carve-out of %I64u MB makes no sense\n", Adapter->VramSize >> 20);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Pos = Adapter->VramSize - DISCOVERY_TMR_OFFSET;
    for (i = 0; i < DISCOVERY_TMR_SIZE / 4; i++, Pos += 4)
    {
        ULONG Value;

        Rdna2Write(Adapter, RDNA2_MM_INDEX, (ULONG)Pos | 0x80000000);
        Rdna2Write(Adapter, RDNA2_MM_INDEX_HI, (ULONG)(Pos >> 31));
        Value = Rdna2Read(Adapter, RDNA2_MM_DATA);
        RtlCopyMemory(Binary + i * 4, &Value, 4);
    }

    return STATUS_SUCCESS;
}

static
const RDNA2_HWID_MAP *
Rdna2LookupHwId(
    _In_ USHORT HwId)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(Rdna2HwIds); i++)
    {
        if (Rdna2HwIds[i].HwId == HwId)
            return &Rdna2HwIds[i];
    }
    return NULL;
}

NTSTATUS
Rdna2Discover(
    _In_ PRDNA2_ADAPTER Adapter)
{
    const DISCOVERY_BINARY_HEADER *Bin;
    const DISCOVERY_IP_HEADER *IpHdr;
    const DISCOVERY_DIE_HEADER *Die;
    BOOLEAN Wide;
    ULONG Offset, i, j, k;
    PUCHAR Binary;
    NTSTATUS Status;
    USHORT Sum;

    Binary = ExAllocatePoolWithTag(NonPagedPool, DISCOVERY_TMR_SIZE, RDNA2_TAG);
    if (!Binary)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = Rdna2ReadDiscovery(Adapter, Binary);
    if (!NT_SUCCESS(Status))
        goto Exit;

    Bin = (const DISCOVERY_BINARY_HEADER *)Binary;
    if (Bin->Signature != DISCOVERY_BINARY_SIGNATURE)
    {
        Rdna2Log("rdna2: no IP discovery table at the top of the carve-out (signature 0x%08lx)\n",
                 Bin->Signature);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }

    Offset = FIELD_OFFSET(DISCOVERY_BINARY_HEADER, Size) + sizeof(USHORT);
    if (Bin->Size <= Offset || Bin->Size > DISCOVERY_TMR_SIZE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }

    Sum = Rdna2Checksum(Binary + Offset, Bin->Size - Offset);
    if (Sum != Bin->Checksum)
        Rdna2Log("rdna2: discovery checksum 0x%04x, expected 0x%04x, going on\n", Sum, Bin->Checksum);

    Offset = Bin->Table[DISCOVERY_TABLE_IP].Offset;
    if (!Offset || Offset + sizeof(DISCOVERY_IP_HEADER) > DISCOVERY_TMR_SIZE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }

    IpHdr = (const DISCOVERY_IP_HEADER *)(Binary + Offset);
    if (IpHdr->Signature != DISCOVERY_TABLE_SIGNATURE || !IpHdr->NumDies)
    {
        Rdna2Log("rdna2: bad IP table signature 0x%08lx\n", IpHdr->Signature);
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }

    Wide = (IpHdr->Version >= 4) && (IpHdr->Flags & 1);
    Rdna2Log("rdna2: IP discovery v%u.%u, table v%u, %u die(s), carve-out %I64u MB\n",
             Bin->VersionMajor, Bin->VersionMinor, IpHdr->Version, IpHdr->NumDies,
             Adapter->VramSize >> 20);

    /* An APU has one die */
    Offset = IpHdr->Die[0].DieOffset;
    if (Offset + sizeof(DISCOVERY_DIE_HEADER) > DISCOVERY_TMR_SIZE)
    {
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Exit;
    }

    Die = (const DISCOVERY_DIE_HEADER *)(Binary + Offset);
    Offset += sizeof(DISCOVERY_DIE_HEADER);

    for (i = 0; i < Die->NumIps; i++)
    {
        const DISCOVERY_IP *Ip;
        const RDNA2_HWID_MAP *Map;
        ULONG Size;

        if (Offset + sizeof(DISCOVERY_IP) > DISCOVERY_TMR_SIZE)
            break;

        Ip = (const DISCOVERY_IP *)(Binary + Offset);
        Size = sizeof(DISCOVERY_IP) + Ip->NumBaseAddress * (Wide ? 8 : 4);
        if (Offset + Size > DISCOVERY_TMR_SIZE)
            break;

        Map = Rdna2LookupHwId(Ip->HwId);
        if (Map && Ip->Instance == 0 && !Adapter->Ip[Map->Ip].Present)
        {
            PRDNA2_IP Out = &Adapter->Ip[Map->Ip];

            Out->Present = TRUE;
            Out->Major = Ip->Major;
            Out->Minor = Ip->Minor;
            Out->Revision = Ip->Revision & 0x3F;
            Out->BaseCount = min(Ip->NumBaseAddress, RDNA2_MAX_BASES);

            for (k = 0; k < Out->BaseCount; k++)
            {
                if (Wide)
                {
                    ULONGLONG Base;

                    RtlCopyMemory(&Base, (PUCHAR)(Ip + 1) + k * 8, 8);
                    Out->Base[k] = (ULONG)Base & 0x3FFFFFFF;
                }
                else
                {
                    RtlCopyMemory(&Out->Base[k], (PUCHAR)(Ip + 1) + k * 4, 4);
                }
            }

            Rdna2Log("rdna2:   %-6s %u.%u.%u  bases %08lx %08lx %08lx %08lx %08lx\n",
                     Map->Name, Out->Major, Out->Minor, Out->Revision,
                     Out->Base[0], Out->Base[1], Out->Base[2], Out->Base[3], Out->Base[4]);
        }

        Offset += Size;
    }

    /* What the rest of the driver cannot do without */
    for (j = 0; j < RTL_NUMBER_OF(Rdna2HwIds); j++)
    {
        RDNA2_IP_ID Id = Rdna2HwIds[j].Ip;

        if ((Id == Rdna2IpGc || Id == Rdna2IpMp0 || Id == Rdna2IpMp1 || Id == Rdna2IpDcn ||
             Id == Rdna2IpNbio) && !Adapter->Ip[Id].Present)
        {
            Rdna2Log("rdna2: the discovery table has no %s\n", Rdna2HwIds[j].Name);
            Status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Exit;
        }
    }

    /* SDMA 5.2 lives in GC: its registers are GC relative */
    if (!Adapter->Ip[Rdna2IpSdma0].Present)
        Adapter->Ip[Rdna2IpSdma0] = Adapter->Ip[Rdna2IpGc];
    if (Adapter->Ip[Rdna2IpSdma0].BaseCount == 0)
        RtlCopyMemory(Adapter->Ip[Rdna2IpSdma0].Base, Adapter->Ip[Rdna2IpGc].Base,
                      sizeof(Adapter->Ip[Rdna2IpGc].Base));

    if (Adapter->Ip[Rdna2IpGc].Major != 10 || Adapter->Ip[Rdna2IpGc].Minor != 3)
    {
        Rdna2Log("rdna2: GC %u.%u.%u is not RDNA2, hands off\n", Adapter->Ip[Rdna2IpGc].Major,
                 Adapter->Ip[Rdna2IpGc].Minor, Adapter->Ip[Rdna2IpGc].Revision);
        Status = STATUS_NOT_SUPPORTED;
        goto Exit;
    }

    Adapter->Discovered = TRUE;
    Status = STATUS_SUCCESS;

Exit:
    ExFreePoolWithTag(Binary, RDNA2_TAG);
    return Status;
}
