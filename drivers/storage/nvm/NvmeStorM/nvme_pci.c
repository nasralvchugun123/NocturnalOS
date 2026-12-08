/*
 * PROJECT:     NocturnalOS NVMeStorm Storage Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     PCI identification and register window mapping
 * PROGRAMMER:  nasralvchugun
 */

#include "nvmestorm.h"
#include <drivers/pcimsi.h>

static BOOLEAN NvmePciFindSlot(PNVME_EXT E, PPORT_CONFIGURATION_INFORMATION Config,
                               PUCHAR Pci, ULONG PciSize)
{
    PCI_SLOT_NUMBER Slot;
    ULONG Dev;
    ULONG Fn;
    ULONG Got;

    for (Dev = 0; Dev < PCI_MAX_DEVICES; Dev++)
    {
        for (Fn = 0; Fn < PCI_MAX_FUNCTION; Fn++)
        {
            Slot.u.AsULONG = 0;
            Slot.u.bits.DeviceNumber = Dev;
            Slot.u.bits.FunctionNumber = Fn;

            Got = ScsiPortGetBusData(E, NVME_PCI_CONFIGURATION, Config->SystemIoBusNumber,
                                     Slot.u.AsULONG, Pci, PciSize);

            /* nothing at all on this bus number */
            if (Got == 0)
                return FALSE;

            if (Got < PciSize || (Pci[0] == 0xFF && Pci[1] == 0xFF))
            {
                /* empty device: no point probing its other functions */
                if (Fn == 0)
                    break;
                continue;
            }

            /* class 01h (mass storage), subclass 08h (NVM), prog-if 02h (NVMe) */
            if (Pci[0x0B] == NVME_PCI_CLASS_STORAGE &&
                Pci[0x0A] == NVME_PCI_SUBCLASS_NVM &&
                Pci[0x09] == 0x02)
            {
                Config->SlotNumber = Slot.u.AsULONG;
                NVME_INFO("NVMe controller %02x%02x:%02x%02x at bus %lu dev %lu fn %lu\n",
                          Pci[1], Pci[0], Pci[3], Pci[2],
                          Config->SystemIoBusNumber, Dev, Fn);
                return TRUE;
            }

            /* single-function device: skip functions 1..7 */
            if (Fn == 0 && !(Pci[0x0E] & 0x80))
                break;
        }
    }

    return FALSE;
}

static VOID NvmePciSetD0(PNVME_EXT E, PPORT_CONFIGURATION_INFORMATION Config)
{
    UCHAR Cfg[0x100];
    ULONG Guard;
    UCHAR Offset;

    if (ScsiPortGetBusData(E, NVME_PCI_CONFIGURATION, Config->SystemIoBusNumber,
                           Config->SlotNumber, Cfg, sizeof(Cfg)) < sizeof(Cfg))
        return;

    if (!(Cfg[6] & 0x10))
        return;

    Offset = Cfg[0x34];
    for (Guard = 0; Offset >= 0x40 && Guard < 48; Guard++)
    {
        Offset &= 0xFC;

        if (Cfg[Offset] == 0x01)
        {
            USHORT Pmcsr = (USHORT)(Cfg[Offset + 4] | (Cfg[Offset + 5] << 8));

            if (Pmcsr & 3)
            {
                NVME_INFO("controller was in D%u, waking it\n", Pmcsr & 3);
                Pmcsr &= ~(USHORT)0x8003;
                ScsiPortSetBusDataByOffset(E, NVME_PCI_CONFIGURATION, Config->SystemIoBusNumber,
                                           Config->SlotNumber, &Pmcsr, Offset + 4, sizeof(Pmcsr));
                ScsiPortStallExecution(10000);
            }
            return;
        }

        Offset = Cfg[Offset + 1];
    }
}

