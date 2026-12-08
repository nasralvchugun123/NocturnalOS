/*
 * PROJECT:     NocturnalOS USB xHCI Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     xHCI hardware definitions: registers, TRBs, contexts
 * COPYRIGHT:   Copyright 2026 nasralvchugun
 */

#ifndef XHCI_HW_H__
#define XHCI_HW_H__

/* ---------------------------------------------------------------------- */
/* Capability registers (offsets from the start of the MMIO BAR)          */
/* ---------------------------------------------------------------------- */

#define XHCI_CAP_CAPLENGTH          0x00    /* UCHAR  */
#define XHCI_CAP_HCIVERSION         0x02    /* USHORT */
#define XHCI_CAP_HCSPARAMS1         0x04
#define XHCI_CAP_HCSPARAMS2         0x08
#define XHCI_CAP_HCSPARAMS3         0x0C
#define XHCI_CAP_HCCPARAMS1         0x10
#define XHCI_CAP_DBOFF              0x14
#define XHCI_CAP_RTSOFF             0x18
#define XHCI_CAP_HCCPARAMS2         0x1C

#define XHCI_HCS1_MAX_SLOTS(x)      ((x) & 0xFF)
#define XHCI_HCS1_MAX_INTRS(x)      (((x) >> 8) & 0x7FF)
#define XHCI_HCS1_MAX_PORTS(x)      (((x) >> 24) & 0xFF)

#define XHCI_HCS2_ERST_MAX(x)       (((x) >> 4) & 0xF)
#define XHCI_HCS2_MAX_SCRATCH(x)    (((((x) >> 21) & 0x1F) << 5) | (((x) >> 27) & 0x1F))

#define XHCI_HCC1_AC64              (1UL << 0)
#define XHCI_HCC1_BNC               (1UL << 1)
#define XHCI_HCC1_CSZ               (1UL << 2)
#define XHCI_HCC1_PPC               (1UL << 3)
#define XHCI_HCC1_XECP(x)           (((x) >> 16) & 0xFFFF)

#define XHCI_DBOFF_MASK             0xFFFFFFFCUL
#define XHCI_RTSOFF_MASK            0xFFFFFFE0UL

/* ---------------------------------------------------------------------- */
/* Operational registers (offsets from CapBase + CAPLENGTH)               */
/* ---------------------------------------------------------------------- */

#define XHCI_OP_USBCMD              0x00
#define XHCI_OP_USBSTS              0x04
#define XHCI_OP_PAGESIZE            0x08
#define XHCI_OP_DNCTRL              0x14
#define XHCI_OP_CRCR                0x18    /* 64 bit */
#define XHCI_OP_DCBAAP              0x30    /* 64 bit */
#define XHCI_OP_CONFIG              0x38
#define XHCI_OP_PORT_BASE           0x400
#define XHCI_OP_PORTSC(n)           (XHCI_OP_PORT_BASE + 0x10 * ((n) - 1))
#define XHCI_OP_PORTPMSC(n)         (XHCI_OP_PORTSC(n) + 0x04)
#define XHCI_OP_PORTLI(n)           (XHCI_OP_PORTSC(n) + 0x08)

#define XHCI_CMD_RS                 (1UL << 0)
#define XHCI_CMD_HCRST              (1UL << 1)
#define XHCI_CMD_INTE               (1UL << 2)
#define XHCI_CMD_HSEE               (1UL << 3)
#define XHCI_CMD_LHCRST             (1UL << 7)
#define XHCI_CMD_CSS                (1UL << 8)
#define XHCI_CMD_CRS                (1UL << 9)
#define XHCI_CMD_EWE                (1UL << 10)

#define XHCI_STS_HCH                (1UL << 0)
#define XHCI_STS_HSE                (1UL << 2)
#define XHCI_STS_EINT               (1UL << 3)
#define XHCI_STS_PCD                (1UL << 4)
#define XHCI_STS_SSS                (1UL << 8)
#define XHCI_STS_RSS                (1UL << 9)
#define XHCI_STS_SRE                (1UL << 10)
#define XHCI_STS_CNR                (1UL << 11)
#define XHCI_STS_HCE                (1UL << 12)
#define XHCI_STS_RW1C_MASK          (XHCI_STS_HSE | XHCI_STS_EINT | XHCI_STS_PCD | XHCI_STS_SRE)

