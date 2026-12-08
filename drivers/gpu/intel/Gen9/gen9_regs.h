/*
 * PROJECT:     NocturnalOS Intel Gen9 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Registers, page table formats and commands of the Gen9 GT
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/*
 * Sources: the Intel Open Source Graphics Programmer's Reference Manuals for
 * Kaby Lake / Coffee Lake (Vol 2c registers, Vol 2a commands, Vol 5 memory
 * views, Vol 7 render engine: execlists and the logical ring context) and the
 * values the i915 driver of Linux uses for the same hardware, which are named
 * in the comments where they differ in name only.
 *
 * All register offsets are from the start of GTTMMADR (PCI BAR 0).
 */

/* MASKED REGISTERS ***********************************************************/

/* The upper 16 bits select which of the lower 16 bits a write changes */
#define GEN9_MASKED_ENABLE(a)               ((((ULONG)(a)) << 16) | (a))
#define GEN9_MASKED_DISABLE(a)              (((ULONG)(a)) << 16)
#define GEN9_MASKED_FIELD(Mask, Value)      ((((ULONG)(Mask)) << 16) | (Value))

/* PCI CONFIGURATION SPACE OF DEVICE 0:2.0 ************************************/

#define GEN9_PCI_BAR0                       0x10        /* GTTMMADR, 64 bit */
#define GEN9_PCI_BAR2                       0x18        /* GMADR, the aperture: a CPU window onto the GGTT */
#define GEN9_PCI_GGC                        0x50        /* SNB_GMCH_CTRL, 16 bits */
#define   GEN9_GGC_GGMS_SHIFT               6           /* GTT size: 0, 2, 4 or 8 MB of PTEs */
#define   GEN9_GGC_GGMS_MASK                0x3
#define   GEN9_GGC_GMS_SHIFT                8           /* stolen memory size */
#define   GEN9_GGC_GMS_MASK                 0xFF
#define GEN9_PCI_BDSM                       0x5C        /* INTEL_BSM, base of stolen memory */
#define   GEN9_BDSM_MASK                    0xFFF00000

/* BAR 0, GTTMMADR: 16 MB, the registers in the lower half, the GGTT in the upper */
#define GEN9_GTTMMADR_SIZE                  0x01000000
#define GEN9_MMIO_SIZE                      0x00200000
#define GEN9_GTT_OFFSET                     0x00800000

/* FORCEWAKE ******************************************************************/

/* The GT power wells sleep (RC6) unless something holds them awake */
#define GEN9_FORCEWAKE_RENDER               0xA278
#define GEN9_FORCEWAKE_ACK_RENDER           0x0D84
#define GEN9_FORCEWAKE_GT                   0xA188      /* blitter and the rest of the GT */
#define GEN9_FORCEWAKE_ACK_GT               0x130044
#define GEN9_FORCEWAKE_MEDIA                0xA270
#define GEN9_FORCEWAKE_ACK_MEDIA            0x0D88
#define   GEN9_FORCEWAKE_KERNEL             (1 << 0)
#define   GEN9_FORCEWAKE_KERNEL_FALLBACK    (1 << 15)
#define GEN9_FORCEWAKE_ACK_TIMEOUT_US       50000

/* RESET **********************************************************************/

#define GEN9_GDRST                          0x941C
#define   GEN9_GRDOM_FULL                   (1 << 0)
#define   GEN9_GRDOM_RENDER                 (1 << 1)
#define   GEN9_GRDOM_MEDIA                  (1 << 2)
#define   GEN9_GRDOM_BLT                    (1 << 3)
#define   GEN9_GRDOM_VECS                   (1 << 4)

/* INTERRUPTS *****************************************************************/

#define GEN9_MASTER_IRQ                     0x44200
#define   GEN9_MASTER_IRQ_CONTROL           (1u << 31)
#define   GEN9_MASTER_GT_RCS                (1 << 0)
#define   GEN9_MASTER_GT_BCS                (1 << 1)
#define   GEN9_MASTER_GT_VCS0               (1 << 2)
#define   GEN9_MASTER_GT_VCS1               (1 << 3)
#define   GEN9_MASTER_GT_PM                 (1 << 4)
#define   GEN9_MASTER_GT_GUC                (1 << 5)
#define   GEN9_MASTER_GT_VECS               (1 << 6)
#define   GEN9_MASTER_GT_ALL                0x7F

