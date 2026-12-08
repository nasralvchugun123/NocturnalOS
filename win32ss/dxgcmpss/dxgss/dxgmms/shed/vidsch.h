/*
 * PROJECT:     NocturnalOS DirectX graphics kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     VidSch, the GPU scheduler of dxgmms2: declarations
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _VIDSCH_H_
#define _VIDSCH_H_

#define VIDSCH_TAG                  'sVxD'

/* Context priorities, as D3DKMTSetContextSchedulingPriority takes them */
#define VIDSCH_PRIORITY_MIN         (-7)
#define VIDSCH_PRIORITY_MAX         7
#define VIDSCH_BANDS                (VIDSCH_PRIORITY_MAX - VIDSCH_PRIORITY_MIN + 1)

/* Packets one context may put on the node in a row while others of its band wait */
#define VIDSCH_QUANTUM_PACKETS      4

/* A ready context that got nothing for this long goes ahead of higher bands once */
#define VIDSCH_STARVATION_MS        100

/* How often the watchdog looks at the nodes */
#define VIDSCH_WATCHDOG_MS          250

/* Defaults of the documented TDR values (HKLM\System\CurrentControlSet\Control\GraphicsDrivers) */
#define VIDSCH_TDR_LEVEL_OFF        0
#define VIDSCH_TDR_LEVEL_RECOVER    3
#define VIDSCH_TDR_DELAY_DEFAULT    2       /* TdrDelay, seconds */
#define VIDSCH_TDR_LIMIT_COUNT      5       /* TdrLimitCount */
#define VIDSCH_TDR_LIMIT_TIME       60      /* TdrLimitTime, seconds */

typedef struct _VIDSCH_ADAPTER VIDSCH_ADAPTER, *PVIDSCH_ADAPTER;
typedef struct _VIDSCH_CONTEXT VIDSCH_CONTEXT, *PVIDSCH_CONTEXT;

typedef struct _VIDSCH_CONFIG
{
    ULONG TdrLevel;
    ULONG TdrDelay;
    ULONG TdrLimitCount;
    ULONG TdrLimitTime;
} VIDSCH_CONFIG, *PVIDSCH_CONFIG;

extern VIDSCH_CONFIG VidSchConfig;
extern PVIDSCH_ADAPTER VidSchSoftwareAdapter;

/* dxgkrnl gets it through this: data is not imported */
PVIDSCH_ADAPTER VidSchGetSoftwareAdapter(VOID);

/* vidsch.c *******************************************************************/

NTSTATUS VidSchInitialize(VOID);

NTSTATUS
VidSchCreateAdapter(
    _In_ const RXGK_KMD_FUNCTIONS *Kmd,
    _Out_ PVIDSCH_ADAPTER *OutAdapter);

VOID VidSchStopAdapter(_In_ PVIDSCH_ADAPTER Adapter);
VOID VidSchCloseAdapter(_In_ PVIDSCH_ADAPTER Adapter);

NTSTATUS
VidSchCreateContext(
    _In_ PVIDSCH_ADAPTER Adapter,
    _In_ UINT NodeOrdinal,
    _In_ INT Priority,
    _Out_ PVIDSCH_CONTEXT *OutContext);

VOID VidSchDestroyContext(_In_ PVIDSCH_CONTEXT Context);
NTSTATUS VidSchSetContextPriority(_In_ PVIDSCH_CONTEXT Context, _In_ INT Priority);
INT VidSchGetContextPriority(_In_ PVIDSCH_CONTEXT Context);
NTSTATUS VidSchGetContextFault(_In_ PVIDSCH_CONTEXT Context);

NTSTATUS
VidSchSubmit(
    _In_ PVIDSCH_CONTEXT Context,
    _In_ const RXGK_DMA_BUFFER *Buffer,
    _Inout_opt_ PRXGK_PACKET_COMPLETION Completion);

NTSTATUS VidSchWaitForIdle(_In_ PVIDSCH_CONTEXT Context, _In_ ULONG TimeoutMs);

VOID VidSchNotifyInterrupt(_In_ PVIDSCH_ADAPTER Adapter, _In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA *Data);
BOOLEAN VidSchQueueDpc(_In_ PVIDSCH_ADAPTER Adapter);

/* IOCTL_RXGK_REGISTER_KMD */
NTSTATUS VidSchRegisterKmd(_Inout_ PRXGK_KMD_REGISTRATION Registration);

/* The copy engine of a hardware driver for the present of win32k */
ULONG NTAPI VidSchAccelQuery(VOID);
NTSTATUS NTAPI VidSchAccelBindPrimary(_In_ const RXGK_PRIMARY_DESC *Desc, _Out_ PULONG Generation);
NTSTATUS NTAPI VidSchAccelPresentBlt(_In_ ULONG Generation, _In_ ULONG Count,
                                     _In_reads_(Count) const RECTL *Rects);
VOID NTAPI VidSchAccelUnbindPrimary(_In_ ULONG Generation);

/* D3DKMTQueryStatistics: busy time of a node of that adapter, MAXULONG for the count only */
NTSTATUS VidSchQueryNodeTime(_In_ ULONG NodeIndex, _Out_ PULONG NodeCount, _Out_ PLONGLONG RunningTime,
                             _Out_writes_opt_(Chars) PWCHAR Description, _In_ ULONG Chars);

/* vidsch_sw.c: the software node ******************************************/

/*
 * The DMA buffer of the software node is an array of these, ended by
 * VIDSCH_SWOP_END or by the length of the buffer. Kernel addresses only:
 * nothing from user mode ever gets to the software node.
 */
typedef enum _VIDSCH_SWOP
{
    VIDSCH_SWOP_END = 0,
    VIDSCH_SWOP_NOP,
    VIDSCH_SWOP_STORE32,    /* *Dst = Value */
    VIDSCH_SWOP_FILL32,     /* Width x Height dwords at Dst, DstPitch bytes apart, = Value */
    VIDSCH_SWOP_COPY32,     /* Width x Height dwords from Src to Dst */
    VIDSCH_SWOP_LOG32,      /* Dst[(*Src)++] = Value, Src is a ULONG counter */
    VIDSCH_SWOP_BUSY        /* keeps the engine busy for Value milliseconds */
} VIDSCH_SWOP;

typedef struct _VIDSCH_SWCMD
{
    VIDSCH_SWOP Op;
    ULONG Value;
    ULONG Width;
    ULONG Height;
    LONG DstPitch;
    LONG SrcPitch;
    PVOID Dst;
    PVOID Src;
} VIDSCH_SWCMD, *PVIDSCH_SWCMD;

NTSTATUS VidSchSwInitialize(VOID);

#endif /* _VIDSCH_H_ */
