/*
 * PROJECT:     NocturnalOS Display Driver Model
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Hardware kernel mode drivers <-> the GPU scheduler of dxgkrnl
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include <d3dkmddi.h>
#include <reactos/rddm/rxgkinterface.h>

/*
 * The model is the one of WDDM 1.x, cut down to what a first hardware
 * driver needs:
 *
 *  - The driver (KMD) owns the engines. dxgkrnl's GPU scheduler (VidSch)
 *    owns the queues: contexts, priorities, fences and timeout detection.
 *
 *  - VidSch hands one DMA buffer at a time to the driver with a submission
 *    fence id that grows by one per node (DxgkDdiSubmitCommand).
 *
 *  - The driver reports progress with a DXGKARGCB_NOTIFY_INTERRUPT_DATA
 *    (DxgkCbNotifyInterrupt): DXGK_INTERRUPT_DMA_COMPLETED with the last
 *    fence the node finished, DXGK_INTERRUPT_DMA_FAULTED when it hit an
 *    error. Then it asks for the scheduler DPC (DxgkCbQueueDpc), which
 *    retires the packets and feeds the node again.
 *
 *  - A packet that runs longer than TdrDelay gets the node reset
 *    (DxgkDdiResetEngine, engine level TDR of WDDM 1.2). The context it
 *    belonged to is lost, the others get their packets resubmitted.
 *
 * The driver opens \Device\DxgKrnl and sends IOCTL_RXGK_REGISTER_KMD as an
 * internal device control (METHOD_NEITHER, the buffer is the
 * RXGK_KMD_REGISTRATION) from kernel mode.
 *
 *  - Optionally the driver takes over the copy of the present (the blt of
 *    the shadow buffer of win32k to the scan out, DxgkDdiPresent of WDDM in
 *    its simplest form): BindPrimary, PresentBlt and UnbindPrimary.
 */

#define RXGK_KMD_INTERFACE_VERSION      0x00010001

#define IOCTL_RXGK_REGISTER_KMD \
    CTL_CODE(FILE_DEVICE_VIDEO, 0x8F1, METHOD_NEITHER, FILE_ANY_ACCESS)

#define RXGK_MAX_NODES                  4

/* What an engine is for */
typedef enum _RXGK_NODE_TYPE
{
    RxgkNodeSoftware = 0,       /* the processor plays the engine */
    RxgkNodeRender,             /* 3D, compute, everything (RCS) */
    RxgkNodeCopy,               /* blitter (BCS) */
    RxgkNodeVideoDecode,
    RxgkNodeVideoEnhance
} RXGK_NODE_TYPE;

typedef struct _RXGK_NODE_INFO
{
    RXGK_NODE_TYPE Type;
    ULONG MaxInFlight;          /* packets the node holds at once, at least 1 */
    WCHAR Name[16];
} RXGK_NODE_INFO, *PRXGK_NODE_INFO;

/* A DMA buffer, as the engine and the processor see it */
typedef struct _RXGK_DMA_BUFFER
{
    ULONGLONG GpuAddress;       /* where the engine fetches it from */
    ULONG Length;               /* bytes */
    ULONG Flags;                /* none defined, 0 */
    PVOID CpuAddress;           /* kernel view, the software node runs from it */
    PVOID DriverPrivate;        /* for whoever made the buffer */
} RXGK_DMA_BUFFER, *PRXGK_DMA_BUFFER;

/* DXGKARG_SUBMITCOMMAND of this model */
typedef struct _RXGK_SUBMIT_COMMAND
{
    UINT NodeOrdinal;
    UINT SubmissionFenceId;     /* never 0, one more than the last one of the node */
    RXGK_DMA_BUFFER DmaBuffer;
} RXGK_SUBMIT_COMMAND, *PRXGK_SUBMIT_COMMAND;

/*
 * Driver side. All three get the AdapterContext of the registration.
 *
 * SubmitCommand    DISPATCH_LEVEL, the scheduler lock is held: put the buffer
 *                  on the engine and return, never wait. STATUS_DEVICE_BUSY
 *                  means "full, try again after the next completion", any
 *                  other failure fails the packet.
 * ResetEngine      PASSIVE_LEVEL: the node hung. Stop it, drop everything it
 *                  holds past the last completed fence and get it ready for
 *                  new submissions. Nothing it dropped may run later.
 * QueryCurrentFence  IRQL <= DISPATCH_LEVEL, maybe with the scheduler lock
 *                  held: the last fence the node finished
 *                  (DxgkDdiQueryCurrentFence), used to catch lost interrupts.
 *                  A read of the status page, no locks.
 */
typedef NTSTATUS (NTAPI *PRXGK_KMD_SUBMIT_COMMAND)(_In_ PVOID AdapterContext,
                                                   _In_ const RXGK_SUBMIT_COMMAND *Submit);
typedef NTSTATUS (NTAPI *PRXGK_KMD_RESET_ENGINE)(_In_ PVOID AdapterContext,
                                                 _In_ UINT NodeOrdinal);
typedef UINT (NTAPI *PRXGK_KMD_QUERY_CURRENT_FENCE)(_In_ PVOID AdapterContext,
                                                    _In_ UINT NodeOrdinal);

/*
 * Present acceleration, optional: all three or none. dxgkrnl calls them one
 * at a time and never once StopAdapter has begun (it unbinds first).
 *
 * BindPrimary      IRQL <= APC_LEVEL, in the context of the caller of
 *                  AccelBindPrimary: map both surfaces of the primary for the
 *                  copy engine. A primary bound before is replaced. The
 *                  shadow pages stay locked until UnbindPrimary.
 *                  STATUS_NOT_SUPPORTED for what the engine cannot do,
 *                  STATUS_DEVICE_NOT_READY while the driver is still starting.
 * PresentBlt       IRQL <= APC_LEVEL: copy the rectangles (clipped to the
 *                  primary) from the shadow buffer to the scan out and return
 *                  once the engine is done with them. On any failure the
 *                  caller copies them itself.
 * UnbindPrimary    IRQL <= APC_LEVEL: wait for the engine, unmap, unlock.
 *                  Nothing bound is fine.
 */
