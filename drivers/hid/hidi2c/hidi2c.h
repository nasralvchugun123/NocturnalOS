/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     HID over I2C miniport: shared definitions
 * COPYRIGHT:   Copyright 2026 
 */

#pragma once

#define _HIDPI_NO_FUNCTION_MACROS_
#include <ntddk.h>
#include <hidport.h>
#include <acpiioct.h>
#include <ntstrsafe.h>

#define HIDI2C_TAG          'C2IH'
#define HIDI2C_POLL_MS      8
/* Every poll is a full input read with the processor waiting on the bus:
 * after a second of empty reads the pad is polled this slowly */
#define HIDI2C_IDLE_AFTER   125
#define HIDI2C_IDLE_POLL_MS 30
#define HIDI2C_QUEUE_DEPTH  16
#define HIDI2C_MAX_INPUT    512

/* DesignWare I2C master (Intel LPSS) */

typedef struct _DW_I2C_BUS
{
    LIST_ENTRY Link;
    PHYSICAL_ADDRESS Phys;
    PUCHAR Regs;
    ULONG ClockKhz;
    ULONG TxDepth;
    ULONG RxDepth;
    ULONG Speed;            /* Hz the bus is programmed for */
    UCHAR Bus, Dev, Fn;
    KMUTEX Lock;
    LONG Users;
} DW_I2C_BUS, *PDW_I2C_BUS;

VOID DwI2cInitialize(VOID);
NTSTATUS DwI2cFindDevice(_In_ USHORT Address, _In_ USHORT DescRegister, _In_ ULONG SpeedHz, _Out_ PDW_I2C_BUS *Bus);
VOID DwI2cRelease(_In_ PDW_I2C_BUS Bus);
VOID DwI2cCleanup(VOID);
NTSTATUS DwI2cTransfer(_In_ PDW_I2C_BUS Bus, _In_ USHORT Address,
                       _In_reads_opt_(WriteLength) const UCHAR *Write, _In_ ULONG WriteLength,
                       _Out_writes_opt_(ReadLength) PUCHAR Read, _In_ ULONG ReadLength);

/* HID over I2C wire format */

#include <pshpack1.h>
typedef struct _I2C_HID_DESCRIPTOR
{
    USHORT wHIDDescLength;
    USHORT bcdVersion;
    USHORT wReportDescLength;
    USHORT wReportDescRegister;
    USHORT wInputRegister;
    USHORT wMaxInputLength;
    USHORT wOutputRegister;
    USHORT wMaxOutputLength;
    USHORT wCommandRegister;
    USHORT wDataRegister;
    USHORT wVendorID;
    USHORT wProductID;
    USHORT wVersionID;
    ULONG  Reserved;
} I2C_HID_DESCRIPTOR, *PI2C_HID_DESCRIPTOR;
#include <poppack.h>

C_ASSERT(sizeof(I2C_HID_DESCRIPTOR) == 30);

#define I2C_HID_OP_RESET        1
#define I2C_HID_OP_GET_REPORT   2
#define I2C_HID_OP_SET_REPORT   3
#define I2C_HID_OP_SET_POWER    8

#define I2C_HID_REPORT_INPUT    1
#define I2C_HID_REPORT_OUTPUT   2
#define I2C_HID_REPORT_FEATURE  3

#define I2C_HID_POWER_ON        0
#define I2C_HID_POWER_SLEEP     1

/* Report descriptor fields */

#define RDESC_INPUT     0
#define RDESC_OUTPUT    1
#define RDESC_FEATURE   2

typedef struct _RDESC_FIELD
{
    USHORT UsagePage;
    USHORT Usage;
    UCHAR Kind;
    UCHAR ReportId;
    USHORT Collection;      /* index of the innermost logical/physical collection */
    USHORT BitOffset;       /* from the start of the report data, after the id byte */
    UCHAR BitSize;
    BOOLEAN Variable;
    LONG LogicalMin;
    LONG LogicalMax;
} RDESC_FIELD, *PRDESC_FIELD;

typedef struct _RDESC_INFO
{
    PRDESC_FIELD Fields;
    ULONG FieldCount;
    BOOLEAN UsesReportIds;
    USHORT CollectionUsage[64];     /* page << 16 is dropped, usage page 0x0D or 0x01 assumed */
    USHORT CollectionPage[64];
    USHORT CollectionParent[64];
    ULONG CollectionCount;
    USHORT ReportBits[3][256];      /* size of each report in bits, per kind */
} RDESC_INFO, *PRDESC_INFO;

