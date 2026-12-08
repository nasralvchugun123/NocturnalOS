/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ScsiPort HwXxx entry points
 * PROGRAMMER:  nasralvchugun
 */

#ifndef _NVME_MINIPORT_H_
#define _NVME_MINIPORT_H_

ULONG NTAPI NvmeHwFindAdapter(PVOID Context,
                              PVOID HwContext,
                              PVOID BusInformation,
                              PCHAR ArgumentString,
                              PPORT_CONFIGURATION_INFORMATION Config,
                              PBOOLEAN Again);

BOOLEAN NTAPI NvmeHwInitialize(PVOID Context);
BOOLEAN NTAPI NvmeHwStartIo(PVOID Context, PSCSI_REQUEST_BLOCK Srb);
BOOLEAN NTAPI NvmeHwInterrupt(PVOID Context);
BOOLEAN NTAPI NvmeHwResetBus(PVOID Context, ULONG PathId);

#endif
