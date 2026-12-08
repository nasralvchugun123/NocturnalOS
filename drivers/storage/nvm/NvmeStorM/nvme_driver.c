/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Driver entry point
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    HW_INITIALIZATION_DATA Hw;

    NvmeZero(&Hw, sizeof(Hw));

    Hw.HwInitializationDataSize = sizeof(Hw);
    Hw.AdapterInterfaceType = PCIBus;

    Hw.HwInitialize = NvmeHwInitialize;
    Hw.HwStartIo = NvmeHwStartIo;
    Hw.HwInterrupt = NvmeHwInterrupt;
    Hw.HwFindAdapter = NvmeHwFindAdapter;
    Hw.HwResetBus = NvmeHwResetBus;

    Hw.DeviceExtensionSize = sizeof(NVME_EXT);
    Hw.SpecificLuExtensionSize = 0;
    Hw.SrbExtensionSize = 0;
    Hw.NumberOfAccessRanges = 2;

    Hw.MapBuffers = TRUE;
    Hw.NeedPhysicalAddresses = TRUE;
    Hw.TaggedQueuing = TRUE;
    Hw.AutoRequestSense = TRUE;
    Hw.MultipleRequestPerLu = TRUE;

    return ScsiPortInitialize(DriverObject, RegistryPath, &Hw, NULL);
}
