/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver-wide declarations
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _GEN9_H_
#define _GEN9_H_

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
#include <ntstrsafe.h>

#include "gen9_regs.h"

/*
 * What this driver does with a Gen9 GT (UHD Graphics 630 and its siblings):
 *
 *   - wakes the GT up (forcewake) and keeps it awake while it runs
 *   - takes the top GEN9_REGION_SIZE of the global GTT for itself, away from
 *     the frame buffer the firmware scans out, and mirrors that range in an
 *     aliasing PPGTT (execlist contexts need one)
 *   - runs the render (RCS) and blitter (BCS) engines in execlist mode, one
 *     kernel context each, and hands them to the GPU scheduler of dxgkrnl
 *   - offers the blitter for the present of win32k: the shadow buffer of the
 *     compositor goes to the scan out by XY_SRC_COPY_BLT (accel.c)
 *
 * The display stays with the firmware frame buffer: nothing here programs
 * planes, pipes or ports.
 *
 * Without the hardware: QEMU's "edu" test device (-device edu) gets this
 * driver too, and sim.c plays the GT behind it.
 */

#ifndef GEN9_SIMULATOR
#define GEN9_SIMULATOR              1
#endif

#define GEN9_TAG                    '9GnI'

#define GEN9_ENGINE_RCS             0
#define GEN9_ENGINE_BCS             1
#define GEN9_ENGINE_COUNT           2

#define GEN9_RING_SIZE              (16 * 1024)
#define GEN9_MAX_IN_FLIGHT          32
#define GEN9_REGION_SIZE            (128 * 1024 * 1024)     /* rings, contexts, batches and two primaries */
#define GEN9_REGION_PAGES           (GEN9_REGION_SIZE / PAGE_SIZE)
#define GEN9_REGION_PTS             (GEN9_REGION_SIZE / (2 * 1024 * 1024))
#define GEN9_POLL_MS                10
#define GEN9_REGISTER_RETRY_MS      500
#define GEN9_REGISTER_RETRIES       120

/* The simulated GT behind QEMU's edu device */
#define GEN9_SIM_HOST_VENDOR        0x1234
#define GEN9_SIM_HOST_DEVICE        0x11E8
#define GEN9_SIM_DEVICE_ID          0x3E92      /* plays a UHD Graphics 630 */
#define GEN9_SIM_GGC                ((1 << GEN9_GGC_GGMS_SHIFT) | (0x01 << GEN9_GGC_GMS_SHIFT)) /* 1 GB GGTT, 32 MB stolen */

typedef enum _GEN9_IRQ_MODE
{
    Gen9IrqPolling = 0,
    Gen9IrqLine,
    Gen9IrqMessage,
    Gen9IrqSimulated                /* sim.c calls the ISR */
} GEN9_IRQ_MODE;

/* How the GPU caches a page of the region */
typedef enum _GEN9_CACHE
{
    Gen9CacheLlc = 0,               /* write back in the LLC: coherent with the processor */
    Gen9CacheNone                   /* uncached: what the display engine reads */
} GEN9_CACHE;

/* One page the GPU walks: a page table level or the scratch page */
typedef struct _GEN9_PAGE
{
    PVOID Cpu;
    PHYSICAL_ADDRESS Phys;
} GEN9_PAGE, *PGEN9_PAGE;

/* Physically contiguous memory, mapped at GttOffset in the GGTT and the PPGTT */
typedef struct _GEN9_OBJECT
{
    PVOID Cpu;
    PHYSICAL_ADDRESS Phys;
    ULONG Size;
    ULONG GttOffset;
    ULONG FirstPage;                /* in the region */
    ULONG PageCount;
} GEN9_OBJECT, *PGEN9_OBJECT;

/* Pages of someone else (the scan out, the shadow buffer) mapped in the region */
typedef struct _GEN9_RANGE
{
    ULONG GttOffset;
    ULONG FirstPage;
    ULONG PageCount;
} GEN9_RANGE, *PGEN9_RANGE;

typedef struct _GEN9_IN_FLIGHT
{
    UINT Fence;
    ULONG RingEnd;                  /* the ring is free up to here once Fence passed */
} GEN9_IN_FLIGHT, *PGEN9_IN_FLIGHT;