/* Four GT interrupt banks: 0 RCS|BCS, 1 VCS0|VCS1, 2 PM|GuC, 3 VECS */
#define GEN9_GT_ISR(n)                      (0x44300 + 0x10 * (n))
#define GEN9_GT_IMR(n)                      (0x44304 + 0x10 * (n))
#define GEN9_GT_IIR(n)                      (0x44308 + 0x10 * (n))
#define GEN9_GT_IER(n)                      (0x4430C + 0x10 * (n))
#define GEN9_RCS_IRQ_SHIFT                  0
#define GEN9_BCS_IRQ_SHIFT                  16

/* Bits of one engine, in its half of a bank and in its RING_IMR */
#define GEN9_GT_RENDER_USER_INTERRUPT       (1 << 0)
#define GEN9_GT_CS_MASTER_ERROR_INTERRUPT   (1 << 3)
#define GEN9_GT_CONTEXT_SWITCH_INTERRUPT    (1 << 8)
#define GEN9_ENGINE_IRQS                    (GEN9_GT_RENDER_USER_INTERRUPT | \
                                             GEN9_GT_CS_MASTER_ERROR_INTERRUPT | \
                                             GEN9_GT_CONTEXT_SWITCH_INTERRUPT)

/* ENGINES ********************************************************************/

#define GEN9_RENDER_RING_BASE               0x02000     /* RCS */
#define GEN9_BLT_RING_BASE                  0x22000     /* BCS */
#define GEN9_BSD_RING_BASE                  0x12000     /* VCS, not driven here */
#define GEN9_VEBOX_RING_BASE                0x1A000     /* VECS, not driven here */

#define GEN9_RING_TAIL(b)                   ((b) + 0x30)
#define GEN9_RING_HEAD(b)                   ((b) + 0x34)
#define GEN9_RING_START(b)                  ((b) + 0x38)
#define GEN9_RING_CTL(b)                    ((b) + 0x3C)
#define   GEN9_RING_CTL_SIZE(Size)          ((Size) - PAGE_SIZE)
#define   GEN9_RING_VALID                   0x00000001
#define GEN9_RING_ACTHD_UDW(b)              ((b) + 0x5C)
#define GEN9_RING_IPEHR(b)                  ((b) + 0x68)
#define GEN9_RING_INSTDONE(b)               ((b) + 0x6C)
#define GEN9_RING_ACTHD(b)                  ((b) + 0x74)
#define GEN9_RING_HWS_PGA(b)                ((b) + 0x80)
#define GEN9_RING_HWSTAM(b)                 ((b) + 0x98)
#define GEN9_RING_MI_MODE(b)                ((b) + 0x9C)
#define   GEN9_MI_MODE_STOP_RING            (1 << 8)
#define   GEN9_MI_MODE_IDLE                 (1 << 9)
#define GEN9_RING_IMR(b)                    ((b) + 0xA8)
#define GEN9_RING_EIR(b)                    ((b) + 0xB0)
#define GEN9_RING_EMR(b)                    ((b) + 0xB4)
#define GEN9_RING_ESR(b)                    ((b) + 0xB8)
#define   GEN9_ERROR_INSTRUCTION            (1 << 0)
#define GEN9_RING_RESET_CTL(b)              ((b) + 0xD0)
#define   GEN9_RESET_CTL_REQUEST_RESET      (1 << 0)
#define   GEN9_RESET_CTL_READY_TO_RESET     (1 << 1)
#define   GEN9_RESET_CTL_CAT_ERROR          (1 << 2)
#define GEN9_RING_BBSTATE(b)                ((b) + 0x110)
#define   GEN9_RING_BB_PPGTT                (1 << 5)
#define GEN9_RING_SBBADDR(b)                ((b) + 0x114)
#define GEN9_RING_SBBSTATE(b)               ((b) + 0x118)
#define GEN9_RING_SBBADDR_UDW(b)            ((b) + 0x11C)
#define GEN9_RING_BBADDR(b)                 ((b) + 0x140)
#define GEN9_RING_BBADDR_UDW(b)             ((b) + 0x168)
#define GEN9_RING_BB_PER_CTX_PTR(b)         ((b) + 0x1C0)
#define GEN9_RING_INDIRECT_CTX(b)           ((b) + 0x1C4)
#define GEN9_RING_INDIRECT_CTX_OFFSET(b)    ((b) + 0x1C8)
#define GEN9_RING_ELSP(b)                   ((b) + 0x230)
#define GEN9_RING_EXECLIST_STATUS_LO(b)     ((b) + 0x234)
#define GEN9_RING_EXECLIST_STATUS_HI(b)     ((b) + 0x238)
#define GEN9_RING_CONTEXT_CONTROL(b)        ((b) + 0x244)
#define   GEN9_CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT  (1 << 0)
#define   GEN9_CTX_CTRL_RS_CTX_ENABLE               (1 << 1)
#define   GEN9_CTX_CTRL_ENGINE_CTX_SAVE_INHIBIT     (1 << 2)
#define   GEN9_CTX_CTRL_INHIBIT_SYN_CTX_SWITCH      (1 << 3)
#define GEN9_RING_PDP_LDW(b, n)             ((b) + 0x270 + (n) * 8)
#define GEN9_RING_PDP_UDW(b, n)             ((b) + 0x270 + (n) * 8 + 4)
#define GEN9_RING_MODE(b)                   ((b) + 0x29C)   /* RING_MODE_GEN7 */
#define   GEN9_GFX_RUN_LIST_ENABLE          (1 << 15)
#define GEN9_RING_CONTEXT_STATUS_BUF_LO(b, i)   ((b) + 0x370 + (i) * 8)
#define GEN9_RING_CONTEXT_STATUS_BUF_HI(b, i)   ((b) + 0x370 + (i) * 8 + 4)
#define GEN9_RING_CONTEXT_STATUS_PTR(b)     ((b) + 0x3A0)
#define   GEN9_CSB_ENTRIES                  6
#define   GEN9_CSB_PTR_MASK                 0x7
#define   GEN9_CSB_READ_PTR_MASK            (GEN9_CSB_PTR_MASK << 8)
#define   GEN9_CSB_WRITE_PTR_MASK           (GEN9_CSB_PTR_MASK << 0)
#define GEN9_RING_CTX_TIMESTAMP(b)          ((b) + 0x3A8)

