/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver-wide declarations
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _RDNA2_H_
#define _RDNA2_H_

#include <ntifs.h>

#define WINBASEAPI
#include <windef.h>
#include <winerror.h>
#include <wingdi.h>
#include <wdmguid.h>
#include <d3dkmddi.h>
#include <d3dkmthk.h>
#include <reactos/rddm/rxgkinterface.h>
#include <reactos/rddm/rxgkkmd.h>
#include <reactos/rddm/rxgkmode.h>
#include <ntstrsafe.h>

#include "rdna2_regs.h"
#include "rdna2_fw.h"

/*
 * Radeon 610M (Mendocino: GC 10.3.7, SDMA 5.2.7, PSP 13.0.8, DCN 3.1.6),
 * the Linux amdgpu sequences cut down to:
 *
 *   - IP discovery for the register bases (mmio.c)
 *   - the SMU mailbox: GFXOFF stays off while the driver runs (smu.c)
 *   - GFXHUB: the carve-out at its MC address, a flat GART for system
 *     pages (gmc.c)
 *   - PSP: TOC, TMR and the GFX/SDMA microcode, then the RLC autoload (psp.c)
 *   - SDMA0 under the GPU scheduler of dxgkrnl, the copy of the present (sdma.c, accel.c)
 *   - DCN: the pipe the firmware lit up, smaller modes through its scaler (dcn.c)
 *
 * The display stays on the frame buffer of the firmware: no link training,
 * no clocks. Every stage that could hang the machine leaves a mark in the
 * registry first; one that never cleared it stays off from then on.
 */

#define RDNA2_TAG                   'ndmA'

#define RDNA2_MMIO_MIN              (256 * 1024)
#define RDNA2_MAX_BASES             8
#define RDNA2_REGION_SIZE           (64 * 1024 * 1024)  /* PSP, TMR, rings, GART table, presents */
#define RDNA2_GART_SIZE             (256ULL * 1024 * 1024)
#define RDNA2_GART_PAGES            ((ULONG)(RDNA2_GART_SIZE / PAGE_SIZE))
#define RDNA2_SDMA_RING_SIZE        (64 * 1024)
#define RDNA2_SDMA_IN_FLIGHT        32
#define RDNA2_POLL_MS               2
#define RDNA2_REGISTER_RETRY_MS     500
#define RDNA2_REGISTER_RETRIES      120
#define RDNA2_LOG_SIZE              (64 * 1024)

/* MP1 mailbox (smu_v13_0.c), segment 0 */
#define RDNA2_MP1_C2PMSG_66         0x0282
#define RDNA2_MP1_C2PMSG_82         0x0292
#define RDNA2_MP1_C2PMSG_90         0x029a

/* NBIO 7.x, absolute before the discovery */
#define RDNA2_MM_INDEX              0x0000
#define RDNA2_MM_DATA               0x0001
#define RDNA2_MM_INDEX_HI           0x0006
#define RDNA2_PCIE_INDEX2           0x000e
#define RDNA2_PCIE_DATA2            0x000f
#define RDNA2_RCC_CONFIG_MEMSIZE    0x0de3
#define RDNA2_MP0_C2PMSG_33         0x16061

typedef enum _RDNA2_IP_ID
{
    Rdna2IpGc = 0,
    Rdna2IpSdma0,
    Rdna2IpMmhub,
    Rdna2IpAthub,
    Rdna2IpNbio,
    Rdna2IpMp0,
    Rdna2IpMp1,
    Rdna2IpDcn,
    Rdna2IpOsssys,
    Rdna2IpHdp,
    Rdna2IpSmuio,
    Rdna2IpVcn,
    Rdna2IpCount
} RDNA2_IP_ID;

typedef struct _RDNA2_IP
{
    BOOLEAN Present;
    UCHAR Major;
    UCHAR Minor;
    UCHAR Revision;
    ULONG BaseCount;
    ULONG Base[RDNA2_MAX_BASES];    /* dwords */
} RDNA2_IP, *PRDNA2_IP;

