/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     DesignWare I2C master on Intel LPSS, polled
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hidi2c.h"

#define NDEBUG
#include <debug.h>

#define IC_CON              0x00
#define IC_TAR              0x04
#define IC_DATA_CMD         0x10
#define IC_SS_SCL_HCNT      0x14
#define IC_SS_SCL_LCNT      0x18
#define IC_FS_SCL_HCNT      0x1C
#define IC_FS_SCL_LCNT      0x20
#define IC_INTR_MASK        0x30
#define IC_RAW_INTR_STAT    0x34
#define IC_RX_TL            0x38
#define IC_TX_TL            0x3C
#define IC_CLR_INTR         0x40
#define IC_CLR_TX_ABRT      0x54
#define IC_CLR_STOP_DET     0x60
#define IC_ENABLE           0x6C
#define IC_STATUS           0x70
#define IC_TXFLR            0x74
#define IC_RXFLR            0x78
#define IC_SDA_HOLD         0x7C
#define IC_TX_ABRT_SOURCE   0x80
#define IC_ENABLE_STATUS    0x9C
#define IC_COMP_PARAM_1     0xF4
#define IC_COMP_TYPE        0xFC

#define IC_COMP_TYPE_DW     0x44570140

#define IC_CON_MASTER       0x01
#define IC_CON_SPEED_STD    0x02
#define IC_CON_SPEED_FAST   0x04
#define IC_CON_RESTART_EN   0x20
#define IC_CON_SLAVE_DIS    0x40

#define IC_CMD_READ         0x100
#define IC_CMD_STOP         0x200
#define IC_CMD_RESTART      0x400

#define IC_INTR_TX_ABRT     0x40
#define IC_INTR_STOP_DET    0x200

#define IC_STATUS_MST_ACT   0x20

#define IC_ABRT_ADDR_NACK   0x0F    /* any 7/10 bit address byte not acknowledged */

#define LPSS_PRIV_RESETS    0x204
#define LPSS_PRIV_REMAP_LO  0x240
#define LPSS_PRIV_REMAP_HI  0x244
#define LPSS_PRIV_CAPS      0x2FC
#define LPSS_MMIO_SIZE      0x1000

static LIST_ENTRY DwBusList;
static KMUTEX DwListLock;
static BOOLEAN DwInitialized;

static __inline ULONG DwRead(PDW_I2C_BUS Bus, ULONG Reg)
{
    return READ_REGISTER_ULONG((PULONG)(Bus->Regs + Reg));
}

static __inline VOID DwWrite(PDW_I2C_BUS Bus, ULONG Reg, ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Bus->Regs + Reg), Value);
}

static ULONGLONG DwNowMs(VOID)
{
    return KeQueryInterruptTime() / 10000;
}

VOID
DwI2cInitialize(VOID)
{
    InitializeListHead(&DwBusList);
    KeInitializeMutex(&DwListLock, 0);
    DwInitialized = TRUE;
}

static
ULONG
DwPciRead(UCHAR Bus, UCHAR Dev, UCHAR Fn, ULONG Offset, PVOID Buffer, ULONG Length)
{
    PCI_SLOT_NUMBER Slot;

    Slot.u.AsULONG = 0;
    Slot.u.bits.DeviceNumber = Dev;
    Slot.u.bits.FunctionNumber = Fn;
    return HalGetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, Buffer, Offset, Length);
}

static
ULONG
DwPciWrite(UCHAR Bus, UCHAR Dev, UCHAR Fn, ULONG Offset, PVOID Buffer, ULONG Length)
{
    PCI_SLOT_NUMBER Slot;

    Slot.u.AsULONG = 0;
    Slot.u.bits.DeviceNumber = Dev;
    Slot.u.bits.FunctionNumber = Fn;
    return HalSetBusDataByOffset(PCIConfiguration, Bus, Slot.u.AsULONG, Buffer, Offset, Length);
}

/* Sunrise Point / Kaby Lake PCH run the I2C block at 120 MHz, newer ones at 216 */
static
ULONG
DwClockKhz(USHORT DeviceId)
{
    if ((DeviceId >= 0x9D60 && DeviceId <= 0x9D65) ||
        (DeviceId >= 0xA160 && DeviceId <= 0xA163) ||
        (DeviceId >= 0xA2E0 && DeviceId <= 0xA2E3))
        return 120000;

    /* too high a guess only slows the bus down */
    return 216000;
}

