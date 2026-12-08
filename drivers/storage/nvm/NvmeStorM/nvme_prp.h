/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     PRP (physical region page) construction for data transfers
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_PRP_H_
#define _NVME_PRP_H_

/*
 * Describe Bytes of the SRB data buffer in Cmd->Prp1/Prp2, using the PRP list
 * slot of command id Cid when more than two pages are needed.
 * Returns FALSE when the buffer cannot be described (unaligned, too large,
 * or the physical address could not be resolved).
 */
BOOLEAN NvmePrpBuild(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb, ULONG Cid, ULONG Bytes, PNVME_COMMAND Cmd);

#endif