/* Memory of the carve-out, seen by the processor and the GPU */
typedef struct _RDNA2_VRAM
{
    ULONGLONG Offset;               /* in the carve-out */
    ULONGLONG Mc;                   /* GPU address */
    PUCHAR Cpu;
    ULONG Size;
} RDNA2_VRAM, *PRDNA2_VRAM;

/* System pages mapped in the GART */
typedef struct _RDNA2_GART_RANGE
{
    ULONG FirstPage;
    ULONG PageCount;
    ULONGLONG Mc;
} RDNA2_GART_RANGE, *PRDNA2_GART_RANGE;

typedef struct _RDNA2_FIRMWARE
{
    PUCHAR Data;
    ULONG Size;
} RDNA2_FIRMWARE, *PRDNA2_FIRMWARE;

typedef struct _RDNA2_PSP
{
    RDNA2_VRAM Ring;
    RDNA2_VRAM Cmd;
    RDNA2_VRAM Fence;
    RDNA2_VRAM FwPri;
    RDNA2_VRAM FwBuf;
    RDNA2_VRAM Tmr;
    ULONG FenceValue;
    ULONG TmrSize;
    ULONG Loaded;                   /* microcodes the PSP took */
    BOOLEAN RingUp;
    BOOLEAN Ready;                  /* the RLC autoload completed */
} RDNA2_PSP, *PRDNA2_PSP;

typedef struct _RDNA2_IN_FLIGHT
{
    UINT Fence;
    ULONGLONG RingEnd;              /* the ring is free up to here once Fence passed */
} RDNA2_IN_FLIGHT;

/* Writeback page of SDMA0 */
#define RDNA2_WB_RPTR               0x00    /* qword */
#define RDNA2_WB_WPTR_POLL          0x08    /* qword */
#define RDNA2_WB_FENCE              0x10
#define RDNA2_WB_TEST               0x40

typedef struct _RDNA2_SDMA
{
    KSPIN_LOCK Lock;
    RDNA2_VRAM Ring;
    RDNA2_VRAM Wb;
    ULONGLONG Wptr;                 /* dwords, never wraps */
    ULONGLONG Retired;              /* the ring is free up to here */
    UINT LastFence;
    UINT CompletedFence;
    RDNA2_IN_FLIGHT InFlight[RDNA2_SDMA_IN_FLIGHT];
    ULONG InFlightFirst;
    ULONG InFlightCount;
    BOOLEAN Ready;
    BOOLEAN Wedged;
    ULONGLONG Packets;
    ULONG Resets;
} RDNA2_SDMA, *PRDNA2_SDMA;

typedef struct _RDNA2_ACCEL
{
    FAST_MUTEX Lock;
    BOOLEAN Ready;
    BOOLEAN Bound;
    BOOLEAN Pending;
    BOOLEAN Stuck;
    PVOID Context;                  /* of the scheduler, on SDMA0 */
    RDNA2_VRAM Batch;
    RXGK_PACKET_COMPLETION Done;

    ULONG Width;
    ULONG Height;
    ULONG FrontPitch;               /* bytes */
    ULONG ShadowPitch;
    ULONGLONG FrontMc;              /* first scan line */
    ULONGLONG ShadowMc;
    RDNA2_GART_RANGE Shadow;
    PMDL ShadowMdl;

    /* Tear free: the present goes to the scan out that is not shown, then
     * HUBP takes the new address at the vertical blank (accel.c) */
    BOOLEAN Flip;
    BOOLEAN FlipAll;                /* the back buffer needs everything */
    ULONG Shown;                    /* index into ScanMc */
    ULONGLONG ScanMc[2];            /* [0] the firmware frame buffer, [1] Back */
    RDNA2_VRAM Back;
    PUCHAR FrontCpu;                /* scan out 0 and the shadow, for the processor */
    PUCHAR ShadowCpu;
    ULONG PrevCount;                /* what went to the other buffer last time */
    RECTL PrevRects[64];
    RECTL WorkRects[320];           /* this present and the last, at most RDNA2_ACCEL_MAX_RECTS */
    ULONGLONG Flips;
    ULONG FlipWaitMaxUs;

    ULONGLONG Presents;
    ULONGLONG Rects;
    ULONGLONG Pixels;
    ULONGLONG Failures;
    ULONGLONG TotalUs;
    ULONG MaxUs;
} RDNA2_ACCEL, *PRDNA2_ACCEL;