static
VOID
DwPciPowerUp(UCHAR Bus, UCHAR Dev, UCHAR Fn)
{
    USHORT Command, StatusReg, Pmcsr;
    UCHAR Cap, Guard;

    DwPciRead(Bus, Dev, Fn, 0x06, &StatusReg, sizeof(StatusReg));
    if (StatusReg & 0x10)
    {
        DwPciRead(Bus, Dev, Fn, 0x34, &Cap, 1);
        for (Guard = 0; Cap >= 0x40 && Guard < 48; Guard++)
        {
            UCHAR Id, Next;

            DwPciRead(Bus, Dev, Fn, Cap, &Id, 1);
            DwPciRead(Bus, Dev, Fn, Cap + 1, &Next, 1);
            if (Id == 0x01)
            {
                DwPciRead(Bus, Dev, Fn, Cap + 4, &Pmcsr, sizeof(Pmcsr));
                if (Pmcsr & 3)
                {
                    LARGE_INTEGER Delay;

                    Pmcsr &= ~3;
                    DwPciWrite(Bus, Dev, Fn, Cap + 4, &Pmcsr, sizeof(Pmcsr));
                    Delay.QuadPart = -10 * 10000;
                    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
                }
                break;
            }
            Cap = Next & 0xFC;
        }
    }

    DwPciRead(Bus, Dev, Fn, 0x04, &Command, sizeof(Command));
    if ((Command & 0x6) != 0x6)
    {
        Command |= 0x6;     /* memory space, bus master */
        DwPciWrite(Bus, Dev, Fn, 0x04, &Command, sizeof(Command));
    }
}

static
BOOLEAN
DwWaitDisabled(PDW_I2C_BUS Bus)
{
    ULONG i;

    DwWrite(Bus, IC_ENABLE, 0);
    for (i = 0; i < 1000; i++)
    {
        if (!(DwRead(Bus, IC_ENABLE_STATUS) & 1))
            return TRUE;
        KeStallExecutionProcessor(25);
    }
    return FALSE;
}

static
VOID
DwProgram(PDW_I2C_BUS Bus, ULONG SpeedHz)
{
    ULONG Khz = Bus->ClockKhz;

    DwWaitDisabled(Bus);

    DwWrite(Bus, IC_SS_SCL_HCNT, (Khz * (4000 + 300) + 500000) / 1000000 - 3);
    DwWrite(Bus, IC_SS_SCL_LCNT, (Khz * (4700 + 300) + 500000) / 1000000 - 1);
    DwWrite(Bus, IC_FS_SCL_HCNT, (Khz * (600 + 300) + 500000) / 1000000 - 3);
    DwWrite(Bus, IC_FS_SCL_LCNT, (Khz * (1300 + 300) + 500000) / 1000000 - 1);
    DwWrite(Bus, IC_SDA_HOLD, (Khz * 300 + 500000) / 1000000);

    DwWrite(Bus, IC_CON, IC_CON_MASTER | IC_CON_RESTART_EN | IC_CON_SLAVE_DIS |
                         (SpeedHz > 100000 ? IC_CON_SPEED_FAST : IC_CON_SPEED_STD));
    DwWrite(Bus, IC_INTR_MASK, 0);
    DwWrite(Bus, IC_RX_TL, 0);
    DwWrite(Bus, IC_TX_TL, 0);
    DwRead(Bus, IC_CLR_INTR);

    Bus->Speed = SpeedHz;
}

static
PDW_I2C_BUS
DwOpenController(UCHAR BusNo, UCHAR Dev, UCHAR Fn, USHORT DeviceId, ULONGLONG BarPhys)
{
    PDW_I2C_BUS Bus;
    PLIST_ENTRY Entry;
    ULONG Param;

    for (Entry = DwBusList.Flink; Entry != &DwBusList; Entry = Entry->Flink)
    {
        Bus = CONTAINING_RECORD(Entry, DW_I2C_BUS, Link);
        if ((ULONGLONG)Bus->Phys.QuadPart == BarPhys)
            return Bus;
    }

    Bus = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Bus), HIDI2C_TAG);
    if (!Bus)
        return NULL;
    RtlZeroMemory(Bus, sizeof(*Bus));

    DwPciPowerUp(BusNo, Dev, Fn);

    Bus->Phys.QuadPart = BarPhys;
    Bus->Regs = MmMapIoSpace(Bus->Phys, LPSS_MMIO_SIZE, MmNonCached);
    if (!Bus->Regs)
    {
        ExFreePoolWithTag(Bus, HIDI2C_TAG);
        return NULL;
    }

    /* read-only check first: LPSS caps type 0 is I2C (1 UART, 2 SPI) */
    if (((DwRead(Bus, LPSS_PRIV_CAPS) >> 4) & 0xF) != 0)
    {
        MmUnmapIoSpace(Bus->Regs, LPSS_MMIO_SIZE);
        ExFreePoolWithTag(Bus, HIDI2C_TAG);
        return NULL;
    }

    /* take the block out of reset, the iDMA remap must point at our own BAR */
    DwWrite(Bus, LPSS_PRIV_RESETS, 0x7);
    DwWrite(Bus, LPSS_PRIV_REMAP_LO, (ULONG)BarPhys);
    DwWrite(Bus, LPSS_PRIV_REMAP_HI, (ULONG)(BarPhys >> 32));
    KeStallExecutionProcessor(1000);

    if (DwRead(Bus, IC_COMP_TYPE) != IC_COMP_TYPE_DW)
    {
        MmUnmapIoSpace(Bus->Regs, LPSS_MMIO_SIZE);
        ExFreePoolWithTag(Bus, HIDI2C_TAG);
        return NULL;
    }

    Param = DwRead(Bus, IC_COMP_PARAM_1);
    Bus->TxDepth = Param ? ((Param >> 16) & 0xFF) + 1 : 32;
    Bus->RxDepth = Param ? ((Param >> 8) & 0xFF) + 1 : 32;
    Bus->ClockKhz = DwClockKhz(DeviceId);
    Bus->Bus = BusNo;
    Bus->Dev = Dev;
    Bus->Fn = Fn;
    KeInitializeMutex(&Bus->Lock, 0);

    DwProgram(Bus, 400000);

    DPRINT1("hidi2c: DW I2C %02x:%02x.%x %04x at %I64x, fifo %lu/%lu, %lu kHz clock\n",
            BusNo, Dev, Fn, DeviceId, BarPhys, Bus->TxDepth, Bus->RxDepth, Bus->ClockKhz);

    InsertTailList(&DwBusList, &Bus->Link);
    return Bus;
}