#define XHCI_CRCR_RCS               (1UL << 0)
#define XHCI_CRCR_CS                (1UL << 1)
#define XHCI_CRCR_CA                (1UL << 2)
#define XHCI_CRCR_CRR               (1UL << 3)

#define XHCI_CONFIG_MAXSLOTSEN(x)   ((x) & 0xFF)

/* ---------------------------------------------------------------------- */
/* Port status and control                                                */
/* ---------------------------------------------------------------------- */

#define XHCI_PORTSC_CCS             (1UL << 0)
#define XHCI_PORTSC_PED             (1UL << 1)
#define XHCI_PORTSC_OCA             (1UL << 3)
#define XHCI_PORTSC_PR              (1UL << 4)
#define XHCI_PORTSC_PLS_MASK        (0xFUL << 5)
#define XHCI_PORTSC_PLS_SHIFT       5
#define XHCI_PORTSC_PP              (1UL << 9)
#define XHCI_PORTSC_SPEED_MASK      (0xFUL << 10)
#define XHCI_PORTSC_SPEED_SHIFT     10
#define XHCI_PORTSC_LWS             (1UL << 16)
#define XHCI_PORTSC_CSC             (1UL << 17)
#define XHCI_PORTSC_PEC             (1UL << 18)
#define XHCI_PORTSC_WRC             (1UL << 19)
#define XHCI_PORTSC_OCC             (1UL << 20)
#define XHCI_PORTSC_PRC             (1UL << 21)
#define XHCI_PORTSC_PLC             (1UL << 22)
#define XHCI_PORTSC_CEC             (1UL << 23)
#define XHCI_PORTSC_CAS             (1UL << 24)
#define XHCI_PORTSC_WCE             (1UL << 25)
#define XHCI_PORTSC_WDE             (1UL << 26)
#define XHCI_PORTSC_WOE             (1UL << 27)
#define XHCI_PORTSC_DR              (1UL << 30)
#define XHCI_PORTSC_WPR             (1UL << 31)

#define XHCI_PORTSC_CHANGE_BITS     (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | XHCI_PORTSC_WRC | \
                                     XHCI_PORTSC_OCC | XHCI_PORTSC_PRC | XHCI_PORTSC_PLC | \
                                     XHCI_PORTSC_CEC)

/* Bits that must never be written back as read: RW1C, plus the RW1S reset bits */
#define XHCI_PORTSC_PRESERVE_MASK   (~(XHCI_PORTSC_PED | XHCI_PORTSC_CHANGE_BITS | \
                                       XHCI_PORTSC_PR | XHCI_PORTSC_WPR))

#define XHCI_PORTSC_GET_PLS(x)      (((x) & XHCI_PORTSC_PLS_MASK) >> XHCI_PORTSC_PLS_SHIFT)
#define XHCI_PORTSC_GET_SPEED(x)    (((x) & XHCI_PORTSC_SPEED_MASK) >> XHCI_PORTSC_SPEED_SHIFT)

#define XHCI_PLS_U0                 0
#define XHCI_PLS_U1                 1
#define XHCI_PLS_U2                 2
#define XHCI_PLS_U3                 3
#define XHCI_PLS_DISABLED           4
#define XHCI_PLS_RXDETECT           5
#define XHCI_PLS_INACTIVE           6
#define XHCI_PLS_POLLING            7
#define XHCI_PLS_RECOVERY           8
#define XHCI_PLS_HOTRESET           9
#define XHCI_PLS_COMPLIANCE         10
#define XHCI_PLS_TESTMODE           11
#define XHCI_PLS_RESUME             15

/* Default Protocol Speed ID values */
#define XHCI_SPEED_FULL             1
#define XHCI_SPEED_LOW              2
#define XHCI_SPEED_HIGH             3
#define XHCI_SPEED_SUPER            4
#define XHCI_SPEED_SUPER_PLUS       5

/* ---------------------------------------------------------------------- */
/* Runtime registers (offsets from CapBase + RTSOFF)                      */
/* ---------------------------------------------------------------------- */

#define XHCI_RT_MFINDEX             0x00
#define XHCI_RT_IR_BASE(n)          (0x20 + 0x20 * (n))
#define XHCI_IR_IMAN                0x00
#define XHCI_IR_IMOD                0x04
#define XHCI_IR_ERSTSZ              0x08
#define XHCI_IR_ERSTBA              0x10    /* 64 bit */
#define XHCI_IR_ERDP                0x18    /* 64 bit */

