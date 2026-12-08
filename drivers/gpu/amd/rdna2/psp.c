/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     PSP 13.0.x: TMR and the microcode of GFX and SDMA
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"

/*
 * On the APU the secure OS of the PSP is already running (the BIOS started
 * it). What amdgpu does from there (psp_hw_start, psp_load_non_psp_fw) for
 * an MP0 with RLC autoload and no boot time TMR:
 *
 *   1. the KM ring: its address in C2PMSG_69/70/71, "create" in C2PMSG_64
 *   2. LOAD_TOC: the PSP parses the TOC and says how big the TMR has to be
 *   3. SETUP_TMR: the region it loads the microcode into
 *   4. LOAD_IP_FW for SDMA0, CE, PFP, ME, MEC, the RLC lists and RLC_G
 *   5. AUTOLOAD_RLC: the RLC brings up the GFX microcode, SDMA's included
 *
 * Everything the PSP reads is in the carve-out, at its MC address.
 */

#define PSP_SUBMIT_TIMEOUT_MS       2000
#define PSP_AUTOLOAD_TIMEOUT_US     1000000

#define MP0(A, r)                   ((A)->Ip[Rdna2IpMp0].Base[r##_BASE_IDX] + (r))

typedef struct _RDNA2_UCODE
{
    PCSTR Name;
    ULONG Type;
    PUCHAR Data;
    ULONG Size;
} RDNA2_UCODE;

/* COMMANDS *******************************************************************/

static
NTSTATUS
Rdna2PspSubmit(
    _In_ PRDNA2_ADAPTER Adapter,
    _Inout_ PSP_GFX_CMD_RESP *Command)
{
    PRDNA2_PSP Psp = &Adapter->Psp;
    PSP_GFX_RB_FRAME *Frame;
    PSP_GFX_CMD_RESP *Cmd = (PSP_GFX_CMD_RESP *)Psp->Cmd.Cpu;
    volatile ULONG *Fence = (volatile ULONG *)Psp->Fence.Cpu;
    ULONG RingDwords = PSP_RING_SIZE / 4;
    ULONG FrameDwords = sizeof(PSP_GFX_RB_FRAME) / 4;
    ULONG Wptr, Index, Waited;

    RtlZeroMemory(Cmd, PSP_CMD_BUFFER_SIZE);
    RtlCopyMemory(Cmd, Command, sizeof(*Cmd));

    Index = ++Psp->FenceValue;

    Wptr = Rdna2Read(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_67));
    Frame = (PSP_GFX_RB_FRAME *)Psp->Ring.Cpu + ((Wptr % RingDwords) / FrameDwords);

    RtlZeroMemory(Frame, sizeof(*Frame));
    Frame->CmdBufAddrLo = (ULONG)Psp->Cmd.Mc;
    Frame->CmdBufAddrHi = (ULONG)(Psp->Cmd.Mc >> 32);
    Frame->FenceAddrLo = (ULONG)Psp->Fence.Mc;
    Frame->FenceAddrHi = (ULONG)(Psp->Fence.Mc >> 32);
    Frame->FenceValue = Index;
    KeMemoryBarrier();

    Wptr = (Wptr + FrameDwords) % RingDwords;
    Rdna2Write(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_67), Wptr);

    for (Waited = 0; *Fence != Index; Waited++)
    {
        if (Waited >= PSP_SUBMIT_TIMEOUT_MS)
        {
            Rdna2Log("rdna2: PSP command 0x%lx timed out (fence %lu, want %lu, C2PMSG_64 0x%08lx)\n",
                     Command->CmdId, *Fence, Index, Rdna2Read(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_64)));
            return STATUS_IO_TIMEOUT;
        }
        Rdna2SleepMs(1);
    }

    KeMemoryBarrier();
    RtlCopyMemory(&Command->Resp, &Cmd->Resp, sizeof(Command->Resp));
    return STATUS_SUCCESS;
}

