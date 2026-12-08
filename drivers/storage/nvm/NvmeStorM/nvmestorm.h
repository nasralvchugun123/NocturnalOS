/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Common definitions, driver structures and tunables
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVMESTORM_H_
#define _NVMESTORM_H_

#include <ntddk.h>
#include <srb.h>
#include <scsi.h>
#include <ntddscsi.h>

#ifndef SCSI_DMA64_MINIPORT_SUPPORTED
#define SCSI_DMA64_MINIPORT_SUPPORTED   0x01
#endif

/* ---- tunables ------------------------------------------------------------- */

#define NVME_PAGE_SIZE              4096UL
#define NVME_ALIGN_UP(x, a)         (((x) + ((a) - 1)) & ~((ULONG)(a) - 1))

#define NVME_MAX_NAMESPACES         8           /* ScsiPort scans LUN 0..7 */
#define NVME_ADMIN_DEPTH            32
#define NVME_IO_DEPTH               64
#define NVME_IO_DEPTH_MAX           NVME_IO_DEPTH
#define NVME_NO_CID                 0xFFFFFFFFUL

/* 512 KiB: a PRP list for it (at most 128 entries) fits in one slot */
#define NVME_MAX_XFER               0x80000UL
#define NVME_PRP_SLOT_SIZE          2048UL
#define NVME_PRP_SLOT_ENTRIES       (NVME_PRP_SLOT_SIZE / 8)

#define NVME_MIN_BAR_SIZE           0x1000UL
#define NVME_MIN_TIMEOUT_MS         5000UL
#define NVME_ADMIN_TIMEOUT_MS       5000UL
#define NVME_ADMIN_POLL_US          50UL
#define NVME_SHUTDOWN_WAIT_MS       5000UL
#define NVME_FLUSH_WAIT_MS          5000UL

#define NVME_TIMER_US               10000UL
#define NVME_WATCHDOG_MASK          0x3FUL
#define NVME_IO_TIMEOUT_SEC         30UL
#define NVME_IO_TIMEOUT_MIN_SEC     10UL
#define NVME_IO_TIMEOUT_MAX_SEC     600UL

#define NVME_POLL_SPIN_ROUNDS       40          /* polled mode: watch new commands for 200 us */
#define NVME_POLL_SPIN_US           5UL

#define NVME_FORCE_POLLED           0
#define NVME_SHUTDOWN_NOTIFY        1

/* ---- diagnostics ---------------------------------------------------------- */

#define NVME_ERR(...)               DbgPrint("NVMeStorm: " __VA_ARGS__)
#define NVME_INFO(...)              DbgPrint("NVMeStorm: " __VA_ARGS__)
#if DBG
#define NVME_TRACE(...)             DbgPrint("NVMeStorm: " __VA_ARGS__)
#else
#define NVME_TRACE(...)             ((void)0)
#endif

#define NvmeBarrier()               KeMemoryBarrier()

/* ---- PCI ------------------------------------------------------------------ */

#define NVME_PCI_CONFIGURATION      PCIConfiguration
#define NVME_PCI_CLASS_STORAGE      0x01
#define NVME_PCI_SUBCLASS_NVM       0x08
#define NVME_PCI_CMD_MEMORY         0x0002
#define NVME_PCI_CMD_BUSMASTER      0x0004
#define NVME_PCI_CMD_INTX_DISABLE   0x0400

/* ---- controller registers ------------------------------------------------- */

#define NVME_REG_CAP                0x00
#define NVME_REG_VS                 0x08
#define NVME_REG_INTMS              0x0C
#define NVME_REG_INTMC              0x10
#define NVME_REG_CC                 0x14
#define NVME_REG_CSTS               0x1C
#define NVME_REG_AQA                0x24
#define NVME_REG_ASQ                0x28
#define NVME_REG_ACQ                0x30
#define NVME_REG_DOORBELL           0x1000

#define NVME_CAP_MQES(c)            ((ULONG)((c) & 0xFFFF))
#define NVME_CAP_TO(c)              ((ULONG)(((c) >> 24) & 0xFF))
#define NVME_CAP_DSTRD(c)           ((ULONG)(((c) >> 32) & 0xF))
#define NVME_CAP_CSS(c)             ((ULONG)(((c) >> 37) & 0xFF))
#define NVME_CAP_MPSMIN(c)          ((ULONG)(((c) >> 48) & 0xF))
#define NVME_CAP_CSS_NVM            0x01

