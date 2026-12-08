/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Identify Controller/Namespace parsing
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_IDENT_H_
#define _NVME_IDENT_H_

/* Fills E->Ctrl (strings, write cache, max transfer size). */
BOOLEAN NvmeIdentController(PNVME_EXT E);

/*
 * Builds E->Ns[] from the active namespace list (or NSID 1 when the
 * controller cannot report one). Unusable namespaces are skipped.
 * Returns TRUE when at least one namespace is usable.
 */
BOOLEAN NvmeIdentNamespaces(PNVME_EXT E);

/* Namespace behind a SCSI address, or NULL when nothing answers there. */
PNVME_NS_INFO NvmeNsFromSrb(PNVME_EXT E, PSCSI_REQUEST_BLOCK Srb);

#endif