typedef struct _GEN9_ADAPTER GEN9_ADAPTER, *PGEN9_ADAPTER;
typedef struct _GEN9_SIM GEN9_SIM, *PGEN9_SIM;

typedef struct _GEN9_ENGINE
{
    PGEN9_ADAPTER Adapter;
    ULONG Id;                       /* also the node ordinal for the scheduler */
    PCSTR Name;
    ULONG Base;
    ULONG IrqShift;
    ULONG ResetDomain;
    BOOLEAN IsRender;
    BOOLEAN Ready;                  /* running in execlist mode */
    BOOLEAN Active;                 /* the context sits in ELSP port 0 */
    BOOLEAN Wedged;                 /* even a reset did not help */
    BOOLEAN Faulted;                /* took an error: nothing goes in until the reset */
    KSPIN_LOCK Lock;
    GEN9_OBJECT Hwsp;
    GEN9_OBJECT Ring;
    GEN9_OBJECT Context;
    volatile ULONG *Status;         /* the hardware status page */
    PULONG RegState;                /* second page of the context */
    ULONGLONG Descriptor;
    ULONG RingTail;                 /* where the next command goes */
    ULONG RingHead;                 /* free from here on (retired) */
    ULONG RingSubmitted;            /* the tail the engine was last given */
    ULONG CsbHead;
    UINT LastFence;                 /* written into the ring */
    UINT CompletedFence;            /* seen in the status page */
    GEN9_IN_FLIGHT InFlight[GEN9_MAX_IN_FLIGHT];
    ULONG InFlightFirst;
    ULONG InFlightCount;
    volatile LONG ErrorPending;
    volatile LONG LastError;
    ULONGLONG Packets;
    ULONGLONG Submissions;
    ULONGLONG ContextSwitches;
    ULONG Resets;
} GEN9_ENGINE, *PGEN9_ENGINE;

/* The blitter on the present path of win32k (accel.c) */
typedef struct _GEN9_ACCEL
{
    FAST_MUTEX Lock;                /* bind, present, unbind */
    BOOLEAN Ready;                  /* the context and the batch exist */
    BOOLEAN Bound;
    BOOLEAN Pending;                /* a present timed out, Done is not signalled yet */
    BOOLEAN Stuck;                  /* never retired: the mappings have to stay */
    PVOID Context;                  /* of the scheduler, on BCS */
    GEN9_OBJECT Batch;
    RXGK_PACKET_COMPLETION Done;

    /* The primary */
    ULONG Width;
    ULONG Height;
    GEN9_RANGE Front;
    GEN9_RANGE Shadow;
    ULONG FrontGpu;                 /* GPU address of the first scan line */
    ULONG ShadowGpu;
    ULONG FrontPitch;
    ULONG ShadowPitch;
    PUCHAR FrontCpu;                /* first scan lines, for the checks of the simulator */
    PUCHAR ShadowCpu;
    PMDL ShadowMdl;
    PPFN_NUMBER Pfns;               /* scratch for the mapping */
    ULONG PfnsCount;
    BOOLEAN FrontInAperture;

    /* Statistics */
    ULONGLONG Presents;
    ULONGLONG Rects;
    ULONGLONG Pixels;
    ULONGLONG Failures;
    ULONGLONG TotalUs;
    ULONG MaxUs;
    ULONG Verify;                   /* presents still to be checked pixel by pixel */
    ULONG VerifyErrors;
} GEN9_ACCEL, *PGEN9_ACCEL;