typedef NTSTATUS (NTAPI *PRXGK_KMD_BIND_PRIMARY)(_In_ PVOID AdapterContext,
                                                 _In_ const RXGK_PRIMARY_DESC *Desc);
typedef NTSTATUS (NTAPI *PRXGK_KMD_PRESENT_BLT)(_In_ PVOID AdapterContext,
                                                _In_ ULONG Count,
                                                _In_reads_(Count) const RECTL *Rects);
typedef VOID (NTAPI *PRXGK_KMD_UNBIND_PRIMARY)(_In_ PVOID AdapterContext);

typedef struct _RXGK_KMD_FUNCTIONS
{
    ULONG Size;                 /* sizeof(RXGK_KMD_FUNCTIONS) */
    ULONG Version;              /* RXGK_KMD_INTERFACE_VERSION */
    PVOID AdapterContext;
    USHORT VendorId;
    USHORT DeviceId;
    ULONG NodeCount;
    RXGK_NODE_INFO Nodes[RXGK_MAX_NODES];
    WCHAR Description[64];
    PRXGK_KMD_SUBMIT_COMMAND SubmitCommand;
    PRXGK_KMD_RESET_ENGINE ResetEngine;
    PRXGK_KMD_QUERY_CURRENT_FENCE QueryCurrentFence;
    /* Optional, NULL without a copy engine for the present */
    PRXGK_KMD_BIND_PRIMARY BindPrimary;
    PRXGK_KMD_PRESENT_BLT PresentBlt;
    PRXGK_KMD_UNBIND_PRIMARY UnbindPrimary;
} RXGK_KMD_FUNCTIONS, *PRXGK_KMD_FUNCTIONS;

/*
 * How a kernel mode client learns that a packet retired. The scheduler fills
 * it in on submission, the memory belongs to the caller and must stay valid
 * until Event is set. Every packet retires: TDR takes care of the hung ones.
 */
typedef struct _RXGK_PACKET_COMPLETION
{
    KEVENT Event;               /* notification event, set when it retired */
    NTSTATUS Status;            /* STATUS_PENDING until then */
    UINT FenceId;               /* fence it ran under, 0 if it never ran */
    ULONG ResetCount;           /* resets of the node while it waited or ran */
    LARGE_INTEGER QueuedQpc;
    LARGE_INTEGER SubmittedQpc;
    LARGE_INTEGER CompletedQpc;
} RXGK_PACKET_COMPLETION, *PRXGK_PACKET_COMPLETION;

/*
 * Scheduler side, given back to the driver (the DxgkCb* of this model).
 *
 * NotifyInterrupt  any IRQL up to DIRQL, ISR safe
 * QueueDpc         any IRQL up to DIRQL, ISR safe
 * CreateContext    PASSIVE_LEVEL, Priority -7 (lowest) .. 7 (highest)
 * DestroyContext   PASSIVE_LEVEL, cancels what is queued, waits for the rest
 * SetContextPriority  IRQL <= DISPATCH_LEVEL
 * Submit           IRQL <= DISPATCH_LEVEL, Completion is optional
 * WaitForIdle      PASSIVE_LEVEL, 0 waits forever
 * StopAdapter      PASSIVE_LEVEL: cancels the queues and waits for the nodes
 *                  to drain. The driver keeps notifying until it returns,
 *                  after that the scheduler calls nothing of the driver.
 * CloseAdapter     PASSIVE_LEVEL, after the driver disconnected its interrupt
 *                  and flushed its DPCs: the handle is gone.
 */
typedef struct _RXGK_SCHEDULER_INTERFACE
{
    ULONG Size;                 /* sizeof(RXGK_SCHEDULER_INTERFACE) */
    ULONG Version;              /* RXGK_KMD_INTERFACE_VERSION */
    PVOID Adapter;              /* handle of the scheduler adapter */
    VOID (NTAPI *NotifyInterrupt)(_In_ PVOID Adapter, _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA *Data);
    BOOLEAN (NTAPI *QueueDpc)(_In_ PVOID Adapter);
    NTSTATUS (NTAPI *CreateContext)(_In_ PVOID Adapter, _In_ UINT NodeOrdinal,
                                    _In_ INT Priority, _Out_ PVOID *Context);
    VOID (NTAPI *DestroyContext)(_In_ PVOID Context);
    NTSTATUS (NTAPI *SetContextPriority)(_In_ PVOID Context, _In_ INT Priority);
    NTSTATUS (NTAPI *Submit)(_In_ PVOID Context, _In_ const RXGK_DMA_BUFFER *Buffer,
                             _Inout_opt_ PRXGK_PACKET_COMPLETION Completion);
    NTSTATUS (NTAPI *WaitForIdle)(_In_ PVOID Context, _In_ ULONG TimeoutMs);
    VOID (NTAPI *StopAdapter)(_In_ PVOID Adapter);
    VOID (NTAPI *CloseAdapter)(_In_ PVOID Adapter);
} RXGK_SCHEDULER_INTERFACE, *PRXGK_SCHEDULER_INTERFACE;

typedef struct _RXGK_KMD_REGISTRATION
{
    RXGK_KMD_FUNCTIONS Kmd;             /* in */
    RXGK_SCHEDULER_INTERFACE Scheduler; /* out */
} RXGK_KMD_REGISTRATION, *PRXGK_KMD_REGISTRATION;