/* What the firmware programmed, and what is shown now */
typedef struct _RDNA2_DISPLAY
{
    BOOLEAN Found;
    ULONG Pipe;                     /* HUBP/DPP instance */
    ULONG Otg;
    ULONG HActive;
    ULONG VActive;
    ULONG HTotal;
    ULONG VTotal;
    ULONG RefreshMilliHz;
    ULONGLONG SurfaceMc;
    ULONG PitchPixels;
    ULONG Format;
    ULONG SwMode;

    /* Saved native DSCL state */
    ULONG SclMode;
    ULONG TapControl;
    ULONG TwoTap;
    ULONG RecoutStart;
    ULONG RecoutSize;
    ULONG MpcSize;
    ULONG LbMemoryCtrl;
    ULONG ViewportStart;
    ULONG ViewportDim;
    ULONG Autocal;
    ULONG DsclControl;
    ULONG MemPwrCtrl;

    ULONG Width;                    /* shown now */
    ULONG Height;
    ULONG ModeCount;
    RXGK_MODE Modes[RXGK_MODE_MAX];
    FAST_MUTEX Lock;
} RDNA2_DISPLAY, *PRDNA2_DISPLAY;

/* Stages that leave a mark in the registry while they run */
typedef enum _RDNA2_STAGE
{
    Rdna2StageNone = 0,
    Rdna2StageGmc,
    Rdna2StagePsp,
    Rdna2StageSdma,
    Rdna2StageModeSet,
    Rdna2StageCount
} RDNA2_STAGE;

typedef struct _RDNA2_ADAPTER RDNA2_ADAPTER, *PRDNA2_ADAPTER;

struct _RDNA2_ADAPTER
{
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT Lower;
    IO_REMOVE_LOCK RemoveLock;
    BOOLEAN Started;
    BOOLEAN Removed;

    /* PCI */
    USHORT VendorId;
    USHORT DeviceId;
    UCHAR RevisionId;
    PCWSTR Name;
    PHYSICAL_ADDRESS VramBar;       /* BAR 0 */
    ULONGLONG VramBarSize;
    PHYSICAL_ADDRESS MmioBar;       /* BAR 5 */
    ULONG MmioSize;

    /* Registers */
    PUCHAR Mmio;
    KSPIN_LOCK IndirectLock;
    RDNA2_IP Ip[Rdna2IpCount];
    BOOLEAN Discovered;

    /* Carve-out */
    ULONGLONG VramSize;
    ULONGLONG FbStart;              /* MC address of offset 0 */
    ULONGLONG FbEnd;
    ULONGLONG FbPhys;               /* system address of offset 0, 0 if not known */
    ULONGLONG RegionOffset;
    PUCHAR RegionCpu;
    ULONG RegionSize;
    ULONG RegionUsed;
    BOOLEAN RegionThroughBar;

    /* GART */
    RDNA2_VRAM GartTable;
    ULONGLONG GartStart;
    FAST_MUTEX GartLock;
    RTL_BITMAP GartMap;
    PULONG GartBits;
    RDNA2_VRAM Scratch;
    BOOLEAN GmcReady;

    ULONG SmuVersion;
    BOOLEAN SmuReady;
    RDNA2_PSP Psp;
    RDNA2_SDMA Sdma;
    RDNA2_ACCEL Accel;
    RDNA2_DISPLAY Display;

    /* Completion polling */
    KTIMER PollTimer;
    KDPC PollDpc;

    /* dxgkrnl */
    PFILE_OBJECT DxgkFile;
    RXGK_SCHEDULER_INTERFACE Sched;
    volatile BOOLEAN Registered;