#define NVME_CC_EN                  0x00000001UL
#define NVME_CC_CSS_NVM             0x00000000UL
#define NVME_CC_MPS_4K              0x00000000UL
#define NVME_CC_AMS_RR              0x00000000UL
#define NVME_CC_SHN_MASK            0x0000C000UL
#define NVME_CC_SHN_NORMAL          0x00004000UL
#define NVME_CC_IOSQES              (6UL << 16)
#define NVME_CC_IOCQES              (4UL << 20)

#define NVME_CSTS_RDY               0x00000001UL
#define NVME_CSTS_CFS               0x00000002UL
#define NVME_CSTS_SHST_MASK         0x0000000CUL
#define NVME_CSTS_SHST_DONE         0x00000008UL

/* ---- commands ------------------------------------------------------------- */

#define NVME_ADMIN_CREATE_SQ        0x01
#define NVME_ADMIN_CREATE_CQ        0x05
#define NVME_ADMIN_IDENTIFY         0x06
#define NVME_ADMIN_SET_FEATURES     0x09

#define NVME_CMD_FLUSH              0x00
#define NVME_CMD_WRITE              0x01
#define NVME_CMD_READ               0x02
#define NVME_CMD_DSM                0x09

#define NVME_DSM_AD                 (1UL << 2)  /* deallocate */
#define NVME_DSM_RANGE_SIZE         16
/* The range list lives in the command's PRP slot, which never crosses a page */
#define NVME_DSM_MAX_RANGES         (NVME_PRP_SLOT_SIZE / NVME_DSM_RANGE_SIZE)

#define NVME_FEAT_NUM_QUEUES        0x07

#define NVME_CNS_NAMESPACE          0x00
#define NVME_CNS_CONTROLLER         0x01
#define NVME_CNS_ACTIVE_NSLIST      0x02

#define NVME_QUEUE_PHYS_CONTIG      0x00000001UL
#define NVME_CQ_IRQ_ENABLED         0x00000002UL

#define NVME_RW_PRACT               (1UL << 29)
#define NVME_RW_FUA                 (1UL << 30)

/* Identify Controller */
#define NVME_ID_CTRL_SN             4
#define NVME_ID_CTRL_MN             24
#define NVME_ID_CTRL_FR             64
#define NVME_ID_CTRL_MDTS           77
#define NVME_ID_CTRL_NN             516
#define NVME_ID_CTRL_ONCS           520
#define NVME_ID_CTRL_VWC            525

#define NVME_ONCS_DSM               0x0004

/* Identify Namespace */
#define NVME_ID_NS_NSZE             0
#define NVME_ID_NS_NLBAF            25
#define NVME_ID_NS_FLBAS            26
#define NVME_ID_NS_DPS              29
#define NVME_ID_NS_NGUID            104
#define NVME_ID_NS_EUI64            120
#define NVME_ID_NS_LBAF             128

/* completion status */
#define NVME_CQE_PHASE(st)          ((ULONG)((st) & 1))
#define NVME_CQE_SC(st)             ((ULONG)(((st) >> 1) & 0xFF))
#define NVME_CQE_SCT(st)            ((ULONG)(((st) >> 9) & 0x7))
#define NVME_CQE_OK(st)             ((((st) >> 1) & 0x7FF) == 0)

#define NVME_SCT_GENERIC            0
#define NVME_SCT_MEDIA              2

#define NVME_SC_INVALID_OPCODE      0x01
#define NVME_SC_INVALID_FIELD       0x02
#define NVME_SC_INTERNAL            0x06
#define NVME_SC_ABORT_REQUESTED     0x07
#define NVME_SC_ABORT_SQ_DELETED    0x08
#define NVME_SC_INVALID_NS          0x0B
#define NVME_SC_LBA_RANGE           0x80
#define NVME_SC_CAP_EXCEEDED        0x81
#define NVME_SC_NS_NOT_READY        0x82

#define NVME_SC_WRITE_FAULT         0x80
#define NVME_SC_UNRECOVERED_READ    0x81
#define NVME_SC_COMPARE_FAILED      0x85
#define NVME_SC_ACCESS_DENIED       0x86

/* ---- hardware structures -------------------------------------------------- */

typedef struct _NVME_COMMAND
{
    UCHAR Opcode;
    UCHAR Flags;
    USHORT Cid;
    ULONG Nsid;
    ULONGLONG Reserved;
    ULONGLONG Mptr;
    ULONGLONG Prp1;
    ULONGLONG Prp2;
    ULONG Cdw10;
    ULONG Cdw11;
    ULONG Cdw12;
    ULONG Cdw13;
    ULONG Cdw14;
    ULONG Cdw15;
} NVME_COMMAND, *PNVME_COMMAND;

