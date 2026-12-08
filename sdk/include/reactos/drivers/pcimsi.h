/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Programs one MSI-X or MSI vector of a PCI function
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

/* Config space accessors of the caller, return the bytes transferred */
typedef ULONG (NTAPI *PPCI_MSI_CONFIG)(_In_ PVOID Context, _Inout_ PVOID Buffer,
                                       _In_ ULONG Offset, _In_ ULONG Length);

#define PCI_MSI_NONE 0
#define PCI_MSI_MSI  1
#define PCI_MSI_MSIX 2

static __inline
UCHAR
PciMsiFindCapability(
    _In_ PVOID Context,
    _In_ PPCI_MSI_CONFIG Read,
    _In_ UCHAR Id)
{
    UCHAR Offset = 0, Cap[2];
    USHORT Status = 0;
    ULONG Guard;

    if (Read(Context, &Status, 6, 2) != 2 || !(Status & 0x10))
        return 0;
    if (Read(Context, &Offset, 0x34, 1) != 1)
        return 0;

    for (Guard = 0; Offset >= 0x40 && Guard < 48; Guard++)
    {
        Offset &= 0xFC;
        if (Read(Context, Cap, Offset, 2) != 2)
            return 0;
        if (Cap[0] == Id)
            return Offset;
        Offset = Cap[1];
    }

    return 0;
}

/* Points vector 0 at Address/Data and turns the line interrupt off.
 * Returns which kind was enabled, PCI_MSI_NONE leaves the device alone */
static __inline
ULONG
PciMsiEnable(
    _In_ PVOID Context,
    _In_ PPCI_MSI_CONFIG Read,
    _In_ PPCI_MSI_CONFIG Write,
    _In_ ULONG Address,
    _In_ ULONG Data)
{
    UCHAR Cap;
    USHORT Control, Command;
    ULONG Zero = 0, Kind;

    Cap = PciMsiFindCapability(Context, Read, 0x11);
    if (Cap)
    {
        Kind = PCI_MSI_MSIX;
        ULONG Table, Bar, BarHigh = 0;
        PHYSICAL_ADDRESS Phys;
        volatile ULONG *Entry;

        if (Read(Context, &Control, Cap + 2, 2) != 2 || Read(Context, &Table, Cap + 4, 4) != 4)
            return PCI_MSI_NONE;
        if (Read(Context, &Bar, 0x10 + 4 * (Table & 7), 4) != 4 || (Bar & 1))
            return PCI_MSI_NONE;
        if ((Bar & 6) == 4 && Read(Context, &BarHigh, 0x14 + 4 * (Table & 7), 4) != 4)
            return PCI_MSI_NONE;

        Phys.QuadPart = (((ULONGLONG)BarHigh << 32) | (Bar & ~0xFUL)) + (Table & ~7UL);
        if (Phys.QuadPart == (Table & ~7UL))
            return PCI_MSI_NONE;

        Entry = MmMapIoSpace(Phys, 16, MmNonCached);
        if (!Entry)
            return PCI_MSI_NONE;

        /* Enabled but function masked while the entry is written */
        Control |= 0xC000;
        Write(Context, &Control, Cap + 2, 2);

        Entry[0] = Address;
        Entry[1] = 0;
        Entry[2] = Data;
        Entry[3] = 0;
        (VOID)Entry[3];
        MmUnmapIoSpace((PVOID)Entry, 16);

        Control &= ~0x4000;
        Write(Context, &Control, Cap + 2, 2);
    }
    else
    {
        Cap = PciMsiFindCapability(Context, Read, 0x05);
        if (!Cap || Read(Context, &Control, Cap + 2, 2) != 2)
            return PCI_MSI_NONE;
        Kind = PCI_MSI_MSI;

        /* One message, 64 bit capable functions have the data one dword later */
        Control &= ~0x0071;
        Write(Context, &Control, Cap + 2, 2);
        Write(Context, &Address, Cap + 4, 4);
        if (Control & 0x80)
        {
            Write(Context, &Zero, Cap + 8, 4);
            Write(Context, &Data, Cap + 12, 2);
            if (Control & 0x100)
                Write(Context, &Zero, Cap + 16, 4);
        }
        else
        {
            Write(Context, &Data, Cap + 8, 2);
            if (Control & 0x100)
                Write(Context, &Zero, Cap + 12, 4);
        }

        Control |= 1;
        Write(Context, &Control, Cap + 2, 2);
    }

    if (Read(Context, &Command, 4, 2) == 2)
    {
        Command |= 0x0400;
        Write(Context, &Command, 4, 2);
    }

    return Kind;
}

static __inline
VOID
PciMsiDisable(
    _In_ PVOID Context,
    _In_ PPCI_MSI_CONFIG Read,
    _In_ PPCI_MSI_CONFIG Write)
{
    UCHAR Cap;
    USHORT Control, Command;

    Cap = PciMsiFindCapability(Context, Read, 0x11);
    if (Cap && Read(Context, &Control, Cap + 2, 2) == 2)
    {
        Control &= ~0x8000;
        Write(Context, &Control, Cap + 2, 2);
    }

    Cap = PciMsiFindCapability(Context, Read, 0x05);
    if (Cap && Read(Context, &Control, Cap + 2, 2) == 2)
    {
        Control &= ~1;
        Write(Context, &Control, Cap + 2, 2);
    }

    if (Read(Context, &Command, 4, 2) == 2)
    {
        Command &= ~0x0400;
        Write(Context, &Command, 4, 2);
    }
}

/* Is MSI-X, which rules out the line mask registers of some devices, enabled */
static __inline
BOOLEAN
PciMsiXEnabled(
    _In_ PVOID Context,
    _In_ PPCI_MSI_CONFIG Read)
{
    UCHAR Cap = PciMsiFindCapability(Context, Read, 0x11);
    USHORT Control;

    return Cap && Read(Context, &Control, Cap + 2, 2) == 2 && (Control & 0x8000);
}

static __inline
BOOLEAN
PciMsiAnyEnabled(
    _In_ PVOID Context,
    _In_ PPCI_MSI_CONFIG Read)
{
    UCHAR Cap = PciMsiFindCapability(Context, Read, 0x05);
    USHORT Control;

    if (PciMsiXEnabled(Context, Read))
        return TRUE;

    return Cap && Read(Context, &Control, Cap + 2, 2) == 2 && (Control & 1);
}
