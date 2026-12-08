/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver-wide declarations
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#ifndef USBXHCI_H__
#define USBXHCI_H__

#include <ntddk.h>
#include <windef.h>
#include <stdio.h>
#include <wdmguid.h>
#include <ntstrsafe.h>
#include "xhci_diag_shared.h"
#include <usb.h>
#include <usbioctl.h>
#include <hubbusif.h>
#include <usbbusif.h>

#include "xhci_hw.h"

#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif

#define XHCI_TAG                'ichX'
#define XHCI_RING_TRBS          256
#define XHCI_RING_BYTES         (XHCI_RING_TRBS * sizeof(XHCI_TRB))
#define XHCI_MAX_TRANSFER       65536UL     /* one TRB, must not cross a 64K boundary */
#define XHCI_CMD_TIMEOUT_MS     5000
#define XHCI_CTRL_TIMEOUT_MS    5000
#define XHCI_POLL_INTERVAL_MS   10
#define XHCI_FAST_POLL_ROUNDS   160         /* bulk transfers are watched this long: 4 ms in all */
#define XHCI_FAST_POLL_STALL_US 25
#define XHCI_MAX_ENDPOINTS      31          /* DCI 1..31 */

/* Diagnostics: print every enumeration step and run the watchdog */
#ifndef XHCI_ENUM_TRACE
#define XHCI_ENUM_TRACE         1
#endif
#define XHCI_WATCHDOG_PERIOD_MS 1000
#define XHCI_WATCHDOG_STUCK_MS  2000        /* a stage older than this is reported */
#define XHCI_WATCHDOG_BOOT_TICKS 60         /* heartbeat only during the first minute */
#define XHCI_STORM_PER_SECOND   20000       /* more ISR calls than this is a storm */

/* Waits: busy-poll the event ring first, so enumeration needs neither the timer nor the IRQ */
#define XHCI_SPIN_WAIT_US       50000
#define XHCI_SPIN_STEP_US       50
#define XHCI_WAIT_SLICE_MS      100
#define XHCI_LOST_IRQ_LIMIT     3           /* recoveries by polling before we stop trusting the IRQ */

/* Delays up to this long are busy loops: they must not depend on the timer at boot */
#define XHCI_STALL_MAX_MS       20

typedef struct _XHCI_FDO XHCI_FDO, *PXHCI_FDO;
typedef struct _XHCI_PDO XHCI_PDO, *PXHCI_PDO;
typedef struct _XHCI_SLOT XHCI_SLOT, *PXHCI_SLOT;
typedef struct _XHCI_ENDPOINT XHCI_ENDPOINT, *PXHCI_ENDPOINT;

/* ---------------------------------------------------------------------- */
/* Building blocks                                                        */
/* ---------------------------------------------------------------------- */

typedef struct _XHCI_COMMON
{
    BOOLEAN IsFdo;
} XHCI_COMMON, *PXHCI_COMMON;

typedef struct _XHCI_DMA
{
    PVOID Va;
    PHYSICAL_ADDRESS Pa;
    SIZE_T Size;
    MEMORY_CACHING_TYPE Cache;
} XHCI_DMA, *PXHCI_DMA;

/* Contiguous memory cannot be allocated above APC_LEVEL, so transfers draw from these */
#define XHCI_BOUNCE_SMALL_COUNT 32
#define XHCI_BOUNCE_LARGE_COUNT 8

typedef struct _XHCI_BOUNCE
{
    SINGLE_LIST_ENTRY Link;
    XHCI_DMA Dma;
} XHCI_BOUNCE, *PXHCI_BOUNCE;

/* Producer ring used for the command ring and all transfer rings */
typedef struct _XHCI_RING
{
    XHCI_DMA Dma;
    PXHCI_TRB Trbs;
    ULONG TrbCount;     /* includes the trailing link TRB */
    ULONG Enqueue;      /* index of the next free TRB */
    ULONG Dequeue;      /* software view of the consumer position */
    ULONG Cycle;        /* producer cycle state, 0 or 1 */
} XHCI_RING, *PXHCI_RING;

typedef struct _XHCI_EVENT_RING
{
    XHCI_DMA TrbDma;
    XHCI_DMA ErstDma;
    PXHCI_TRB Trbs;
    ULONG TrbCount;
    ULONG Dequeue;
    ULONG Cycle;        /* consumer cycle state */
} XHCI_EVENT_RING, *PXHCI_EVENT_RING;

typedef struct _XHCI_CMD_RESULT
{
    ULONG Code;
    ULONG SlotId;
    ULONG Param;
} XHCI_CMD_RESULT, *PXHCI_CMD_RESULT;

