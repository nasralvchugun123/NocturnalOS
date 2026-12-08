/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Completion/watchdog timer (also the only completion path in polled mode)
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_TIMER_H_
#define _NVME_TIMER_H_

/* Make sure the timer runs while commands are outstanding. */
VOID NvmeTimerArm(PNVME_EXT E);

#endif
