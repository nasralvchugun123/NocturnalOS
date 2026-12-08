/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Firmware headers, IP discovery, PSP and SDMA packet formats
 * COPYRIGHT:   Copyright 2018-2021 Advanced Micro Devices, Inc.
 *              Copyright 2026 Nasralvchugun
 *
 * Laid out as in Linux amdgpu: amdgpu_ucode.h, discovery.h, psp_gfx_if.h
 * and navi10_sdma_pkt_open.h.
 */

#pragma once

#include <pshpack1.h>

/* IP discovery (discovery.h) */

#define DISCOVERY_BINARY_SIGNATURE      0x28211407
#define DISCOVERY_TABLE_SIGNATURE       0x53445049
#define DISCOVERY_TMR_SIZE              (10 * 1024)
#define DISCOVERY_TMR_OFFSET            (64 * 1024)
#define DISCOVERY_TABLE_IP              0
#define DISCOVERY_TABLE_COUNT           6

typedef struct _DISCOVERY_TABLE_INFO
{
    USHORT Offset;
    USHORT Checksum;
    USHORT Size;
    USHORT Padding;
} DISCOVERY_TABLE_INFO;

typedef struct _DISCOVERY_BINARY_HEADER
{
    ULONG Signature;
    USHORT VersionMajor;
    USHORT VersionMinor;
    USHORT Checksum;
    USHORT Size;
    DISCOVERY_TABLE_INFO Table[DISCOVERY_TABLE_COUNT];
} DISCOVERY_BINARY_HEADER;

typedef struct _DISCOVERY_DIE_INFO
{
    USHORT DieId;
    USHORT DieOffset;
} DISCOVERY_DIE_INFO;

typedef struct _DISCOVERY_IP_HEADER
{
    ULONG Signature;
    USHORT Version;
    USHORT Size;
    ULONG Id;
    USHORT NumDies;
    DISCOVERY_DIE_INFO Die[16];
    UCHAR Flags;                    /* version 4: bit 0, 64 bit base addresses */
    UCHAR Reserved;
} DISCOVERY_IP_HEADER;

typedef struct _DISCOVERY_DIE_HEADER
{
    USHORT DieId;
    USHORT NumIps;
} DISCOVERY_DIE_HEADER;

typedef struct _DISCOVERY_IP
{
    USHORT HwId;
    UCHAR Instance;
    UCHAR NumBaseAddress;
    UCHAR Major;
    UCHAR Minor;
    UCHAR Revision;
    UCHAR SubRevision;              /* harvest in version 1 */
    /* ULONG or ULONGLONG BaseAddress[NumBaseAddress] */
} DISCOVERY_IP;

/* Firmware files (amdgpu_ucode.h) */

typedef struct _FW_COMMON_HEADER
{
    ULONG SizeBytes;
    ULONG HeaderSizeBytes;
    USHORT HeaderVersionMajor;
    USHORT HeaderVersionMinor;
    USHORT IpVersionMajor;
    USHORT IpVersionMinor;
    ULONG UcodeVersion;
    ULONG UcodeSizeBytes;
    ULONG UcodeArrayOffsetBytes;
    ULONG Crc32;
} FW_COMMON_HEADER;

typedef struct _FW_GFX_HEADER_V1
{
    FW_COMMON_HEADER Header;
    ULONG UcodeFeatureVersion;
    ULONG JtOffset;                 /* dwords */
    ULONG JtSize;                   /* dwords */
} FW_GFX_HEADER_V1;