typedef struct _XHCI_CMD_STATE
{
    KEVENT Done;
    ULONGLONG TrbPa;
    BOOLEAN Pending;
    XHCI_CMD_RESULT Result;
} XHCI_CMD_STATE, *PXHCI_CMD_STATE;

/* ---------------------------------------------------------------------- */
/* Transfers                                                              */
/* ---------------------------------------------------------------------- */

typedef struct _XHCI_TRANSFER
{
    LIST_ENTRY Link;
    PXHCI_ENDPOINT Ep;
    PXHCI_FDO Fdo;
    PXHCI_BOUNCE PooledBounce; /* set when Bounce belongs to the controller's pool */
    PIRP Irp;               /* NULL for driver-internal synchronous transfers */
    PURB Urb;
    BOOLEAN Sync;           /* driver-internal: the waiter owns the transfer */
    KEVENT Event;           /* signalled on completion of a synchronous transfer */
    PULONG UrbLength;       /* where to report the transferred length in the URB */

    BOOLEAN IsControl;
    BOOLEAN DirIn;
    UCHAR Setup[8];

    PVOID UserBuffer;       /* caller's data buffer (system VA) */
    ULONG Length;           /* requested length */
    ULONG Actual;           /* bytes transferred */
    XHCI_DMA Bounce;        /* DMA-able copy of the data buffer */

    ULONGLONG DataTrbPa;    /* control: physical address of the data stage TRB */
    ULONGLONG LastTrbPa;    /* TRB whose event completes the transfer */
    BOOLEAN DataSeen;
    ULONG DataResidual;

    ULONG CompletionCode;
    USBD_STATUS UsbdStatus;
    NTSTATUS Status;
} XHCI_TRANSFER, *PXHCI_TRANSFER;

/* ---------------------------------------------------------------------- */
/* Devices                                                                */
/* ---------------------------------------------------------------------- */

struct _XHCI_ENDPOINT
{
    PXHCI_SLOT Slot;
    UCHAR Dci;
    UCHAR Address;          /* USB endpoint address, 0 for the default pipe */
    UCHAR Type;             /* USB_ENDPOINT_TYPE_* */
    UCHAR Interval;         /* bInterval as reported by the device */
    USHORT MaxPacket;
    BOOLEAN Active;
    BOOLEAN FlushRequested;
    XHCI_RING Ring;
    KSPIN_LOCK Lock;
    LIST_ENTRY Pending;     /* XHCI_TRANSFER queued on the ring */
    LIST_ENTRY Zombies;     /* cancelled, still referenced by the hardware */
};

struct _XHCI_SLOT
{
    PXHCI_FDO Fdo;
    LONG RefCount;          /* controller table + child PDO */
    UCHAR SlotId;
    UCHAR RootPort;
    UCHAR Speed;
    LONG Dead;
    BOOLEAN HwReleased;
    XHCI_DMA DeviceCtx;
    XHCI_DMA InputCtx;
    XHCI_ENDPOINT Ep[XHCI_MAX_ENDPOINTS];   /* index = DCI - 1 */
    USB_DEVICE_DESCRIPTOR DevDesc;
    PUSB_CONFIGURATION_DESCRIPTOR Config;
    UCHAR ConfigValue;      /* 0 = unconfigured */
    PXHCI_PDO Pdo;
};

typedef struct _XHCI_PORT
{
    UCHAR Number;           /* 1-based */
    UCHAR Protocol;         /* major USB revision: 2 or 3, 0 if unknown */
    UCHAR SlotType;
    BOOLEAN Failed;         /* enumeration failed, wait for a new connect */
    PXHCI_SLOT Slot;
} XHCI_PORT, *PXHCI_PORT;

/* ---------------------------------------------------------------------- */
/* Controller (FDO) and child device (PDO) extensions                     */
/* ---------------------------------------------------------------------- */

struct _XHCI_FDO
{
    XHCI_COMMON Common;
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Lower;
    PDEVICE_OBJECT PhysicalDevice;
    IO_REMOVE_LOCK RemoveLock;
    BOOLEAN Started;
    BOOLEAN Removed;            /* hardware is gone, do not touch it */
    BOOLEAN ForcePolling;
    BOOLEAN EventsActive;       /* DPCs may process the event ring */
    LONG DpcActive;
    USHORT VendorId;
    USHORT DeviceId;
    UCHAR RevisionId;