    /* The mode interface for gopdevice */
    PDEVICE_OBJECT ModeDevice;

    /* Bring up runs in a work item */
    PIO_WORKITEM WorkItem;
    KTIMER RetryTimer;
    KDPC RetryDpc;
    ULONG RetryCount;
    KEVENT WorkIdle;
    volatile BOOLEAN StopRequested;
    BOOLEAN HardwareUp;
};

/* Mode device extension: points back at the adapter */
typedef struct _RDNA2_MODE_EXTENSION
{
    ULONG Magic;
    PRDNA2_ADAPTER Adapter;
} RDNA2_MODE_EXTENSION, *PRDNA2_MODE_EXTENSION;

#define RDNA2_MODE_MAGIC            'edoM'

/* Settings, from the Parameters key of the service */
typedef struct _RDNA2_CONFIG
{
    ULONG Engines;                  /* EnableEngines: PSP, SDMA */
    ULONG Accel;                    /* EnableAccel: SDMA does the present */
    ULONG Modes;                    /* EnableModes: scaled modes on the panel */
    ULONG Flip;                     /* EnableFlip: two scan outs, swapped at the vertical blank */
    ULONG DisabledStages;           /* bit per RDNA2_STAGE that once hung */
    UNICODE_STRING ParametersPath;
} RDNA2_CONFIG;

extern RDNA2_CONFIG Rdna2Config;

/* REGISTERS ******************************************************************/

ULONG Rdna2Read(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONG Dword);
VOID Rdna2Write(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONG Dword, _In_ ULONG Value);

/* reg##_BASE_IDX at every level: a register name passed on would expand to its offset first */
#define RDNA2_REG(A, ip, reg)           ((A)->Ip[Rdna2Ip##ip].Base[reg##_BASE_IDX] + (reg))
#define RREG(A, ip, reg)                Rdna2Read((A), (A)->Ip[Rdna2Ip##ip].Base[reg##_BASE_IDX] + (reg))
#define WREG(A, ip, reg, v)             Rdna2Write((A), (A)->Ip[Rdna2Ip##ip].Base[reg##_BASE_IDX] + (reg), (v))

#define DCN_REG(A, reg, blk, i)         ((A)->Ip[Rdna2IpDcn].Base[reg##_BASE_IDX] + (reg) + DCN_##blk##_STRIDE * (i))
#define RDCN(A, reg, blk, i)            Rdna2Read((A), (A)->Ip[Rdna2IpDcn].Base[reg##_BASE_IDX] + (reg) + \
                                                  DCN_##blk##_STRIDE * (i))
#define WDCN(A, reg, blk, i, v)         Rdna2Write((A), (A)->Ip[Rdna2IpDcn].Base[reg##_BASE_IDX] + (reg) + \
                                                   DCN_##blk##_STRIDE * (i), (v))