typedef struct _NVME_COMPLETION
{
    ULONG Dw0;
    ULONG Dw1;
    USHORT SqHead;
    USHORT SqId;
    USHORT Cid;
    USHORT Status;
} NVME_COMPLETION, *PNVME_COMPLETION;

C_ASSERT(sizeof(NVME_COMMAND) == 64);
C_ASSERT(sizeof(NVME_COMPLETION) == 16);

/* ---- driver structures ---------------------------------------------------- */

typedef struct _NVME_EXT *PNVME_EXT;

typedef struct _NVME_CAPS
{
    ULONG Version;
    ULONG Mqes;
    ULONG DbStride;
    ULONG TimeoutMs;
    ULONG AdminDepth;
    ULONG IoDepth;
} NVME_CAPS;

typedef struct _NVME_CTRL_INFO
{
    UCHAR Serial[20];
    UCHAR Model[40];
    UCHAR Revision[8];
    UCHAR Product[16];
    UCHAR Vendor[8];
    ULONG NamespaceCount;
    ULONG MaxTransfer;
    BOOLEAN HasVwc;
    BOOLEAN HasDsm;
} NVME_CTRL_INFO, *PNVME_CTRL_INFO;

typedef struct _NVME_NS_INFO
{
    ULONG Nsid;
    ULONGLONG Blocks;
    ULONG BlockSize;
    UCHAR PiType;
    UCHAR Nguid[16];
    UCHAR Eui64[8];
    BOOLEAN HasNguid;
    BOOLEAN HasEui64;
} NVME_NS_INFO, *PNVME_NS_INFO;

typedef struct _NVME_QUEUE
{
    ULONG Qid;
    ULONG Depth;
    PNVME_COMMAND Sq;
    PNVME_COMPLETION Cq;
    ULONGLONG SqPhys;
    ULONGLONG CqPhys;
    ULONG SqDoorbell;
    ULONG CqDoorbell;
    ULONG SqTail;
    ULONG CqHead;
    ULONG Phase;
} NVME_QUEUE, *PNVME_QUEUE;

typedef struct _NVME_DMA
{
    PUCHAR Base;
    ULONGLONG BasePhys;
    ULONG Size;
    ULONG OffAdminSq;
    ULONG OffAdminCq;
    ULONG OffIoSq;
    ULONG OffIoCq;
    ULONG OffIdent;
    ULONG OffPrp;
    PUCHAR Ident;
    PUCHAR PrpBase;
} NVME_DMA, *PNVME_DMA;

typedef struct _NVME_SLOT
{
    PSCSI_REQUEST_BLOCK Srb;
    UCHAR Opcode;
    ULONG Deadline;
} NVME_SLOT;

typedef struct _NVME_STATS
{
    ULONG Reads;
    ULONG Writes;
    ULONG Flushes;
    ULONG Trims;
    ULONG Errors;
    ULONG Resets;
    ULONG Timeouts;
    ULONG IsrReaped;
    ULONG TimerReaped;
} NVME_STATS;

typedef struct _NVME_EXT
{
    PUCHAR Regs;
    ULONG RegsLength;
    ULONG PciBus;
    ULONG PciSlot;

    NVME_CAPS Caps;
    NVME_CTRL_INFO Ctrl;
    NVME_NS_INFO Ns[NVME_MAX_NAMESPACES];
    ULONG NsCount;

    NVME_DMA Dma;
    NVME_QUEUE AdminQ;
    NVME_QUEUE IoQ;
    ULONG AdminCid;

    ULONG IoSlots;
    NVME_SLOT Slot[NVME_IO_DEPTH_MAX];
    ULONG NextCid;
    ULONG Active;
    ULONG NeedNextMask;

    BOOLEAN Started;
    BOOLEAN Polled;
    BOOLEAN MsiX;           /* INTMS/INTMC are off limits then */
    BOOLEAN TimerArmed;
    BOOLEAN ShutdownDone;
    ULONG Ticks;
    ULONG ShutdownMask;

    NVME_STATS Stats;
} NVME_EXT;

/* ---- component interfaces ------------------------------------------------- */

#include "nvme_util.h"
#include "nvme_regs.h"
#include "nvme_queue.h"
#include "nvme_dma.h"
#include "nvme_prp.h"
#include "nvme_pci.h"
#include "nvme_admin.h"
#include "nvme_ident.h"
#include "nvme_ctrl.h"
#include "nvme_sense.h"
#include "nvme_io.h"
#include "nvme_flush.h"
#include "nvme_reset.h"
#include "nvme_timer.h"
#include "nvme_scsi.h"
#include "nvme_miniport.h"

#endif