#define GEN9_R_PWR_CLK_STATE                0x20C8      /* render only */

/* EXECLISTS ******************************************************************/

/* Context status buffer events */
#define GEN9_CTX_STATUS_IDLE_ACTIVE         (1 << 0)
#define GEN9_CTX_STATUS_PREEMPTED           (1 << 1)
#define GEN9_CTX_STATUS_ELEMENT_SWITCH      (1 << 2)
#define GEN9_CTX_STATUS_ACTIVE_IDLE         (1 << 3)
#define GEN9_CTX_STATUS_COMPLETE            (1 << 4)
#define GEN9_CTX_STATUS_LITE_RESTORE        (1 << 15)

/* Context descriptor, what goes into an ELSP port */
#define GEN9_CTX_VALID                      (1 << 0)
#define GEN9_CTX_FORCE_PD_RESTORE           (1 << 1)
#define GEN9_CTX_FORCE_RESTORE              (1 << 2)
#define GEN9_CTX_ADDRESSING_MODE_SHIFT      3
#define   GEN9_CTX_LEGACY_32B               1           /* INTEL_LEGACY_32B_CONTEXT: 4 PDPs */
#define GEN9_CTX_PRIVILEGE                  (1 << 8)
#define GEN9_CTX_ID_SHIFT                   32
#define GEN9_CTX_ID_WIDTH                   21

/* Logical ring context: page 0 is the per-process HWSP, the registers follow */
#define GEN9_LRC_PPHWSP_PN                  0
#define GEN9_LRC_STATE_PN                   1
#define GEN9_LRC_PPHWSP_SCRATCH_ADDR        (0x34 * sizeof(ULONG))
#define GEN9_LR_CONTEXT_RENDER_SIZE         (22 * PAGE_SIZE)
#define GEN9_LR_CONTEXT_OTHER_SIZE          (2 * PAGE_SIZE)

/* Dword offsets in the register state page, each register is followed by its value */
#define GEN9_CTX_LRI_HEADER_0               0x01
#define GEN9_CTX_CONTEXT_CONTROL            0x02
#define GEN9_CTX_RING_HEAD                  0x04
#define GEN9_CTX_RING_TAIL                  0x06
#define GEN9_CTX_RING_START                 0x08
#define GEN9_CTX_RING_CTL                   0x0A
#define GEN9_CTX_BB_HEAD_U                  0x0C
#define GEN9_CTX_BB_HEAD_L                  0x0E
#define GEN9_CTX_BB_STATE                   0x10
#define GEN9_CTX_SECOND_BB_HEAD_U           0x12
#define GEN9_CTX_SECOND_BB_HEAD_L           0x14
#define GEN9_CTX_SECOND_BB_STATE            0x16
#define GEN9_CTX_BB_PER_CTX_PTR             0x18
#define GEN9_CTX_INDIRECT_CTX               0x1A
#define GEN9_CTX_INDIRECT_CTX_OFFSET        0x1C
#define GEN9_CTX_LRI_HEADER_1               0x21
#define GEN9_CTX_TIMESTAMP                  0x22
#define GEN9_CTX_PDP3_UDW                   0x24
#define GEN9_CTX_PDP3_LDW                   0x26
#define GEN9_CTX_PDP2_UDW                   0x28
#define GEN9_CTX_PDP2_LDW                   0x2A
#define GEN9_CTX_PDP1_UDW                   0x2C
#define GEN9_CTX_PDP1_LDW                   0x2E
#define GEN9_CTX_PDP0_UDW                   0x30
#define GEN9_CTX_PDP0_LDW                   0x32
#define GEN9_CTX_LRI_HEADER_2               0x41
#define GEN9_CTX_R_PWR_CLK_STATE            0x42
#define GEN9_CTX_RCS_INDIRECT_CTX_OFFSET_DEFAULT    0x26