#define XHCI_IMAN_IP                (1UL << 0)
#define XHCI_IMAN_IE                (1UL << 1)
#define XHCI_ERDP_EHB               (1UL << 3)
#define XHCI_ERDP_PTR_MASK          (~0xFULL)

/* Doorbell array (offsets from CapBase + DBOFF) */
#define XHCI_DB(slot)               (4 * (slot))
#define XHCI_DB_CMD                 0
#define XHCI_DB_EP_TARGET(dci)      ((ULONG)(dci) & 0xFF)

/* ---------------------------------------------------------------------- */
/* Extended capabilities                                                  */
/* ---------------------------------------------------------------------- */

#define XHCI_EXTCAP_ID(x)           ((x) & 0xFF)
#define XHCI_EXTCAP_NEXT(x)         (((x) >> 8) & 0xFF)

#define XHCI_EXTCAP_LEGACY          1
#define XHCI_EXTCAP_PROTOCOL        2

#define XHCI_USBLEGSUP_BIOS_OWNED   (1UL << 16)
#define XHCI_USBLEGSUP_OS_OWNED     (1UL << 24)
#define XHCI_USBLEGCTLSTS           0x04
#define XHCI_LEGCTLSTS_DISABLE_SMI  ((0x3UL << 1) | (0xFFUL << 5) | (0x7UL << 17))
#define XHCI_LEGCTLSTS_SMI_EVENTS   (0x7UL << 29)

#define XHCI_PROTO_REV_MAJOR(dw0)   (((dw0) >> 24) & 0xFF)
#define XHCI_PROTO_REV_MINOR(dw0)   (((dw0) >> 16) & 0xFF)
#define XHCI_PROTO_PORT_OFFSET(dw2) ((dw2) & 0xFF)
#define XHCI_PROTO_PORT_COUNT(dw2)  (((dw2) >> 8) & 0xFF)
#define XHCI_PROTO_SLOT_TYPE(dw3)   ((dw3) & 0x1F)

/* ---------------------------------------------------------------------- */
/* Transfer Request Blocks                                                */
/* ---------------------------------------------------------------------- */

typedef struct _XHCI_TRB
{
    ULONGLONG Parameter;
    ULONG Status;
    ULONG Control;
} XHCI_TRB, *PXHCI_TRB;

C_ASSERT(sizeof(XHCI_TRB) == 16);

/* TRB types */
#define XHCI_TRB_NORMAL             1
#define XHCI_TRB_SETUP_STAGE        2
#define XHCI_TRB_DATA_STAGE         3
#define XHCI_TRB_STATUS_STAGE       4
#define XHCI_TRB_ISOCH              5
#define XHCI_TRB_LINK               6
#define XHCI_TRB_EVENT_DATA         7
#define XHCI_TRB_NOOP               8
#define XHCI_TRB_ENABLE_SLOT        9
#define XHCI_TRB_DISABLE_SLOT       10
#define XHCI_TRB_ADDRESS_DEVICE     11
#define XHCI_TRB_CONFIGURE_ENDPOINT 12
#define XHCI_TRB_EVALUATE_CONTEXT   13
#define XHCI_TRB_RESET_ENDPOINT     14
#define XHCI_TRB_STOP_ENDPOINT      15
#define XHCI_TRB_SET_TR_DEQUEUE     16
#define XHCI_TRB_RESET_DEVICE       17
#define XHCI_TRB_NOOP_CMD           23
#define XHCI_TRB_EV_TRANSFER        32
#define XHCI_TRB_EV_CMD_COMPLETION  33
#define XHCI_TRB_EV_PORT_STATUS     34
#define XHCI_TRB_EV_BANDWIDTH       35
#define XHCI_TRB_EV_DOORBELL        36
#define XHCI_TRB_EV_HOST_CONTROLLER 37
#define XHCI_TRB_EV_DEVICE_NOTIFY   38
#define XHCI_TRB_EV_MFINDEX_WRAP    39

/* TRB control dword */
#define XHCI_TRB_CYCLE              (1UL << 0)
#define XHCI_TRB_TC                 (1UL << 1)  /* Link: toggle cycle */
#define XHCI_TRB_ENT                (1UL << 1)
#define XHCI_TRB_ISP                (1UL << 2)
#define XHCI_TRB_NS                 (1UL << 3)
#define XHCI_TRB_CH                 (1UL << 4)
#define XHCI_TRB_IOC                (1UL << 5)
#define XHCI_TRB_IDT                (1UL << 6)
#define XHCI_TRB_BEI                (1UL << 9)
#define XHCI_TRB_BSR                (1UL << 9)  /* Address Device */
#define XHCI_TRB_DC                 (1UL << 9)  /* Configure Endpoint */
#define XHCI_TRB_DIR_IN             (1UL << 16)
#define XHCI_TRB_SP                 (1UL << 23) /* Stop Endpoint */