NTSTATUS
DwI2cTransfer(
    _In_ PDW_I2C_BUS Bus,
    _In_ USHORT Address,
    _In_reads_opt_(WriteLength) const UCHAR *Write,
    _In_ ULONG WriteLength,
    _Out_writes_opt_(ReadLength) PUCHAR Read,
    _In_ ULONG ReadLength)
{
    ULONG Total = WriteLength + ReadLength;
    ULONG Sent = 0, Received = 0, ReadsIssued = 0;
    ULONGLONG Deadline;
    NTSTATUS Status = STATUS_SUCCESS;

    if (!Total)
        return STATUS_INVALID_PARAMETER;

    KeWaitForSingleObject(&Bus->Lock, Executive, KernelMode, FALSE, NULL);

    if (!DwWaitDisabled(Bus))
    {
        Status = STATUS_DEVICE_BUSY;
        goto Done;
    }

    DwWrite(Bus, IC_TAR, Address & 0x7F);
    DwRead(Bus, IC_CLR_INTR);
    DwWrite(Bus, IC_ENABLE, 1);

    /* 10 bits per byte at 100 kHz worst case, plus clock stretching slack */
    Deadline = DwNowMs() + 20 + Total / 8;

    while (Sent < Total || Received < ReadLength)
    {
        BOOLEAN Progress = FALSE;
        ULONG Raw = DwRead(Bus, IC_RAW_INTR_STAT);

        if (Raw & IC_INTR_TX_ABRT)
        {
            ULONG Source = DwRead(Bus, IC_TX_ABRT_SOURCE);

            DwRead(Bus, IC_CLR_TX_ABRT);
            Status = (Source & IC_ABRT_ADDR_NACK) ? STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
            DPRINT("hidi2c: abort %lx at %lu/%lu\n", Source, Sent, Total);
            goto Disable;
        }

        while (Sent < Total && DwRead(Bus, IC_TXFLR) < Bus->TxDepth &&
               ReadsIssued - Received < Bus->RxDepth)
        {
            ULONG Cmd;

            if (Sent < WriteLength)
            {
                Cmd = Write[Sent];
            }
            else
            {
                Cmd = IC_CMD_READ;
                if (Sent == WriteLength && WriteLength)
                    Cmd |= IC_CMD_RESTART;
                ReadsIssued++;
            }
            if (Sent == Total - 1)
                Cmd |= IC_CMD_STOP;

            DwWrite(Bus, IC_DATA_CMD, Cmd);
            Sent++;
            Progress = TRUE;
        }

        while (Received < ReadLength && DwRead(Bus, IC_RXFLR))
        {
            Read[Received++] = (UCHAR)DwRead(Bus, IC_DATA_CMD);
            Progress = TRUE;
        }

        if (!Progress)
        {
            if (DwNowMs() > Deadline)
            {
                Status = STATUS_IO_TIMEOUT;
                goto Disable;
            }
            KeStallExecutionProcessor(10);
        }
    }

    /* the last byte is out, wait for the stop condition */
    while (!(DwRead(Bus, IC_RAW_INTR_STAT) & (IC_INTR_STOP_DET | IC_INTR_TX_ABRT)))
    {
        if (DwNowMs() > Deadline)
        {
            Status = STATUS_IO_TIMEOUT;
            goto Disable;
        }
        KeStallExecutionProcessor(10);
    }

    if (DwRead(Bus, IC_RAW_INTR_STAT) & IC_INTR_TX_ABRT)
    {
        ULONG Source = DwRead(Bus, IC_TX_ABRT_SOURCE);

        DwRead(Bus, IC_CLR_TX_ABRT);
        Status = (Source & IC_ABRT_ADDR_NACK) ? STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
    }

Disable:
    DwRead(Bus, IC_CLR_STOP_DET);
    DwWaitDisabled(Bus);

Done:
    KeReleaseMutex(&Bus->Lock, FALSE);
    return Status;
}