/* Hardware status page: dwords 0x00-0x1F belong to the hardware */
#define GEN9_HWS_CSB_BUF0_INDEX             0x10
#define GEN9_HWS_CSB_WRITE_INDEX            0x1F
#define GEN9_HWS_FENCE_INDEX                0x30        /* where the breadcrumbs go */

/* GTT ************************************************************************/

#define GEN9_GFX_FLSH_CNTL                  0x101008    /* GFX_FLSH_CNTL_GEN6 */
#define   GEN9_GFX_FLSH_CNTL_EN             (1 << 0)

/* Private PAT: what PAT/PCD/PWT of a PPGTT entry select */
#define GEN9_PRIVATE_PAT_LO                 0x40E0
#define GEN9_PRIVATE_PAT_HI                 0x40E4
#define GEN9_PPAT_UC                        (0 << 0)
#define GEN9_PPAT_WC                        (1 << 0)
#define GEN9_PPAT_WT                        (2 << 0)
#define GEN9_PPAT_WB                        (3 << 0)
#define GEN9_PPAT_ELLC_OVERRIDE             (0 << 2)
#define GEN9_PPAT_LLC                       (1 << 2)
#define GEN9_PPAT_LLCELLC                   (2 << 2)
#define GEN9_PPAT_LLCeLLC                   (3 << 2)
#define GEN9_PPAT_AGE(x)                    ((x) << 4)
#define GEN9_PPAT(i, x)                     ((ULONGLONG)(x) << ((i) * 8))

/* GGTT and PPGTT entries, 64 bits, address bits 38:12 */
#define GEN9_PAGE_PRESENT                   (1ULL << 0)
#define GEN9_PAGE_RW                        (1ULL << 1)
#define GEN9_PAGE_PWT                       (1ULL << 3)
#define GEN9_PAGE_PCD                       (1ULL << 4)
#define GEN9_PAGE_PAT                       (1ULL << 7)
#define GEN9_PTE_ADDRESS_MASK               0x0000007FFFFFF000ULL
#define GEN9_PPAT_CACHED                    GEN9_PAGE_PAT   /* PPAT 4: WB in LLC and eLLC */
#define GEN9_PPAT_CACHED_PDE                0               /* PPAT 0: WB in LLC */
#define GEN9_PPAT_UNCACHED                  (GEN9_PAGE_PWT | GEN9_PAGE_PCD) /* PPAT 3: UC, what scan out wants */
#define GEN9_PHYSICAL_LIMIT                 0x0000007FFFFFFFFFULL

#define GEN9_PDPES                          4           /* legacy 32 bit PPGTT: 4 x 1 GB */
#define GEN9_PDES                           512
#define GEN9_PTES                           512

/* DISPLAY, READ ONLY *********************************************************/

/* Where and what the firmware scans out, so the driver keeps away from it */
#define GEN9_PLANE_CTL_1(Pipe)              (0x70180 + (Pipe) * 0x1000)
#define   GEN9_PLANE_CTL_ENABLE             (1u << 31)
#define   GEN9_PLANE_CTL_TILED_MASK         (0x7 << 10) /* 0: linear */
#define GEN9_PLANE_STRIDE_1(Pipe)           (0x70188 + (Pipe) * 0x1000) /* 64 byte units when linear */
#define   GEN9_PLANE_STRIDE_MASK            0x3FF
#define GEN9_PLANE_SIZE_1(Pipe)             (0x70190 + (Pipe) * 0x1000) /* (h - 1) << 16 | (w - 1) */
#define GEN9_PLANE_SURF_1(Pipe)             (0x7019C + (Pipe) * 0x1000)
#define GEN9_PIPES                          3

/* COMMANDS *******************************************************************/