    /* Resources */
    PHYSICAL_ADDRESS MmioPhys;
    ULONG MmioLength;
    PUCHAR CapBase;
    PUCHAR OpBase;
    PUCHAR RtBase;
    PUCHAR DbBase;
    PKINTERRUPT Interrupt;
    BOOLEAN HasInterrupt;
    ULONG IntVector;
    KIRQL IntIrql;
    KAFFINITY IntAffinity;
    KINTERRUPT_MODE IntMode;
    BOOLEAN IntShared;
    ULONG MessageVector;        /* non zero while the function signals by MSI or MSI-X */
    BOOLEAN PollMode;
    LONG FastPollBudget;
    KTIMER PollTimer;
    KDPC PollDpc;
    KDPC IntDpc;

    /* Capabilities */
    UCHAR CapLength;
    USHORT HciVersion;
    ULONG MaxSlots;
    ULONG MaxIntrs;
    ULONG MaxPorts;
    ULONG SlotsEnabled;
    ULONG HccParams1;
    ULONG ContextSize;      /* 32 or 64 bytes */
    BOOLEAN Ac64;
    ULONG PageSize;
    ULONG ScratchCount;
    ULONG ExtCapOffset;     /* byte offset from CapBase, 0 if none */

    /* DMA structures */
    XHCI_DMA Dcbaa;
    XHCI_DMA ScratchArray;
    PXHCI_DMA ScratchPages;
    XHCI_RING CmdRing;
    XHCI_EVENT_RING EvtRing;
    KSPIN_LOCK CmdLock;
    FAST_MUTEX CmdMutex;
    XHCI_CMD_STATE Cmd;
    KSPIN_LOCK EvtLock;

    XHCI_BOUNCE BouncePool[XHCI_BOUNCE_SMALL_COUNT + XHCI_BOUNCE_LARGE_COUNT];
    SINGLE_LIST_ENTRY BounceSmall;
    SINGLE_LIST_ENTRY BounceLarge;
    KSPIN_LOCK BounceLock;

    /* Ports and devices */
    PXHCI_PORT Ports;
    PXHCI_SLOT *Slots;      /* indexed by slot id */
    KSPIN_LOCK SlotLock;
    LIST_ENTRY ChildList;   /* XHCI_PDO::Link, protected by SlotLock */

    /* Enumeration worker */
    PIO_WORKITEM WorkItem;
    LONG WorkRequested;
    LONG WorkRunning;
    PKTHREAD WorkThread;

    /* Diagnostics */
    BOOLEAN PumpAllowed;        /* the IRQ self test is over, waits may poll the ring */
    LONG LostIrqCount;          /* waits that only a poll could finish */
    volatile PCSTR EnumStage;   /* static string: what the worker is doing now */
    volatile ULONG EnumStagePort;
    volatile ULONG EnumStageArg;
    volatile ULONGLONG EnumStageTime;
    volatile LONG EnumStageSeq;
    LONG WatchdogLastSeq;
    LONG WatchdogTicks;
    LONG WatchdogLastIsr;
    ULONG WatchdogReports;
    volatile LONG IsrCount;
    volatile LONG IsrForeign;
    volatile LONG IntDpcCount;
    volatile LONG EventCount;
    volatile LONG PumpRecovered;
    KTIMER WatchdogTimer;
    KDPC WatchdogDpc;
};

struct _XHCI_PDO
{
    XHCI_COMMON Common;
    PDEVICE_OBJECT Self;
    PXHCI_FDO Fdo;
    PXHCI_SLOT Slot;
    LIST_ENTRY Link;
    BOOLEAN Present;        /* the device is still attached */
    BOOLEAN Started;
    BOOLEAN ReportedMissing;
    DEVICE_POWER_STATE DevicePower;
    SYSTEM_POWER_STATE SystemPower;
};

/* ---------------------------------------------------------------------- */
/* Register access                                                        */
/* ---------------------------------------------------------------------- */

#define XHCI_CAP_RD32(f, o)         READ_REGISTER_ULONG((PULONG)((f)->CapBase + (o)))
#define XHCI_OP_RD32(f, o)          READ_REGISTER_ULONG((PULONG)((f)->OpBase + (o)))
#define XHCI_OP_WR32(f, o, v)       WRITE_REGISTER_ULONG((PULONG)((f)->OpBase + (o)), (v))
#define XHCI_RT_RD32(f, o)          READ_REGISTER_ULONG((PULONG)((f)->RtBase + (o)))
#define XHCI_RT_WR32(f, o, v)       WRITE_REGISTER_ULONG((PULONG)((f)->RtBase + (o)), (v))
#define XHCI_DB_WR32(f, db, v)      WRITE_REGISTER_ULONG((PULONG)((f)->DbBase + XHCI_DB(db)), (v))