#define XHCI_TRB_TYPE(x)            (((ULONG)(x) & 0x3F) << 10)
#define XHCI_TRB_GET_TYPE(ctl)      (((ctl) >> 10) & 0x3F)
#define XHCI_TRB_TRT(x)             (((ULONG)(x) & 0x3) << 16)
#define XHCI_TRB_SLOT(x)            (((ULONG)(x) & 0xFF) << 24)
#define XHCI_TRB_EPID(x)            (((ULONG)(x) & 0x1F) << 16)
#define XHCI_TRB_SLOT_TYPE(x)       (((ULONG)(x) & 0x1F) << 16)

#define XHCI_TRT_NO_DATA            0
#define XHCI_TRT_OUT                2
#define XHCI_TRT_IN                 3

/* TRB status dword (transfer TRBs) */
#define XHCI_TRB_LEN(x)             ((ULONG)(x) & 0x1FFFF)
#define XHCI_TRB_TD_SIZE(x)         (((ULONG)(x) & 0x1F) << 17)

/* Event TRB decoding */
#define XHCI_EVT_CC(status)         (((status) >> 24) & 0xFF)
#define XHCI_EVT_RESIDUAL(status)   ((status) & 0xFFFFFF)
#define XHCI_EVT_SLOT(ctl)          (((ctl) >> 24) & 0xFF)
#define XHCI_EVT_EPID(ctl)          (((ctl) >> 16) & 0x1F)
#define XHCI_EVT_PORT(param)        ((ULONG)(((param) >> 24) & 0xFF))

/* Completion codes */
#define XHCI_CC_INVALID                 0
#define XHCI_CC_SUCCESS                 1
#define XHCI_CC_DATA_BUFFER_ERROR       2
#define XHCI_CC_BABBLE_DETECTED         3
#define XHCI_CC_USB_TRANSACTION_ERROR   4
#define XHCI_CC_TRB_ERROR               5
#define XHCI_CC_STALL_ERROR             6
#define XHCI_CC_RESOURCE_ERROR          7
#define XHCI_CC_BANDWIDTH_ERROR         8
#define XHCI_CC_NO_SLOTS_AVAILABLE      9
#define XHCI_CC_INVALID_STREAM_TYPE     10
#define XHCI_CC_SLOT_NOT_ENABLED        11
#define XHCI_CC_ENDPOINT_NOT_ENABLED    12
#define XHCI_CC_SHORT_PACKET            13
#define XHCI_CC_RING_UNDERRUN           14
#define XHCI_CC_RING_OVERRUN            15
#define XHCI_CC_VF_EVENT_RING_FULL      16
#define XHCI_CC_PARAMETER_ERROR         17
#define XHCI_CC_BANDWIDTH_OVERRUN       18
#define XHCI_CC_CONTEXT_STATE_ERROR     19
#define XHCI_CC_NO_PING_RESPONSE        20
#define XHCI_CC_EVENT_RING_FULL         21
#define XHCI_CC_INCOMPATIBLE_DEVICE     22
#define XHCI_CC_MISSED_SERVICE          23
#define XHCI_CC_COMMAND_RING_STOPPED    24
#define XHCI_CC_COMMAND_ABORTED         25
#define XHCI_CC_STOPPED                 26
#define XHCI_CC_STOPPED_LENGTH_INVALID  27
#define XHCI_CC_STOPPED_SHORT_PACKET    28
#define XHCI_CC_MAX_EXIT_LATENCY        29
#define XHCI_CC_ISOCH_BUFFER_OVERRUN    31
#define XHCI_CC_EVENT_LOST              32
#define XHCI_CC_UNDEFINED_ERROR         33
#define XHCI_CC_INVALID_STREAM_ID       34
#define XHCI_CC_SECONDARY_BANDWIDTH     35
#define XHCI_CC_SPLIT_TRANSACTION       36

