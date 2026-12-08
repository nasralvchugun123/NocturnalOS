/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Controller reset and recovery
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_RESET_H_
#define _NVME_RESET_H_

/*
 * Fail every outstanding SRB with SrbStatus, reset the controller and rebuild
 * the I/O queues. Namespaces are not identified again.
 *
 * NotifyPort is TRUE when the miniport decided to reset on its own (timeout,
 * fatal status) and must tell the port driver; it is FALSE when the reset
 * was requested by HwResetBus.
 *
 * Returns FALSE when the controller did not come back; the adapter then
 * stays stopped and fails all further requests.
 */
BOOLEAN NvmeResetController(PNVME_EXT E, UCHAR SrbStatus, BOOLEAN NotifyPort);

#endif