#define GEN9_MI_INSTR(Opcode, Flags)        (((ULONG)(Opcode) << 23) | (Flags))
#define GEN9_MI_NOOP                        GEN9_MI_INSTR(0x00, 0)
#define GEN9_MI_USER_INTERRUPT              GEN9_MI_INSTR(0x02, 0)
#define GEN9_MI_ARB_CHECK                   GEN9_MI_INSTR(0x05, 0)
#define GEN9_MI_ARB_ON_OFF                  GEN9_MI_INSTR(0x08, 0)
#define   GEN9_MI_ARB_ENABLE                (1 << 0)
#define   GEN9_MI_ARB_DISABLE               (0 << 0)
#define GEN9_MI_BATCH_BUFFER_END            GEN9_MI_INSTR(0x0A, 0)
#define GEN9_MI_STORE_DWORD_IMM             GEN9_MI_INSTR(0x20, 2)  /* 4 dwords, 64 bit address */
#define   GEN9_MI_USE_GGTT                  (1 << 22)
#define GEN9_MI_LOAD_REGISTER_IMM(n)        GEN9_MI_INSTR(0x22, 2 * (n) - 1)
#define   GEN9_MI_LRI_FORCE_POSTED          (1 << 12)
#define GEN9_MI_FLUSH_DW                    GEN9_MI_INSTR(0x26, 1)  /* + 1 for the 64 bit address */
#define   GEN9_MI_FLUSH_DW_USE_GTT          (1 << 2)
#define   GEN9_MI_FLUSH_DW_OP_STOREDW       (1 << 14)
#define   GEN9_MI_INVALIDATE_TLB            (1 << 18)
#define   GEN9_MI_FLUSH_DW_STORE_INDEX      (1 << 21)
#define GEN9_MI_BATCH_BUFFER_START          GEN9_MI_INSTR(0x31, 1)  /* 3 dwords */
#define   GEN9_MI_BATCH_PPGTT               (1 << 8)    /* clear: GGTT, a privileged batch */

#define GEN9_GFX_OP_PIPE_CONTROL(Length)    ((0x3u << 29) | (0x3 << 27) | (0x2 << 24) | ((Length) - 2))
#define   GEN9_PIPE_CONTROL_DEPTH_CACHE_FLUSH           (1 << 0)
#define   GEN9_PIPE_CONTROL_STATE_CACHE_INVALIDATE      (1 << 2)
#define   GEN9_PIPE_CONTROL_CONST_CACHE_INVALIDATE      (1 << 3)
#define   GEN9_PIPE_CONTROL_VF_CACHE_INVALIDATE         (1 << 4)
#define   GEN9_PIPE_CONTROL_DC_FLUSH_ENABLE             (1 << 5)
#define   GEN9_PIPE_CONTROL_FLUSH_ENABLE                (1 << 7)
#define   GEN9_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE    (1 << 10)
#define   GEN9_PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE (1 << 11)
#define   GEN9_PIPE_CONTROL_RENDER_TARGET_CACHE_FLUSH   (1 << 12)
#define   GEN9_PIPE_CONTROL_QW_WRITE                    (1 << 14)
#define   GEN9_PIPE_CONTROL_TLB_INVALIDATE              (1 << 18)
#define   GEN9_PIPE_CONTROL_CS_STALL                    (1 << 20)
#define   GEN9_PIPE_CONTROL_STORE_DATA_INDEX            (1 << 21)
#define   GEN9_PIPE_CONTROL_GLOBAL_GTT_IVB              (1 << 24)

/* 2D, blitter engine. Gen8+: 7 dwords for a color blt, 10 for a source copy */
#define GEN9_XY_COLOR_BLT_CMD               ((2u << 29) | (0x50 << 22))
#define GEN9_XY_SRC_COPY_BLT_CMD            ((2u << 29) | (0x53 << 22))
#define GEN9_XY_COLOR_BLT_DWORDS            7
#define GEN9_XY_SRC_COPY_BLT_DWORDS         10
#define   GEN9_BLT_SRC_TILED                (1 << 15)
#define   GEN9_BLT_DST_TILED                (1 << 11)
#define   GEN9_BLT_PITCH_MAX                0x7FFC      /* a signed 16 bit field, dword aligned */
#define   GEN9_BLT_COORD_MAX                0x7FFF
#define   GEN9_BLT_WRITE_A                  (2 << 20)
#define   GEN9_BLT_WRITE_RGB                (1 << 20)
#define   GEN9_BLT_WRITE_RGBA               (GEN9_BLT_WRITE_RGB | GEN9_BLT_WRITE_A)
#define   GEN9_BLT_DEPTH_32                 (3 << 24)
#define   GEN9_BLT_ROP_SRC_COPY             (0xCC << 16)
#define   GEN9_BLT_ROP_COLOR_COPY           (0xF0 << 16)
