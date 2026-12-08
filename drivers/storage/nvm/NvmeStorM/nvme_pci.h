/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     PCI identification and register window mapping
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_PCI_H_
#define _NVME_PCI_H_

/*
 * Check that the PCI function is an NVMe controller, enable memory decoding
 * and bus mastering, and map the register window into E->Regs/RegsLength.
 *
 * Returns SP_RETURN_FOUND, SP_RETURN_NOT_FOUND (not an NVMe device) or
 * SP_RETURN_ERROR (NVMe device that could not be mapped).
 */
ULONG NvmePciMap(PNVME_EXT E, PPORT_CONFIGURATION_INFORMATION Config);

/* Release the register window mapped by NvmePciMap. */
VOID NvmePciUnmap(PNVME_EXT E);

/* Pick up an MSI or MSI-X vector the port driver set up, clears Polled if so. */
VOID NvmePciCheckMessageInterrupt(PNVME_EXT E);

#endif
