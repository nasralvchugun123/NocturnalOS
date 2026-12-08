/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller-visible memory: allocation, layout and address translation
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_DMA_H_
#define _NVME_DMA_H_

/*
 * Allocate one physically contiguous block through the port driver, carve it
 * into admin SQ/CQ, I/O SQ/CQ, an Identify page and the per-command PRP list
 * slots, and bind AdminQ/IoQ to it. Caps.AdminDepth/IoDepth must be set and
 * the port configuration DMA fields must already be filled in.
 */
BOOLEAN NvmeDmaAttach(PNVME_EXT E, PPORT_CONFIGURATION_INFORMATION Config);

/* Physical address of a pointer inside the block. */
ULONGLONG NvmeDmaPhys(PNVME_EXT E, PVOID Ptr);

/* PRP list slot belonging to a command id. */
PULONGLONG NvmeDmaPrpSlot(PNVME_EXT E, ULONG Cid);

#endif