/* 64-bit registers are written as two dwords, low first */
FORCEINLINE
VOID
XhciWrite64(_In_ PUCHAR Base, _In_ ULONG Offset, _In_ ULONGLONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Base + Offset), (ULONG)(Value & 0xFFFFFFFFULL));
    WRITE_REGISTER_ULONG((PULONG)(Base + Offset + 4), (ULONG)(Value >> 32));
}

#define XHCI_OP_WR64(f, o, v)       XhciWrite64((f)->OpBase, (o), (v))
#define XHCI_RT_WR64(f, o, v)       XhciWrite64((f)->RtBase, (o), (v))

#define XHCI_PORTSC_RD(f, n)        XHCI_OP_RD32((f), XHCI_OP_PORTSC(n))
#define XHCI_PORTSC_WR(f, n, v)     XHCI_OP_WR32((f), XHCI_OP_PORTSC(n), (v))

#define XHCI_IR0                    XHCI_RT_IR_BASE(0)

/* ---------------------------------------------------------------------- */
/* mem.c                                                                  */
/* ---------------------------------------------------------------------- */

NTSTATUS
XhciDmaAlloc(
    _Out_ PXHCI_DMA Dma,
    _In_ SIZE_T Size,
    _In_ MEMORY_CACHING_TYPE Cache,
    _In_ ULONG BoundaryBytes);

VOID
XhciDmaFree(
    _Inout_ PXHCI_DMA Dma);

VOID XhciBouncePoolInit(_In_ PXHCI_FDO Fdo);
VOID XhciBouncePoolFree(_In_ PXHCI_FDO Fdo);
PXHCI_BOUNCE XhciBounceGet(_In_ PXHCI_FDO Fdo, _In_ ULONG Length);
VOID XhciBouncePut(_In_ PXHCI_FDO Fdo, _In_ PXHCI_BOUNCE Bounce);

/* ---------------------------------------------------------------------- */
/* ring.c                                                                 */
/* ---------------------------------------------------------------------- */

NTSTATUS XhciRingInit(_Out_ PXHCI_RING Ring);
VOID XhciRingReset(_Inout_ PXHCI_RING Ring);
VOID XhciRingFree(_Inout_ PXHCI_RING Ring);
ULONG XhciRingFreeSlots(_In_ PXHCI_RING Ring);
ULONGLONG XhciRingEnqueuePa(_In_ PXHCI_RING Ring);

BOOLEAN
XhciRingEnqueue(
    _Inout_ PXHCI_RING Ring,
    _In_reads_(Count) const XHCI_TRB *Trbs,
    _In_ ULONG Count,
    _Out_writes_opt_(Count) ULONGLONG *PaOut);

VOID
XhciRingSetDequeueAfter(
    _Inout_ PXHCI_RING Ring,
    _In_ ULONGLONG Pa);

NTSTATUS
XhciCommand(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_TRB Trb,
    _Out_ PXHCI_CMD_RESULT Result);

NTSTATUS
XhciCommandTimeout(
    _In_ PXHCI_FDO Fdo,
    _In_ PXHCI_TRB Trb,
    _Out_ PXHCI_CMD_RESULT Result,
    _In_ ULONG TimeoutMs);

/* ---------------------------------------------------------------------- */
/* hw.c                                                                   */
/* ---------------------------------------------------------------------- */

NTSTATUS XhciHwStart(_In_ PXHCI_FDO Fdo);
VOID XhciHwStop(_In_ PXHCI_FDO Fdo);
VOID XhciEnablePolling(_In_ PXHCI_FDO Fdo);
VOID XhciDisconnectMessageInterrupt(_In_ PXHCI_FDO Fdo);
VOID XhciDelayMs(_In_ ULONG Milliseconds);

/* ---------------------------------------------------------------------- */
/* event.c                                                                */
/* ---------------------------------------------------------------------- */

BOOLEAN NTAPI XhciIsr(_In_ PKINTERRUPT Interrupt, _In_ PVOID Context);
VOID NTAPI XhciIntDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2);
VOID NTAPI XhciPollDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2);
VOID XhciProcessEvents(_In_ PXHCI_FDO Fdo);
VOID NTAPI XhciWatchdogDpc(_In_ PKDPC Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2);
VOID XhciWatchdogStart(_In_ PXHCI_FDO Fdo);
VOID XhciWatchdogStop(_In_ PXHCI_FDO Fdo);
BOOLEAN XhciPumpEvents(_In_ PXHCI_FDO Fdo);
NTSTATUS XhciWaitEvent(_In_ PXHCI_FDO Fdo, _In_ PKEVENT Event, _In_ ULONG TimeoutMs);
VOID XhciEnumStage(_In_ PXHCI_FDO Fdo, _In_ ULONG Port, _In_z_ PCSTR Stage, _In_ ULONG Arg);