ULONG NvmePciMap(PNVME_EXT E, PPORT_CONFIGURATION_INFORMATION Config)
{
    UCHAR Pci[0x40];
    ULONG i;
    ULONG Len = 0;
    USHORT PciCmd;
    USHORT NewCmd;
    SCSI_PHYSICAL_ADDRESS Start;

    Start.QuadPart = 0;

    if (Config->AdapterInterfaceType != PCIBus)
        return SP_RETURN_NOT_FOUND;

    /* ScsiPort matches PCI only by vendor/device id, so find the NVMe class ourselves */
    if (!NvmePciFindSlot(E, Config, Pci, sizeof(Pci)))
        return SP_RETURN_NOT_FOUND;

    E->PciBus = Config->SystemIoBusNumber;
    E->PciSlot = Config->SlotNumber;

    /* memory space + bus master on, legacy INTx not disabled */
    PciCmd = (USHORT)(Pci[4] | (Pci[5] << 8));
    NewCmd = (USHORT)((PciCmd | NVME_PCI_CMD_MEMORY | NVME_PCI_CMD_BUSMASTER) & ~NVME_PCI_CMD_INTX_DISABLE);
    if (NewCmd != PciCmd)
    {
        ScsiPortSetBusDataByOffset(E, NVME_PCI_CONFIGURATION, Config->SystemIoBusNumber,
                                   Config->SlotNumber, &NewCmd, 4, 2);
    }

    NvmePciSetD0(E, Config);

    /* take the INTx line from config space (0x3C/0x3D); UEFI firmware may not assign one */
    if (Config->BusInterruptLevel == 0 && Config->BusInterruptVector == 0)
    {
        UCHAR Line = Pci[0x3C];
        UCHAR Pin = Pci[0x3D];

        if (Pin != 0 && Line != 0 && Line != 0xFF)
        {
            Config->BusInterruptLevel = Line;
            Config->BusInterruptVector = Line;
            Config->InterruptMode = LevelSensitive;
            NVME_INFO("using INTx pin %c, line %u\n", 'A' + Pin - 1, Line);
        }
        else
        {
            NVME_INFO("no INTx line (pin %u line %u), polling\n", Pin, Line);
        }
    }

    /* the resource list handed over by the port driver is the preferred source */
    for (i = 0; i < Config->NumberOfAccessRanges; i++)
    {
        PACCESS_RANGE R = &(*Config->AccessRanges)[i];

        if (R->RangeInMemory && R->RangeLength >= NVME_MIN_BAR_SIZE)
        {
            Start = R->RangeStart;
            Len = R->RangeLength;
            break;
        }
    }

    /* otherwise decode BAR0 ourselves (64 bit BAR when its type bits say so) */
    if (Len == 0)
    {
        ULONGLONG Bar = Le32(Pci + 0x10) & ~0xFUL;

        if ((Pci[0x10] & 0x06) == 0x04)
            Bar |= (ULONGLONG)Le32(Pci + 0x14) << 32;

        if (Bar == 0)
            return SP_RETURN_ERROR;

        Start.QuadPart = (LONGLONG)Bar;
        Len = 0x4000;
    }

    E->Regs = (PUCHAR)ScsiPortGetDeviceBase(E, Config->AdapterInterfaceType,
                                            Config->SystemIoBusNumber, Start, Len, FALSE);
    if (E->Regs == NULL)
        return SP_RETURN_ERROR;

    E->RegsLength = Len;
    return SP_RETURN_FOUND;
}

static ULONG NTAPI NvmePciCopy(PVOID Context, PVOID Buffer, ULONG Offset, ULONG Length)
{
    if (Offset + Length > 0x100)
        return 0;

    RtlCopyMemory(Buffer, (PUCHAR)Context + Offset, Length);
    return Length;
}

/* The port may have switched the function to a message interrupt after HwFindAdapter */
VOID NvmePciCheckMessageInterrupt(PNVME_EXT E)
{
    UCHAR Cfg[0x100];

    if (ScsiPortGetBusData(E, NVME_PCI_CONFIGURATION, E->PciBus, E->PciSlot, Cfg, sizeof(Cfg)) < sizeof(Cfg))
        return;

    E->MsiX = PciMsiXEnabled(Cfg, NvmePciCopy);
    if (PciMsiAnyEnabled(Cfg, NvmePciCopy))
    {
        if (E->Polled)
            NVME_INFO("port enabled %s, interrupt driven now\n", E->MsiX ? "MSI-X" : "MSI");
        E->Polled = FALSE;
    }
}

VOID NvmePciUnmap(PNVME_EXT E)
{
    if (E->Regs != NULL)
    {
        ScsiPortFreeDeviceBase(E, E->Regs);
        E->Regs = NULL;
    }
}