static
BOOLEAN
DwProbe(PDW_I2C_BUS Bus, USHORT Address, USHORT DescRegister)
{
    UCHAR Reg[2] = { (UCHAR)DescRegister, (UCHAR)(DescRegister >> 8) };
    USHORT Head[2];

    if (!NT_SUCCESS(DwI2cTransfer(Bus, Address, Reg, sizeof(Reg), (PUCHAR)Head, sizeof(Head))))
        return FALSE;

    return Head[0] == sizeof(I2C_HID_DESCRIPTOR) && Head[1] == 0x0100;
}

NTSTATUS
DwI2cFindDevice(
    _In_ USHORT Address,
    _In_ USHORT DescRegister,
    _In_ ULONG SpeedHz,
    _Out_ PDW_I2C_BUS *Found)
{
    UCHAR Dev, Fn;
    NTSTATUS Status = STATUS_NO_SUCH_DEVICE;

    *Found = NULL;
    if (!DwInitialized)
        return STATUS_DEVICE_NOT_READY;

    KeWaitForSingleObject(&DwListLock, Executive, KernelMode, FALSE, NULL);

    /* LPSS I2C sits at 00:15.x and 00:19.x on every PCH since Sunrise Point; the
       flash SPI controller shares class 0C80, so nothing else is ever touched */
    for (Dev = 0x15; Dev <= 0x19 && !*Found; Dev += 4)
    {
        for (Fn = 0; Fn < 8 && !*Found; Fn++)
        {
            USHORT Id[2];
            UCHAR Class[2], Header;
            ULONG Bar[2];
            ULONGLONG Phys;
            PDW_I2C_BUS Bus;

            if (DwPciRead(0, Dev, Fn, 0, Id, sizeof(Id)) != sizeof(Id) || Id[0] == 0xFFFF || Id[0] == 0)
            {
                if (Fn == 0)
                    break;
                continue;
            }

            DwPciRead(0, Dev, Fn, 0x0E, &Header, 1);
            DwPciRead(0, Dev, Fn, 0x0A, Class, sizeof(Class));

            if (Id[0] == 0x8086 && Class[1] == 0x0C && Class[0] == 0x80)
            {
                DwPciRead(0, Dev, Fn, 0x10, Bar, sizeof(Bar));
                Phys = Bar[0] & ~0xFULL;
                if ((Bar[0] & 0x6) == 0x4)
                    Phys |= (ULONGLONG)Bar[1] << 32;

                if (Phys && !(Bar[0] & 1))
                {
                    Bus = DwOpenController(0, Dev, Fn, Id[1], Phys);
                    if (Bus)
                    {
                        if (SpeedHz < Bus->Speed)
                        {
                            KeWaitForSingleObject(&Bus->Lock, Executive, KernelMode, FALSE, NULL);
                            DwProgram(Bus, SpeedHz);
                            KeReleaseMutex(&Bus->Lock, FALSE);
                        }

                        if (DwProbe(Bus, Address, DescRegister))
                        {
                            Bus->Users++;
                            *Found = Bus;
                            Status = STATUS_SUCCESS;
                            DPRINT1("hidi2c: device 0x%02x answers on %02x:%02x.%x\n", Address, 0, Dev, Fn);
                        }
                    }
                }
            }

            if (Fn == 0 && !(Header & 0x80))
                break;
        }
    }

    KeReleaseMutex(&DwListLock, FALSE);
    return Status;
}

VOID
DwI2cRelease(_In_ PDW_I2C_BUS Bus)
{
    KeWaitForSingleObject(&DwListLock, Executive, KernelMode, FALSE, NULL);
    Bus->Users--;
    KeReleaseMutex(&DwListLock, FALSE);
}

VOID
DwI2cCleanup(VOID)
{
    if (!DwInitialized)
        return;

    while (!IsListEmpty(&DwBusList))
    {
        PDW_I2C_BUS Bus = CONTAINING_RECORD(RemoveHeadList(&DwBusList), DW_I2C_BUS, Link);

        MmUnmapIoSpace(Bus->Regs, LPSS_MMIO_SIZE);
        ExFreePoolWithTag(Bus, HIDI2C_TAG);
    }
}