/* ---------------------------------------------------------------------- */
/* port.c                                                                 */
/* ---------------------------------------------------------------------- */

VOID XhciRequestWork(_In_ PXHCI_FDO Fdo);
VOID XhciScanPorts(_In_ PXHCI_FDO Fdo);

/* ---------------------------------------------------------------------- */
/* slot.c                                                                 */
/* ---------------------------------------------------------------------- */

NTSTATUS XhciSlotCreate(_In_ PXHCI_FDO Fdo, _In_ PXHCI_PORT Port, _In_ ULONG Speed,
                        _Out_ PXHCI_SLOT *OutSlot);
VOID XhciSlotDestroy(_In_ PXHCI_SLOT Slot);
VOID XhciSlotReference(_In_ PXHCI_SLOT Slot);
VOID XhciSlotRelease(_In_ PXHCI_SLOT Slot);

NTSTATUS XhciSlotSelectConfiguration(_In_ PXHCI_SLOT Slot, _Inout_ PURB Urb);
NTSTATUS XhciSlotSelectInterface(_In_ PXHCI_SLOT Slot, _Inout_ PURB Urb);
NTSTATUS XhciEndpointFlush(_In_ PXHCI_ENDPOINT Ep, _In_ USBD_STATUS Status);
VOID XhciEndpointDrain(_In_ PXHCI_ENDPOINT Ep, _In_ USBD_STATUS Status);
VOID XhciFlushRequestedEndpoints(_In_ PXHCI_FDO Fdo);

/* ---------------------------------------------------------------------- */
/* xfer.c                                                                 */
/* ---------------------------------------------------------------------- */

PXHCI_TRANSFER XhciTransferAlloc(_In_ PXHCI_ENDPOINT Ep);
VOID XhciTransferFree(_In_ PXHCI_TRANSFER Tr);

NTSTATUS
XhciTransferSetupBuffer(
    _Inout_ PXHCI_TRANSFER Tr,
    _In_opt_ PVOID UserBuffer,
    _In_ ULONG Length,
    _In_ BOOLEAN DirIn);

NTSTATUS XhciTransferQueue(_Inout_ PXHCI_TRANSFER Tr);
NTSTATUS XhciTransferStartIrp(_Inout_ PXHCI_TRANSFER Tr, _In_ PIRP Irp);
VOID XhciHandleTransferEvent(_In_ PXHCI_FDO Fdo, _In_ PXHCI_TRB Event, _Inout_ PLIST_ENTRY DoneList);
VOID XhciFinishTransfer(_In_ PXHCI_TRANSFER Tr);
USBD_STATUS XhciCompletionCodeToUsbd(_In_ ULONG Code);

NTSTATUS
XhciControlSync(
    _In_ PXHCI_SLOT Slot,
    _In_ UCHAR RequestType,
    _In_ UCHAR Request,
    _In_ USHORT Value,
    _In_ USHORT Index,
    _In_ USHORT Length,
    _Inout_opt_ PVOID Buffer,
    _Out_opt_ PULONG Actual);

/* ---------------------------------------------------------------------- */
/* urb.c                                                                  */
/* ---------------------------------------------------------------------- */

NTSTATUS XhciSubmitUrb(_In_ PXHCI_PDO Pdo, _In_ PIRP Irp);

/* ---------------------------------------------------------------------- */
/* pdo.c                                                                  */
/* ---------------------------------------------------------------------- */

NTSTATUS XhciCreateChildPdo(_In_ PXHCI_FDO Fdo, _In_ PXHCI_SLOT Slot);
VOID XhciMarkPdoMissing(_In_ PXHCI_SLOT Slot);
VOID XhciPdoDelete(_In_ PXHCI_PDO Pdo);
NTSTATUS XhciPdoDispatchPnp(_In_ PXHCI_PDO Pdo, _In_ PIRP Irp);
NTSTATUS XhciPdoDispatchInternalIoctl(_In_ PXHCI_PDO Pdo, _In_ PIRP Irp);
NTSTATUS XhciPdoDispatchPower(_In_ PXHCI_PDO Pdo, _In_ PIRP Irp);

/* ---------------------------------------------------------------------- */
/* usbxhci.c                                                              */
/* ---------------------------------------------------------------------- */

NTSTATUS XhciFdoQueryBusRelations(_In_ PXHCI_FDO Fdo, _In_ PIRP Irp);
NTSTATUS XhciCompleteIrp(_In_ PIRP Irp, _In_ NTSTATUS Status, _In_ ULONG_PTR Information);

#endif /* USBXHCI_H__ */