NTSTATUS RdescParse(_In_reads_bytes_(Length) const UCHAR *Desc, _In_ ULONG Length, _Out_ PRDESC_INFO Info);
VOID RdescFree(_Inout_ PRDESC_INFO Info);
PRDESC_FIELD RdescFind(_In_ PRDESC_INFO Info, _In_ UCHAR Kind, _In_ USHORT Page, _In_ USHORT Usage, _In_ ULONG Start);
LONG RdescGet(_In_ PRDESC_FIELD Field, _In_reads_bytes_(Length) const UCHAR *Data, _In_ ULONG Length);
VOID RdescSet(_In_ PRDESC_FIELD Field, _Inout_updates_bytes_(Length) PUCHAR Data, _In_ ULONG Length, _In_ LONG Value);
BOOLEAN RdescInCollection(_In_ PRDESC_INFO Info, _In_ PRDESC_FIELD Field, _In_ USHORT Page, _In_ USHORT Usage);

/* Touchpad (precision touchpad translated to a wheel mouse) */

#define TP_MAX_CONTACTS 5

typedef struct _TP_CONTACT
{
    BOOLEAN Down;
    UCHAR Id;
    LONG X, Y;
} TP_CONTACT;

typedef struct _TP_FIELDS
{
    PRDESC_FIELD Tip, Confidence, Id, X, Y;
} TP_FIELDS;

typedef struct _TOUCHPAD
{
    BOOLEAN Active;
    UCHAR InputReportId;
    TP_FIELDS Finger[TP_MAX_CONTACTS];
    ULONG FingerSlots;
    PRDESC_FIELD ContactCount;
    PRDESC_FIELD Button;
    LONG MaxX, MaxY;

    /* frame assembly for hybrid reporting */
    TP_CONTACT Frame[TP_MAX_CONTACTS];
    ULONG FrameExpected, FrameHave;
    BOOLEAN FrameButton;

    /* gesture state */
    TP_CONTACT Last[TP_MAX_CONTACTS];
    ULONG LastCount;
    BOOLEAN LastButton;
    ULONG MaxFingers;           /* most fingers seen since the first touch */
    LONGLONG TouchStart;
    LONG Travel;
    LONG RemX, RemY, RemWheel;
    UCHAR Buttons;              /* what the mouse currently reports as held */
    UCHAR PendingRelease;
} TOUCHPAD, *PTOUCHPAD;

/* Device */

typedef struct _HIDI2C_DEVICE
{
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Lower;
    PDEVICE_OBJECT Pdo;

    USHORT Address;
    USHORT DescRegister;
    ULONG SpeedHz;
    BOOLEAN IsElan;
    PDW_I2C_BUS Bus;

    I2C_HID_DESCRIPTOR Desc;
    PUCHAR ReportDesc;
    ULONG ReportDescLength;
    RDESC_INFO Rdesc;
    PUCHAR InputBuffer;

    TOUCHPAD Tp;

    KSPIN_LOCK QueueLock;
    LIST_ENTRY ReadQueue;
    UCHAR Pending[HIDI2C_QUEUE_DEPTH][HIDI2C_MAX_INPUT];
    USHORT PendingLength[HIDI2C_QUEUE_DEPTH];
    ULONG PendingHead, PendingCount;

    PKTHREAD Thread;
    KEVENT StopEvent;
    BOOLEAN Started;
} HIDI2C_DEVICE, *PHIDI2C_DEVICE;

#define HIDI2C_EXT(DeviceObject) \
    ((PHIDI2C_DEVICE)((PHID_DEVICE_EXTENSION)(DeviceObject)->DeviceExtension)->MiniDeviceExtension)

/* acpi.c */
NTSTATUS AcpiQueryI2cHid(_In_ PHIDI2C_DEVICE Dev);

/* hidi2c.c */
NTSTATUS HidI2cGetReport(_In_ PHIDI2C_DEVICE Dev, _In_ UCHAR Type, _In_ UCHAR Id, _Out_writes_bytes_(Length) PUCHAR Buffer, _In_ ULONG Length, _Out_ PULONG Returned);
NTSTATUS HidI2cSetReport(_In_ PHIDI2C_DEVICE Dev, _In_ UCHAR Type, _In_ UCHAR Id, _In_reads_bytes_(Length) const UCHAR *Buffer, _In_ ULONG Length);
VOID HidI2cQueueReport(_In_ PHIDI2C_DEVICE Dev, _In_reads_bytes_(Length) const UCHAR *Report, _In_ ULONG Length);

/* elan.c */
extern const UCHAR TpMouseReportDescriptor[];
extern const ULONG TpMouseReportDescriptorLength;
BOOLEAN TpInitialize(_In_ PHIDI2C_DEVICE Dev);
VOID TpProcessReport(_In_ PHIDI2C_DEVICE Dev, _In_reads_bytes_(Length) const UCHAR *Report, _In_ ULONG Length);