struct _GEN9_ADAPTER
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
    USHORT Ggc;
    ULONG Bdsm;
    PHYSICAL_ADDRESS Bar0;
    PHYSICAL_ADDRESS Gmadr;         /* the aperture, 0 if there is none */
    ULONGLONG GmadrSize;

    /* Registers and the GGTT */
    PUCHAR Mmio;
    PVOID Gsm;
    ULONG GsmSize;                  /* bytes of PTEs */
    ULONG GttEntries;
    ULONGLONG GgttSize;             /* bytes the GGTT spans */
    ULONGLONG StolenBase;
    ULONGLONG StolenSize;
    BOOLEAN Forcewake;

    /* The part of the GGTT this driver owns */
    ULONG RegionBase;
    FAST_MUTEX RegionLock;
    RTL_BITMAP RegionMap;
    PULONG RegionBits;

    /* Aliasing PPGTT of that part */
    GEN9_PAGE Scratch;
    GEN9_PAGE ScratchPt;
    GEN9_PAGE ScratchPd;
    GEN9_PAGE RegionPd;
    GEN9_PAGE RegionPt[GEN9_REGION_PTS];
    ULONG RegionPdpe;
    ULONG RegionFirstPde;
    ULONGLONG Pdp[GEN9_PDPES];

    /* Interrupts */
    GEN9_IRQ_MODE IrqMode;
    PKINTERRUPT Interrupt;
    ULONG MessageVector;
    ULONG IntVector;
    KIRQL IntIrql;
    KAFFINITY IntAffinity;
    KINTERRUPT_MODE IntMode;
    BOOLEAN IntShared;
    BOOLEAN HasLineInterrupt;
    volatile LONG PendingIir;
    volatile LONG ForeignIrq;
    KDPC IrqDpc;
    KTIMER PollTimer;
    KDPC PollDpc;

    GEN9_ENGINE Engine[GEN9_ENGINE_COUNT];

    /* dxgkrnl */
    PFILE_OBJECT DxgkFile;
    RXGK_SCHEDULER_INTERFACE Sched;
    volatile BOOLEAN Registered;

    /* The present path of win32k */
    GEN9_ACCEL Accel;

    /* Registration and self-test run in a work item */
    PIO_WORKITEM WorkItem;
    KTIMER RetryTimer;
    KDPC RetryDpc;
    ULONG RetryCount;
    KEVENT WorkIdle;
    volatile BOOLEAN StopRequested;

    /* No hardware: the GT is simulated (sim.c) */
    BOOLEAN Simulated;
    PGEN9_SIM Sim;
};

/* Settings, from the Parameters key of the service */
typedef struct _GEN9_CONFIG
{
    ULONG Accel;                    /* EnableAccel: offer the blitter for the present */
} GEN9_CONFIG;

extern GEN9_CONFIG Gen9Config;

