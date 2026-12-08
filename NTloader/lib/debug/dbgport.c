/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Debug output on the first serial port
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

/* GLOBALS ********************************************************************/

#define BL_DBG_PORT             0x3F8
#define BL_DBG_BAUD_DIVISOR     1           /* 115200 */

#define UART_DATA               0
#define UART_IER                1
#define UART_FCR                2
#define UART_LCR                3
#define UART_MCR                4
#define UART_LSR                5
#define UART_SCRATCH            7

#define UART_LSR_THRE           0x20

static BOOLEAN BlpDbgPortPresent;

static const PCSTR BlpDbgChannelNames[BL_DBG_CHANNELS] =
{
    "FW", "MM", "DISK", "FS", "VIDEO", "INPUT", "BOOTMGR", "OSL", "PE", "REG", "HW", "HEAP"
};

/* FUNCTIONS ******************************************************************/

VOID
BlDbgInitialize(VOID)
{
    PUCHAR Port = (PUCHAR)BL_DBG_PORT;

    /*
     * Most desktops have no legacy UART any more and the port reads back as
     * open bus. Probe the scratch register so such machines pay nothing.
     */
    WRITE_PORT_UCHAR(Port + UART_SCRATCH, 0x5A);
    if (READ_PORT_UCHAR(Port + UART_SCRATCH) != 0x5A)
        return;
    WRITE_PORT_UCHAR(Port + UART_SCRATCH, 0xA5);
    if (READ_PORT_UCHAR(Port + UART_SCRATCH) != 0xA5)
        return;

    WRITE_PORT_UCHAR(Port + UART_IER, 0x00);
    WRITE_PORT_UCHAR(Port + UART_LCR, 0x80);
    WRITE_PORT_UCHAR(Port + UART_DATA, BL_DBG_BAUD_DIVISOR & 0xFF);
    WRITE_PORT_UCHAR(Port + UART_IER, BL_DBG_BAUD_DIVISOR >> 8);
    WRITE_PORT_UCHAR(Port + UART_LCR, 0x03);    /* 8N1 */
    WRITE_PORT_UCHAR(Port + UART_FCR, 0xC7);    /* FIFO on, cleared */
    WRITE_PORT_UCHAR(Port + UART_MCR, 0x03);    /* DTR, RTS */

    BlpDbgPortPresent = TRUE;
}

static
VOID
BlpDbgPutChar(
    _In_ CHAR Char)
{
    PUCHAR Port = (PUCHAR)BL_DBG_PORT;
    ULONG Spin;

    /* Never hang on a stuck UART */
    for (Spin = 0; Spin < 100000; Spin++)
    {
        if (READ_PORT_UCHAR(Port + UART_LSR) & UART_LSR_THRE)
            break;
        YieldProcessor();
    }

    WRITE_PORT_UCHAR(Port + UART_DATA, (UCHAR)Char);
}

VOID
BlDbgWriteString(
    _In_z_ PCSTR String)
{
    if (!BlpDbgPortPresent)
        return;

    while (*String)
    {
        if (*String == '\n')
            BlpDbgPutChar('\r');
        BlpDbgPutChar(*String++);
    }
}

VOID
BlDbgPrintEx(
    _In_ ULONG Channel,
    _In_ ULONG Level,
    _In_opt_ PCSTR File,
    _In_ ULONG Line,
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Buffer[512];
    va_list Args;
    PCSTR Name;
    int Length;

    if (!BlpDbgPortPresent)
        return;

    /* Short file name, the full path is noise; release builds have none */
    Name = File ? strrchr(File, '/') : NULL;
    if (File && !Name)
        Name = strrchr(File, '\\');
    Name = Name ? Name + 1 : File;

    if (Name)
    {
        Length = _snprintf(Buffer, sizeof(Buffer), "(%s:%lu) %s%s: ",
                           Name,
                           Line,
                           (Level & BL_DBG_ERROR) ? "err " : ((Level & BL_DBG_WARNING) ? "warn " : ""),
                           (Channel < BL_DBG_CHANNELS) ? BlpDbgChannelNames[Channel] : "?");
    }
    else
    {
        Length = _snprintf(Buffer, sizeof(Buffer), "NTLDR %s: ",
                           (Channel < BL_DBG_CHANNELS) ? BlpDbgChannelNames[Channel] : "?");
    }
    if (Length < 0 || Length >= (int)sizeof(Buffer))
        Length = 0;

    va_start(Args, Format);
    _vsnprintf(Buffer + Length, sizeof(Buffer) - Length - 1, Format, Args);
    va_end(Args);
    Buffer[sizeof(Buffer) - 1] = ANSI_NULL;

    BlDbgWriteString(Buffer);
}

ULONG
__cdecl
DbgPrint(
    _In_z_ _Printf_format_string_ PCSTR Format,
    ...)
{
    CHAR Buffer[512];
    va_list Args;

    va_start(Args, Format);
    _vsnprintf(Buffer, sizeof(Buffer) - 1, Format, Args);
    va_end(Args);
    Buffer[sizeof(Buffer) - 1] = ANSI_NULL;

    BlDbgWriteString(Buffer);
    return 0;
}

VOID
NTAPI
RtlAssert(
    _In_ PVOID FailedAssertion,
    _In_ PVOID FileName,
    _In_ ULONG LineNumber,
    _In_opt_z_ PSTR Message)
{
    DbgPrint("Assertion '%s' failed at %s:%lu %s\n",
             (PCSTR)FailedAssertion,
             (PCSTR)FileName,
             LineNumber,
             Message ? Message : "");
}

/* EOF */