typedef struct _FW_RLC_HEADER_V2_2
{
    FW_COMMON_HEADER Header;
    /* v2.0 */
    ULONG UcodeFeatureVersion;
    ULONG JtOffset;
    ULONG JtSize;
    ULONG SaveAndRestoreOffset;
    ULONG ClearStateDescriptorOffset;
    ULONG AvailScratchRamLocations;
    ULONG RegRestoreListSize;
    ULONG RegListFormatStart;
    ULONG RegListFormatSeparateStart;
    ULONG StartingOffsetsStart;
    ULONG RegListFormatSizeBytes;
    ULONG RegListFormatArrayOffsetBytes;
    ULONG RegListSizeBytes;
    ULONG RegListArrayOffsetBytes;
    ULONG RegListFormatSeparateSizeBytes;
    ULONG RegListFormatSeparateArrayOffsetBytes;
    ULONG RegListSeparateSizeBytes;
    ULONG RegListSeparateArrayOffsetBytes;
    /* v2.1 */
    ULONG RegListFormatDirectRegListLength;
    ULONG SrlCntlUcodeVer;
    ULONG SrlCntlFeatureVer;
    ULONG SrlCntlSizeBytes;
    ULONG SrlCntlOffsetBytes;
    ULONG SrlGpmUcodeVer;
    ULONG SrlGpmFeatureVer;
    ULONG SrlGpmSizeBytes;
    ULONG SrlGpmOffsetBytes;
    ULONG SrlSrmUcodeVer;
    ULONG SrlSrmFeatureVer;
    ULONG SrlSrmSizeBytes;
    ULONG SrlSrmOffsetBytes;
    /* v2.2 */
    ULONG IramSizeBytes;
    ULONG IramOffsetBytes;
    ULONG DramSizeBytes;
    ULONG DramOffsetBytes;
} FW_RLC_HEADER_V2_2;

#define FW_RLC_V2_1_SIZE    FIELD_OFFSET(FW_RLC_HEADER_V2_2, IramSizeBytes)

/* PSP (psp_gfx_if.h) */

#define GFX_CTRL_CMD_ID_DESTROY_RINGS   0x00030000
#define GFX_FLAG_RESPONSE               0x80000000
#define PSP_RING_TYPE_KM                2

#define GFX_CMD_ID_SETUP_TMR            0x00000005
#define GFX_CMD_ID_LOAD_IP_FW           0x00000006
#define GFX_CMD_ID_LOAD_TOC             0x00000020
#define GFX_CMD_ID_AUTOLOAD_RLC         0x00000021

#define GFX_FW_TYPE_CP_ME               1
#define GFX_FW_TYPE_CP_PFP              2
#define GFX_FW_TYPE_CP_CE               3
#define GFX_FW_TYPE_CP_MEC              4
#define GFX_FW_TYPE_RLC_G               8
#define GFX_FW_TYPE_SDMA0               9
#define GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM    20
#define GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_MEM    21
#define GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL   22
#define GFX_FW_TYPE_RLC_IRAM            26
#define GFX_FW_TYPE_RLC_DRAM_BOOT       48
#define GFX_FW_TYPE_DMUB                51

#define PSP_RING_SIZE                   0x1000
#define PSP_CMD_BUFFER_SIZE             0x1000
#define PSP_FENCE_BUFFER_SIZE           0x1000
#define PSP_FW_PRI_SIZE                 0x100000
#define PSP_TMR_ALIGNMENT               0x100000

typedef struct _PSP_GFX_CMD_LOAD_IP_FW
{
    ULONG FwPhyAddrLo;
    ULONG FwPhyAddrHi;
    ULONG FwSize;
    ULONG FwType;
} PSP_GFX_CMD_LOAD_IP_FW;

typedef struct _PSP_GFX_CMD_SETUP_TMR
{
    ULONG BufPhyAddrLo;
    ULONG BufPhyAddrHi;
    ULONG BufSize;
    ULONG Flags;                    /* bit 1: virtual and physical address given */
    ULONG SystemPhyAddrLo;
    ULONG SystemPhyAddrHi;
} PSP_GFX_CMD_SETUP_TMR;

typedef struct _PSP_GFX_CMD_LOAD_TOC
{
    ULONG TocPhyAddrLo;
    ULONG TocPhyAddrHi;
    ULONG TocSize;
} PSP_GFX_CMD_LOAD_TOC;

typedef struct _PSP_GFX_RESP
{
    ULONG Status;
    ULONG SessionId;
    ULONG FwAddrLo;
    ULONG FwAddrHi;
    ULONG TmrSize;
    ULONG Reserved[11];
    ULONG Uresp[8];
} PSP_GFX_RESP;