static
NTSTATUS
Rdna2PspRingCreate(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_PSP Psp = &Adapter->Psp;
    ULONG Reg = MP0(Adapter, regMP0_SMN_C2PMSG_64);

    Rdna2Log("rdna2: PSP sOS %s (C2PMSG_81 0x%08lx), C2PMSG_64 0x%08lx\n",
             Rdna2Read(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_81)) ? "alive" : "NOT RUNNING",
             Rdna2Read(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_81)), Rdna2Read(Adapter, Reg));

    if (!Rdna2WaitReg(Adapter, Reg, 0x80000000, 0x80000000, 1000000))
    {
        /* A ring left from an earlier start of the driver */
        Rdna2Log("rdna2: PSP not ready for a ring, destroying the old one\n");
        Rdna2Write(Adapter, Reg, GFX_CTRL_CMD_ID_DESTROY_RINGS);
        Rdna2SleepMs(20);
        if (!Rdna2WaitReg(Adapter, Reg, 0x80000000, 0x80000000, 1000000))
            return STATUS_DEVICE_NOT_READY;
    }

    Rdna2Write(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_69), (ULONG)Psp->Ring.Mc);
    Rdna2Write(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_70), (ULONG)(Psp->Ring.Mc >> 32));
    Rdna2Write(Adapter, MP0(Adapter, regMP0_SMN_C2PMSG_71), PSP_RING_SIZE);
    Rdna2Write(Adapter, Reg, PSP_RING_TYPE_KM << 16);
    Rdna2SleepMs(20);

    if (!Rdna2WaitReg(Adapter, Reg, 0x8000FFFF, 0x80000000, 1000000))
    {
        Rdna2Log("rdna2: PSP refused the KM ring (C2PMSG_64 0x%08lx)\n", Rdna2Read(Adapter, Reg));
        return STATUS_DEVICE_NOT_READY;
    }

    Psp->RingUp = TRUE;
    return STATUS_SUCCESS;
}