#define FGET(v, reg, f)                 (((ULONG)(v) & (ULONG)reg##__##f##_MASK) >> reg##__##f##__SHIFT)
#define FSET(v, reg, f, x)              (((ULONG)(v) & ~(ULONG)reg##__##f##_MASK) | \
                                         (((ULONG)(x) << reg##__##f##__SHIFT) & (ULONG)reg##__##f##_MASK))

/* rdna2.c */
VOID Rdna2Log(_In_z_ _Printf_format_string_ PCSTR Format, ...);
VOID Rdna2LogFlush(VOID);
VOID Rdna2StageEnter(_In_ RDNA2_STAGE Stage);
VOID Rdna2StageLeave(_In_ RDNA2_STAGE Stage);
BOOLEAN Rdna2StageAllowed(_In_ RDNA2_STAGE Stage);
VOID Rdna2SleepMs(_In_ ULONG Ms);
NTSTATUS Rdna2LoadFirmware(_In_z_ PCWSTR Name, _Out_ PRDNA2_FIRMWARE Firmware);
VOID Rdna2FreeFirmware(_Inout_ PRDNA2_FIRMWARE Firmware);

/* mmio.c */
NTSTATUS Rdna2Discover(_In_ PRDNA2_ADAPTER Adapter);
BOOLEAN Rdna2WaitReg(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONG Dword, _In_ ULONG Mask,
                     _In_ ULONG Value, _In_ ULONG TimeoutUs);

/* gmc.c */
NTSTATUS Rdna2GmcReadLayout(_In_ PRDNA2_ADAPTER Adapter);
NTSTATUS Rdna2GmcInitialize(_In_ PRDNA2_ADAPTER Adapter);
VOID Rdna2GmcShutdown(_In_ PRDNA2_ADAPTER Adapter);
NTSTATUS Rdna2VramAllocate(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONG Size, _In_ ULONG Alignment,
                           _Out_ PRDNA2_VRAM Vram);
BOOLEAN Rdna2VramRangeIsOurs(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONGLONG Mc, _In_ ULONG Length);
ULONGLONG Rdna2VramPhys(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONGLONG Offset);
NTSTATUS Rdna2GartMap(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONG PageCount,
                      _In_reads_(PageCount) const PFN_NUMBER *Pfns, _Out_ PRDNA2_GART_RANGE Range);
VOID Rdna2GartUnmap(_In_ PRDNA2_ADAPTER Adapter, _Inout_ PRDNA2_GART_RANGE Range);
VOID Rdna2GmcReportFault(_In_ PRDNA2_ADAPTER Adapter);

/* smu.c */
NTSTATUS Rdna2SmuInitialize(_In_ PRDNA2_ADAPTER Adapter);
NTSTATUS Rdna2SmuSend(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONG Message, _In_ ULONG Parameter,
                      _Out_opt_ PULONG Result);

/* psp.c */
NTSTATUS Rdna2PspLoadFirmware(_In_ PRDNA2_ADAPTER Adapter);

/* sdma.c */
NTSTATUS Rdna2SdmaInitialize(_In_ PRDNA2_ADAPTER Adapter);
VOID Rdna2SdmaShutdown(_In_ PRDNA2_ADAPTER Adapter);
VOID Rdna2SdmaService(_In_ PRDNA2_ADAPTER Adapter);
VOID Rdna2FillKmdFunctions(_In_ PRDNA2_ADAPTER Adapter, _Out_ PRXGK_KMD_FUNCTIONS Kmd);
KDEFERRED_ROUTINE Rdna2PollDpc;

/* accel.c */
VOID Rdna2AccelPrepare(_In_ PRDNA2_ADAPTER Adapter);
NTSTATUS Rdna2AccelInitialize(_In_ PRDNA2_ADAPTER Adapter);
VOID Rdna2AccelShutdown(_In_ PRDNA2_ADAPTER Adapter);
NTSTATUS NTAPI Rdna2KmdBindPrimary(_In_ PVOID AdapterContext, _In_ const RXGK_PRIMARY_DESC *Desc);
NTSTATUS NTAPI Rdna2KmdPresentBlt(_In_ PVOID AdapterContext, _In_ ULONG Count, _In_reads_(Count) const RECTL *Rects);
VOID NTAPI Rdna2KmdUnbindPrimary(_In_ PVOID AdapterContext);

/* dcn.c */
NTSTATUS Rdna2DcnInitialize(_In_ PRDNA2_ADAPTER Adapter);
VOID Rdna2DcnShutdown(_In_ PRDNA2_ADAPTER Adapter);
BOOLEAN Rdna2DcnIsScanOut(_In_ PRDNA2_ADAPTER Adapter, _In_ ULONGLONG Mc);
NTSTATUS Rdna2ModeDeviceCreate(_In_ PRDNA2_ADAPTER Adapter);
VOID Rdna2ModeDeviceDelete(_In_ PRDNA2_ADAPTER Adapter);
NTSTATUS Rdna2ModeDispatch(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp);
BOOLEAN Rdna2IsModeDevice(_In_ PDEVICE_OBJECT DeviceObject);

#endif /* _RDNA2_H_ */