/* Event Ring Segment Table entry */
typedef struct _XHCI_ERST_ENTRY
{
    ULONGLONG BaseAddress;
    ULONG Size;
    ULONG Reserved;
} XHCI_ERST_ENTRY, *PXHCI_ERST_ENTRY;

C_ASSERT(sizeof(XHCI_ERST_ENTRY) == 16);

/* ---------------------------------------------------------------------- */
/* Device contexts                                                        */
/*                                                                        */
/* Every context entry is 32 bytes, or 64 bytes when HCCPARAMS1.CSZ is    */
/* set. Entries are addressed through XHCI_CTX() with the runtime size.   */
/*   Input context : [0] control, [1] slot, [1 + DCI] endpoint            */
/*   Output context: [0] slot,    [DCI]     endpoint                      */
/* ---------------------------------------------------------------------- */

#define XHCI_CTX(base, index, csz)  ((PULONG)((PUCHAR)(base) + (SIZE_T)(index) * (csz)))

/* Input control context */
#define XHCI_ICC_DROP               0
#define XHCI_ICC_ADD                1
#define XHCI_ADD_FLAG(i)            (1UL << (i))

/* Slot context */
#define XHCI_SLOT0_ROUTE(x)         ((ULONG)(x) & 0xFFFFF)
#define XHCI_SLOT0_SPEED(x)         (((ULONG)(x) & 0xF) << 20)
#define XHCI_SLOT0_MTT              (1UL << 25)
#define XHCI_SLOT0_HUB              (1UL << 26)
#define XHCI_SLOT0_ENTRIES(x)       (((ULONG)(x) & 0x1F) << 27)
#define XHCI_SLOT0_GET_ENTRIES(x)   (((x) >> 27) & 0x1F)
#define XHCI_SLOT0_ENTRIES_MASK     (0x1FUL << 27)
#define XHCI_SLOT1_ROOT_PORT(x)     (((ULONG)(x) & 0xFF) << 16)
#define XHCI_SLOT1_NUM_PORTS(x)     (((ULONG)(x) & 0xFF) << 24)
#define XHCI_SLOT3_GET_ADDRESS(x)   ((x) & 0xFF)
#define XHCI_SLOT3_GET_STATE(x)     (((x) >> 27) & 0x1F)

#define XHCI_SLOT_STATE_DISABLED    0
#define XHCI_SLOT_STATE_DEFAULT     1
#define XHCI_SLOT_STATE_ADDRESSED   2
#define XHCI_SLOT_STATE_CONFIGURED  3

/* Endpoint context */
#define XHCI_EP0_GET_STATE(x)       ((x) & 0x7)
#define XHCI_EP0_MULT(x)            (((ULONG)(x) & 0x3) << 8)
#define XHCI_EP0_INTERVAL(x)        (((ULONG)(x) & 0xFF) << 16)
#define XHCI_EP1_CERR(x)            (((ULONG)(x) & 0x3) << 1)
#define XHCI_EP1_TYPE(x)            (((ULONG)(x) & 0x7) << 3)
#define XHCI_EP1_MAXBURST(x)        (((ULONG)(x) & 0xFF) << 8)
#define XHCI_EP1_MAXPKT(x)          (((ULONG)(x) & 0xFFFF) << 16)
#define XHCI_EP4_AVG_TRB_LEN(x)     ((ULONG)(x) & 0xFFFF)
#define XHCI_EP4_MAX_ESIT_LO(x)     (((ULONG)(x) & 0xFFFF) << 16)

#define XHCI_EP_STATE_DISABLED      0
#define XHCI_EP_STATE_RUNNING       1
#define XHCI_EP_STATE_HALTED        2
#define XHCI_EP_STATE_STOPPED       3
#define XHCI_EP_STATE_ERROR         4

#define XHCI_EP_TYPE_ISOCH_OUT      1
#define XHCI_EP_TYPE_BULK_OUT       2
#define XHCI_EP_TYPE_INT_OUT        3
#define XHCI_EP_TYPE_CONTROL        4
#define XHCI_EP_TYPE_ISOCH_IN       5
#define XHCI_EP_TYPE_BULK_IN        6
#define XHCI_EP_TYPE_INT_IN         7

/* Endpoint ID (device context index) from a USB endpoint address */
#define XHCI_DCI_FROM_ADDRESS(addr) \
    ((((addr) & 0x0F) == 0) ? 1 : ((((addr) & 0x0F) * 2) + (((addr) & 0x80) ? 1 : 0)))

#endif /* XHCI_HW_H__ */