static
NTSTATUS
Rdna2PspSetupTmr(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ const RDNA2_FIRMWARE *Toc)
{
    const FW_COMMON_HEADER *Hdr = (const FW_COMMON_HEADER *)Toc->Data;
    PRDNA2_PSP Psp = &Adapter->Psp;
    PSP_GFX_CMD_RESP Cmd;
    ULONGLONG Pa;
    NTSTATUS Status;

    if (Toc->Size < sizeof(*Hdr) || Hdr->UcodeArrayOffsetBytes + Hdr->UcodeSizeBytes > Toc->Size ||
        Hdr->UcodeSizeBytes > PSP_FW_PRI_SIZE)
    {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    RtlCopyMemory(Psp->FwPri.Cpu, Toc->Data + Hdr->UcodeArrayOffsetBytes, Hdr->UcodeSizeBytes);

    RtlZeroMemory(&Cmd, sizeof(Cmd));
    Cmd.CmdId = GFX_CMD_ID_LOAD_TOC;
    Cmd.Cmd.LoadToc.TocPhyAddrLo = (ULONG)Psp->FwPri.Mc;
    Cmd.Cmd.LoadToc.TocPhyAddrHi = (ULONG)(Psp->FwPri.Mc >> 32);
    Cmd.Cmd.LoadToc.TocSize = Hdr->UcodeSizeBytes;

    Status = Rdna2PspSubmit(Adapter, &Cmd);
    if (!NT_SUCCESS(Status))
        return Status;

    Psp->TmrSize = Cmd.Resp.TmrSize;
    Rdna2Log("rdna2: PSP LOAD_TOC status 0x%lx, TMR of %lu KB\n", Cmd.Resp.Status, Psp->TmrSize >> 10);
    if (Cmd.Resp.Status || !Psp->TmrSize || Psp->TmrSize > 32 * 1024 * 1024)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    Status = Rdna2VramAllocate(Adapter, Psp->TmrSize, PSP_TMR_ALIGNMENT, &Psp->Tmr);
    if (!NT_SUCCESS(Status))
        return Status;

    Pa = Rdna2VramPhys(Adapter, Psp->Tmr.Offset);

    RtlZeroMemory(&Cmd, sizeof(Cmd));
    Cmd.CmdId = GFX_CMD_ID_SETUP_TMR;
    Cmd.Cmd.SetupTmr.BufPhyAddrLo = (ULONG)Psp->Tmr.Mc;
    Cmd.Cmd.SetupTmr.BufPhyAddrHi = (ULONG)(Psp->Tmr.Mc >> 32);
    Cmd.Cmd.SetupTmr.BufSize = Psp->Tmr.Size;
    Cmd.Cmd.SetupTmr.Flags = 2;
    Cmd.Cmd.SetupTmr.SystemPhyAddrLo = (ULONG)Pa;
    Cmd.Cmd.SetupTmr.SystemPhyAddrHi = (ULONG)(Pa >> 32);

    Status = Rdna2PspSubmit(Adapter, &Cmd);
    if (!NT_SUCCESS(Status))
        return Status;

    Rdna2Log("rdna2: PSP SETUP_TMR at MC 0x%I64x (physical 0x%I64x): status 0x%lx\n",
             Psp->Tmr.Mc, Pa, Cmd.Resp.Status);
    return Cmd.Resp.Status ? STATUS_DEVICE_PROTOCOL_ERROR : STATUS_SUCCESS;
}

static
NTSTATUS
Rdna2PspLoadIpFw(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ const RDNA2_UCODE *Ucode,
    _In_ ULONGLONG Mc)
{
    PSP_GFX_CMD_RESP Cmd;
    NTSTATUS Status;

    RtlZeroMemory(&Cmd, sizeof(Cmd));
    Cmd.CmdId = GFX_CMD_ID_LOAD_IP_FW;
    Cmd.Cmd.LoadIpFw.FwPhyAddrLo = (ULONG)Mc;
    Cmd.Cmd.LoadIpFw.FwPhyAddrHi = (ULONG)(Mc >> 32);
    Cmd.Cmd.LoadIpFw.FwSize = Ucode->Size;
    Cmd.Cmd.LoadIpFw.FwType = Ucode->Type;

    Status = Rdna2PspSubmit(Adapter, &Cmd);
    if (!NT_SUCCESS(Status))
        return Status;

    Rdna2Log("rdna2: PSP LOAD_IP_FW %-12s type %2lu, %6lu bytes: status 0x%lx\n",
             Ucode->Name, Ucode->Type, Ucode->Size, Cmd.Resp.Status);

    /* Like amdgpu: a status here is only a warning */
    if (!Cmd.Resp.Status)
        Adapter->Psp.Loaded++;
    return STATUS_SUCCESS;
}

/* MICROCODE ******************************************************************/

static
BOOLEAN
Rdna2Payload(
    _In_ const RDNA2_FIRMWARE *Fw,
    _In_ ULONG Offset,
    _In_ ULONG Size,
    _In_ PCSTR Name,
    _In_ ULONG Type,
    _Out_ RDNA2_UCODE *Ucode)
{
    if (!Size || Offset > Fw->Size || Size > Fw->Size - Offset)
    {
        Rdna2Log("rdna2: %s: payload %lu+%lu outside the %lu byte file\n", Name, Offset, Size, Fw->Size);
        return FALSE;
    }

    Ucode->Name = Name;
    Ucode->Type = Type;
    Ucode->Data = Fw->Data + Offset;
    Ucode->Size = Size;
    return TRUE;
}

static
BOOLEAN
Rdna2CommonPayload(
    _In_ const RDNA2_FIRMWARE *Fw,
    _In_ PCSTR Name,
    _In_ ULONG Type,
    _Out_ RDNA2_UCODE *Ucode)
{
    const FW_COMMON_HEADER *Hdr = (const FW_COMMON_HEADER *)Fw->Data;

    if (Fw->Size < sizeof(*Hdr))
        return FALSE;
    return Rdna2Payload(Fw, Hdr->UcodeArrayOffsetBytes, Hdr->UcodeSizeBytes, Name, Type, Ucode);
}

static
VOID
Rdna2FirmwareName(
    _Out_writes_(Chars) PWCHAR Buffer,
    _In_ SIZE_T Chars,
    _In_ PCWSTR Prefix,
    _In_ const RDNA2_IP *Ip,
    _In_ PCWSTR Suffix)
{
    RtlStringCchPrintfW(Buffer, Chars, L"%s_%u_%u_%u%s.bin", Prefix, Ip->Major, Ip->Minor, Ip->Revision, Suffix);
}

enum
{
    FwSdma = 0,
    FwCe,
    FwPfp,
    FwMe,
    FwMec,
    FwRlc,
    FwToc,
    FwCount
};

NTSTATUS
Rdna2PspLoadFirmware(
    _In_ PRDNA2_ADAPTER Adapter)
{
    static const PCWSTR GcSuffix[] = { L"_ce", L"_pfp", L"_me", L"_mec", L"_rlc" };
    RDNA2_FIRMWARE Fw[FwCount];
    RDNA2_UCODE Ucode[12];
    PRDNA2_PSP Psp = &Adapter->Psp;
    ULONG Count = 0, Total = 0, Offset, i;
    WCHAR Name[48];
    NTSTATUS Status;

    PAGED_CODE();

    RtlZeroMemory(Fw, sizeof(Fw));

    /* The files are named after the IP versions, as amdgpu does */
    Rdna2FirmwareName(Name, RTL_NUMBER_OF(Name), L"sdma", &Adapter->Ip[Rdna2IpSdma0], L"");
    Status = Rdna2LoadFirmware(Name, &Fw[FwSdma]);
    for (i = 0; NT_SUCCESS(Status) && i < RTL_NUMBER_OF(GcSuffix); i++)
    {
        Rdna2FirmwareName(Name, RTL_NUMBER_OF(Name), L"gc", &Adapter->Ip[Rdna2IpGc], GcSuffix[i]);
        Status = Rdna2LoadFirmware(Name, &Fw[FwCe + i]);
    }
    if (NT_SUCCESS(Status))
    {
        Rdna2FirmwareName(Name, RTL_NUMBER_OF(Name), L"psp", &Adapter->Ip[Rdna2IpMp0], L"_toc");
        Status = Rdna2LoadFirmware(Name, &Fw[FwToc]);
    }
    if (!NT_SUCCESS(Status))
        goto Exit;

    /* In the order of AMDGPU_UCODE_ID */
    if (!Rdna2CommonPayload(&Fw[FwSdma], "SDMA0", GFX_FW_TYPE_SDMA0, &Ucode[Count++]) ||
        !Rdna2CommonPayload(&Fw[FwCe], "CP_CE", GFX_FW_TYPE_CP_CE, &Ucode[Count++]) ||
        !Rdna2CommonPayload(&Fw[FwPfp], "CP_PFP", GFX_FW_TYPE_CP_PFP, &Ucode[Count++]) ||
        !Rdna2CommonPayload(&Fw[FwMe], "CP_ME", GFX_FW_TYPE_CP_ME, &Ucode[Count++]))
    {
        Status = STATUS_INVALID_IMAGE_FORMAT;
        goto Exit;
    }

    {
        const FW_GFX_HEADER_V1 *Mec = (const FW_GFX_HEADER_V1 *)Fw[FwMec].Data;

        /* Without the jump table: autoload does not want it */
        if (Fw[FwMec].Size < sizeof(*Mec) || Mec->JtSize * 4 >= Mec->Header.UcodeSizeBytes ||
            !Rdna2Payload(&Fw[FwMec], Mec->Header.UcodeArrayOffsetBytes,
                          Mec->Header.UcodeSizeBytes - Mec->JtSize * 4, "CP_MEC1", GFX_FW_TYPE_CP_MEC,
                          &Ucode[Count++]))
        {
            Status = STATUS_INVALID_IMAGE_FORMAT;
            goto Exit;
        }
    }

    {
        const FW_RLC_HEADER_V2_2 *Rlc = (const FW_RLC_HEADER_V2_2 *)Fw[FwRlc].Data;
        USHORT Minor;

        if (Fw[FwRlc].Size < FW_RLC_V2_1_SIZE || Rlc->Header.HeaderVersionMajor != 2)
        {
            Rdna2Log("rdna2: RLC firmware header v%u.%u is not one this driver knows\n",
                     Rlc->Header.HeaderVersionMajor, Rlc->Header.HeaderVersionMinor);
            Status = STATUS_INVALID_IMAGE_FORMAT;
            goto Exit;
        }

        Minor = Rlc->Header.HeaderVersionMinor;
        if (Minor >= 1)
        {
            if (Rlc->SrlCntlSizeBytes &&
                !Rdna2Payload(&Fw[FwRlc], Rlc->SrlCntlOffsetBytes, Rlc->SrlCntlSizeBytes, "RLC_SRL_CNTL",
                              GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL, &Ucode[Count++]))
                Count--;
            if (Rlc->SrlGpmSizeBytes &&
                !Rdna2Payload(&Fw[FwRlc], Rlc->SrlGpmOffsetBytes, Rlc->SrlGpmSizeBytes, "RLC_SRL_GPM",
                              GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM, &Ucode[Count++]))
                Count--;
            if (Rlc->SrlSrmSizeBytes &&
                !Rdna2Payload(&Fw[FwRlc], Rlc->SrlSrmOffsetBytes, Rlc->SrlSrmSizeBytes, "RLC_SRL_SRM",
                              GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_MEM, &Ucode[Count++]))
                Count--;
        }
        if (Minor >= 2 && Fw[FwRlc].Size >= sizeof(FW_RLC_HEADER_V2_2))
        {
            if (Rlc->IramSizeBytes &&
                !Rdna2Payload(&Fw[FwRlc], Rlc->IramOffsetBytes, Rlc->IramSizeBytes, "RLC_IRAM",
                              GFX_FW_TYPE_RLC_IRAM, &Ucode[Count++]))
                Count--;
            if (Rlc->DramSizeBytes &&
                !Rdna2Payload(&Fw[FwRlc], Rlc->DramOffsetBytes, Rlc->DramSizeBytes, "RLC_DRAM",
                              GFX_FW_TYPE_RLC_DRAM_BOOT, &Ucode[Count++]))
                Count--;
        }
        if (Minor >= 3)
            Rdna2Log("rdna2: RLC header v2.%u: the RLC_P/V parts are not loaded\n", Minor);

        /* Last: it starts the autoload */
        if (!Rdna2CommonPayload(&Fw[FwRlc], "RLC_G", GFX_FW_TYPE_RLC_G, &Ucode[Count++]))
        {
            Status = STATUS_INVALID_IMAGE_FORMAT;
            goto Exit;
        }
    }

    for (i = 0; i < Count; i++)
        Total += ROUND_TO_PAGES(Ucode[i].Size);

    Status = Rdna2VramAllocate(Adapter, PSP_RING_SIZE, PAGE_SIZE, &Psp->Ring);
    if (NT_SUCCESS(Status))
        Status = Rdna2VramAllocate(Adapter, PSP_CMD_BUFFER_SIZE, PAGE_SIZE, &Psp->Cmd);
    if (NT_SUCCESS(Status))
        Status = Rdna2VramAllocate(Adapter, PSP_FENCE_BUFFER_SIZE, PAGE_SIZE, &Psp->Fence);
    if (NT_SUCCESS(Status))
        Status = Rdna2VramAllocate(Adapter, PSP_FW_PRI_SIZE, PSP_FW_PRI_SIZE, &Psp->FwPri);
    if (NT_SUCCESS(Status))
        Status = Rdna2VramAllocate(Adapter, Total, PAGE_SIZE, &Psp->FwBuf);
    if (!NT_SUCCESS(Status))
        goto Exit;

    Status = Rdna2PspRingCreate(Adapter);
    if (!NT_SUCCESS(Status))
        goto Exit;

    Status = Rdna2PspSetupTmr(Adapter, &Fw[FwToc]);
    if (!NT_SUCCESS(Status))
        goto Exit;

    for (i = 0, Offset = 0; i < Count; i++)
    {
        RtlCopyMemory(Psp->FwBuf.Cpu + Offset, Ucode[i].Data, Ucode[i].Size);
        KeMemoryBarrier();

        Status = Rdna2PspLoadIpFw(Adapter, &Ucode[i], Psp->FwBuf.Mc + Offset);
        if (!NT_SUCCESS(Status))
            goto Exit;

        Offset += ROUND_TO_PAGES(Ucode[i].Size);
    }

    {
        PSP_GFX_CMD_RESP Cmd;

        RtlZeroMemory(&Cmd, sizeof(Cmd));
        Cmd.CmdId = GFX_CMD_ID_AUTOLOAD_RLC;
        Status = Rdna2PspSubmit(Adapter, &Cmd);
        if (!NT_SUCCESS(Status))
            goto Exit;
        Rdna2Log("rdna2: PSP AUTOLOAD_RLC status 0x%lx\n", Cmd.Resp.Status);
    }

    /* gfx_v10_0_wait_for_rlc_autoload_complete */
    for (i = 0; i < PSP_AUTOLOAD_TIMEOUT_US / 1000; i++)
    {
        ULONG CpStat = RREG(Adapter, Gc, mmCP_STAT);
        ULONG Boot = RREG(Adapter, Gc, mmRLC_RLCS_BOOTLOAD_STATUS);

        if (CpStat == 0 && FGET(Boot, RLC_RLCS_BOOTLOAD_STATUS, BOOTLOAD_COMPLETE))
            break;
        Rdna2SleepMs(1);
    }

    if (i >= PSP_AUTOLOAD_TIMEOUT_US / 1000)
    {
        Rdna2Log("rdna2: RLC autoload did not complete: CP_STAT 0x%08lx, BOOTLOAD_STATUS 0x%08lx\n",
                 RREG(Adapter, Gc, mmCP_STAT), RREG(Adapter, Gc, mmRLC_RLCS_BOOTLOAD_STATUS));
        Status = STATUS_IO_TIMEOUT;
        goto Exit;
    }

    Rdna2Log("rdna2: RLC autoload complete after %lu ms: %lu of %lu microcodes in, RLC_STAT 0x%08lx, SDMA ucode 0x%08lx\n",
             i, Psp->Loaded, Count, RREG(Adapter, Gc, mmRLC_STAT), RREG(Adapter, Gc, mmSDMA0_UCODE_ADDR));
    Psp->Ready = TRUE;
    Status = STATUS_SUCCESS;

Exit:
    for (i = 0; i < FwCount; i++)
        Rdna2FreeFirmware(&Fw[i]);
    return Status;
}