typedef struct _PSP_GFX_CMD_RESP
{
    ULONG BufSize;
    ULONG BufVersion;
    ULONG CmdId;
    ULONG RespBufAddrLo;
    ULONG RespBufAddrHi;
    ULONG RespOffset;
    ULONG RespBufSize;
    union
    {
        PSP_GFX_CMD_LOAD_IP_FW LoadIpFw;
        PSP_GFX_CMD_SETUP_TMR SetupTmr;
        PSP_GFX_CMD_LOAD_TOC LoadToc;
        UCHAR Raw[864 - 28];
    } Cmd;
    PSP_GFX_RESP Resp;
    UCHAR Reserved2[1024 - 864 - sizeof(PSP_GFX_RESP)];
} PSP_GFX_CMD_RESP;

typedef struct _PSP_GFX_RB_FRAME
{
    ULONG CmdBufAddrLo;
    ULONG CmdBufAddrHi;
    ULONG CmdBufSize;
    ULONG FenceAddrLo;
    ULONG FenceAddrHi;
    ULONG FenceValue;
    ULONG SidLo;
    ULONG SidHi;
    UCHAR Vmid;
    UCHAR FrameType;
    UCHAR Reserved1[2];
    ULONG Reserved2[7];
} PSP_GFX_RB_FRAME;

#include <poppack.h>

C_ASSERT(sizeof(DISCOVERY_BINARY_HEADER) == 60);
C_ASSERT(sizeof(DISCOVERY_IP) == 8);
C_ASSERT(sizeof(FW_COMMON_HEADER) == 32);
C_ASSERT(sizeof(PSP_GFX_CMD_RESP) == 1024);
C_ASSERT(FIELD_OFFSET(PSP_GFX_CMD_RESP, Resp) == 864);
C_ASSERT(sizeof(PSP_GFX_RB_FRAME) == 64);

/* SDMA 5.2 packets (navi10_sdma_pkt_open.h) */

#define SDMA_OP_NOP                     0
#define SDMA_OP_COPY                    1
#define SDMA_OP_WRITE                   2
#define SDMA_OP_INDIRECT                4
#define SDMA_OP_FENCE                   5
#define SDMA_OP_CONST_FILL              11
#define SDMA_OP_GCR_REQ                 17

#define SDMA_SUBOP_COPY_LINEAR          0
#define SDMA_SUBOP_COPY_LINEAR_SUB_WIND 4
#define SDMA_SUBOP_WRITE_LINEAR         0

#define SDMA_PKT_HEADER(op, sub)        (((op) & 0xFF) | (((sub) & 0xFF) << 8))
#define SDMA_PKT_NOP_COUNT(n)           (((n) & 0x3FFF) << 16)
#define SDMA_PKT_INDIRECT_VMID(v)       (((v) & 0xF) << 16)
#define SDMA_PKT_FENCE_MTYPE(m)         (((m) & 0x7) << 16)
#define SDMA_PKT_SUBWIN_ELEMENTSIZE(l)  (((l) & 0x7) << 29)
#define SDMA_PKT_FILL_SIZE(s)           (((s) & 0x3) << 30)

#define SDMA_GCR_GL2_WB                 (1 << 15)
#define SDMA_GCR_GL2_INV                (1 << 14)
#define SDMA_GCR_GL1_INV                (1 << 9)
#define SDMA_GCR_GLV_INV                (1 << 8)
#define SDMA_GCR_GLK_INV                (1 << 7)
#define SDMA_GCR_GLM_INV                (1 << 5)
#define SDMA_GCR_GLI_INV(x)             (((x) & 0x3) << 0)

/* GPUVM page table entries (amdgpu_vm.h), VMID 0 is one flat level */

#define GPUVM_PTE_VALID                 (1ULL << 0)
#define GPUVM_PTE_SYSTEM                (1ULL << 1)
#define GPUVM_PTE_SNOOPED               (1ULL << 2)
#define GPUVM_PTE_EXECUTABLE            (1ULL << 4)
#define GPUVM_PTE_READABLE              (1ULL << 5)
#define GPUVM_PTE_WRITEABLE             (1ULL << 6)
#define GPUVM_PTE_MTYPE(m)              ((ULONGLONG)(m) << 48)
#define GPUVM_MTYPE_UC                  3
#define GPUVM_PTE_ADDRESS_MASK          0x0000FFFFFFFFF000ULL