/* sim.c */
#if GEN9_SIMULATOR
ULONG Gen9SimRead(_In_ PGEN9_ADAPTER Adapter, _In_ ULONG Register);
VOID Gen9SimWrite(_In_ PGEN9_ADAPTER Adapter, _In_ ULONG Register, _In_ ULONG Value);
NTSTATUS Gen9SimCreate(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9SimDestroy(_In_ PGEN9_ADAPTER Adapter);
PVOID Gen9SimGsm(_In_ PGEN9_ADAPTER Adapter, _In_ ULONG Bytes);
VOID Gen9SimEnableInterrupt(_In_ PGEN9_ADAPTER Adapter, _In_ BOOLEAN Enable);
VOID Gen9SimAddMemory(_In_ PGEN9_ADAPTER Adapter, _In_ PVOID Cpu, _In_ ULONGLONG Phys, _In_ SIZE_T Size);
VOID Gen9SimRemoveMemory(_In_ PGEN9_ADAPTER Adapter, _In_ PVOID Cpu, _In_ ULONGLONG Phys, _In_ SIZE_T Size);
VOID Gen9SimAddPage(_In_ PGEN9_ADAPTER Adapter, _In_ PFN_NUMBER Pfn, _In_ PVOID Cpu);
VOID Gen9SimRemovePage(_In_ PGEN9_ADAPTER Adapter, _In_ PFN_NUMBER Pfn, _In_ PVOID Cpu);
VOID Gen9SimReport(_In_ PGEN9_ADAPTER Adapter);
#else
#define Gen9SimAddMemory(a, c, p, s)    ((VOID)0)
#define Gen9SimRemoveMemory(a, c, p, s) ((VOID)0)
#define Gen9SimAddPage(a, p, c)         ((VOID)0)
#define Gen9SimRemovePage(a, p, c)      ((VOID)0)
#endif

/* MMIO */

FORCEINLINE
ULONG
Gen9Read(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Register)
{
#if GEN9_SIMULATOR
    if (Adapter->Sim)
        return Gen9SimRead(Adapter, Register);
#endif
    return READ_REGISTER_ULONG((PULONG)(Adapter->Mmio + Register));
}

FORCEINLINE
VOID
Gen9Write(
    _In_ PGEN9_ADAPTER Adapter,
    _In_ ULONG Register,
    _In_ ULONG Value)
{
#if GEN9_SIMULATOR
    if (Adapter->Sim)
    {
        Gen9SimWrite(Adapter, Register, Value);
        return;
    }
#endif
    WRITE_REGISTER_ULONG((PULONG)(Adapter->Mmio + Register), Value);
}

/* Registers to talk to, real or simulated */
FORCEINLINE
BOOLEAN
Gen9HasRegisters(
    _In_ PGEN9_ADAPTER Adapter)
{
    return Adapter->Mmio != NULL || Adapter->Sim != NULL;
}

/* gen9.c */
PCWSTR Gen9LookupDevice(_In_ USHORT DeviceId);
NTSTATUS Gen9QueryBusInterface(_In_ PGEN9_ADAPTER Adapter, _Out_ PBUS_INTERFACE_STANDARD Interface);

/* uncore.c */
BOOLEAN Gen9WaitFor(_In_ PGEN9_ADAPTER Adapter, _In_ ULONG Register, _In_ ULONG Mask,
                    _In_ ULONG Value, _In_ ULONG TimeoutUs);
NTSTATUS Gen9ForcewakeGet(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9ForcewakePut(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9IrqReset(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9IrqEnable(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9IrqConnect(_In_ PGEN9_ADAPTER Adapter, _In_ BOOLEAN TryMessage);
VOID Gen9IrqDisconnect(_In_ PGEN9_ADAPTER Adapter);
BOOLEAN Gen9IsrBody(_In_ PGEN9_ADAPTER Adapter);
KDEFERRED_ROUTINE Gen9IrqDpc;
KDEFERRED_ROUTINE Gen9PollDpc;

/* gtt.c */
NTSTATUS Gen9GttInitialize(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9GttShutdown(_In_ PGEN9_ADAPTER Adapter);
NTSTATUS Gen9AllocateObject(_In_ PGEN9_ADAPTER Adapter, _In_ ULONG Size, _Out_ PGEN9_OBJECT Object);
VOID Gen9FreeObject(_In_ PGEN9_ADAPTER Adapter, _Inout_ PGEN9_OBJECT Object);
NTSTATUS Gen9MapPages(_In_ PGEN9_ADAPTER Adapter, _In_ ULONG PageCount,
                      _In_reads_(PageCount) const PFN_NUMBER *Pfns, _In_ GEN9_CACHE Cache,
                      _Out_ PGEN9_RANGE Range);
VOID Gen9UnmapPages(_In_ PGEN9_ADAPTER Adapter, _Inout_ PGEN9_RANGE Range);
BOOLEAN Gen9GttRangeIsOurs(_In_ PGEN9_ADAPTER Adapter, _In_ ULONGLONG Address, _In_ ULONG Length);
ULONGLONG Gen9GgttLookup(_In_ PGEN9_ADAPTER Adapter, _In_ ULONG GttOffset);

/* engine.c */
NTSTATUS Gen9EnginesInitialize(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9EnginesShutdown(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9EnginesService(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9FillKmdFunctions(_In_ PGEN9_ADAPTER Adapter, _Out_ PRXGK_KMD_FUNCTIONS Kmd);

/* accel.c */
VOID Gen9AccelPrepare(_In_ PGEN9_ADAPTER Adapter);
NTSTATUS Gen9AccelInitialize(_In_ PGEN9_ADAPTER Adapter);
VOID Gen9AccelShutdown(_In_ PGEN9_ADAPTER Adapter);
NTSTATUS NTAPI Gen9KmdBindPrimary(_In_ PVOID AdapterContext, _In_ const RXGK_PRIMARY_DESC *Desc);
NTSTATUS NTAPI Gen9KmdPresentBlt(_In_ PVOID AdapterContext, _In_ ULONG Count, _In_reads_(Count) const RECTL *Rects);
VOID NTAPI Gen9KmdUnbindPrimary(_In_ PVOID AdapterContext);

#endif /* _GEN9_H_ */
