/*
 * PROJECT:     NocturnalOS i8042 (ps/2 keyboard-mouse controller) driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Polls the controller for bytes whose interrupt never came
 * FILE:        drivers/input/i8042prt/poll.c
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "i8042prt.h"

#include <debug.h>

/*
 * Some AMD laptops describe IRQ 1 with a polarity the I/O APIC must not be
 * given (Linux keeps quirk tables for it). The keyboard then works in the
 * firmware and dies in the OS. A byte that sits in the controller for a whole
 * period was not taken by an interrupt, so it is taken here.
 */
#define I8042_POLL_MS       10
#define I8042_POLL_DRAIN    16

/* One byte to whoever owns it */
static
VOID
i8042PollTakeByte(
	IN PPORT_DEVICE_EXTENSION Port,
	IN UCHAR PortStatus)
{
	if (PortStatus & MOU_OBF)
	{
		if (Port->Flags & MOUSE_INITIALIZED)
		{
			Port->MousePolled++;
			i8042MouInterruptService(NULL, Port->MouseExtension);
		}
		else
		{
			READ_PORT_UCHAR(Port->DataPort);
		}
	}
	else if (Port->Flags & KEYBOARD_INITIALIZED)
	{
		Port->KeyboardPolled++;
		i8042KbdInterruptService(NULL, Port->KeyboardExtension);
	}
	else
	{
		READ_PORT_UCHAR(Port->DataPort);
	}
}

static
BOOLEAN
NTAPI
i8042PollSynchronized(
	IN PVOID Context)
{
	PPORT_DEVICE_EXTENSION Port = Context;
	UCHAR PortStatus;
	ULONG Count;

	PortStatus = READ_PORT_UCHAR(Port->ControlPort);
	if (PortStatus == 0xFF || !(PortStatus & KBD_OBF))
	{
		Port->PollStale = FALSE;
		return FALSE;
	}

	/* Until polling had to step in once, the interrupt gets a period first */
	if (!Port->KeyboardPolled && !Port->MousePolled && !Port->PollStale)
	{
		Port->PollStale = TRUE;
		return FALSE;
	}

	Port->PollStale = FALSE;

	/* A burst (make and break, a mouse packet) comes out in one go */
	for (Count = 0; Count < I8042_POLL_DRAIN; Count++)
	{
		i8042PollTakeByte(Port, PortStatus);

		PortStatus = READ_PORT_UCHAR(Port->ControlPort);
		if (PortStatus == 0xFF || !(PortStatus & KBD_OBF))
			break;
	}

	return TRUE;
}

static
VOID
NTAPI
i8042PollDpc(
	IN PKDPC Dpc,
	IN PVOID DeferredContext,
	IN PVOID SystemArgument1,
	IN PVOID SystemArgument2)
{
	PPORT_DEVICE_EXTENSION Port = DeferredContext;
	ULONG Keyboard = Port->KeyboardPolled, Mouse = Port->MousePolled;

	UNREFERENCED_PARAMETER(Dpc);
	UNREFERENCED_PARAMETER(SystemArgument1);
	UNREFERENCED_PARAMETER(SystemArgument2);

	if (!Port->HighestDIRQLInterrupt)
		return;

	KeSynchronizeExecution(Port->HighestDIRQLInterrupt, i8042PollSynchronized, Port);

	/* say it once per device, it is the answer to "why is the keyboard dead" */
	if (Keyboard == 0 && Port->KeyboardPolled != 0)
	{
		DPRINT1("i8042: keyboard IRQ (vector 0x%lx, %s) never fired, polling it\n",
			Port->KeyboardInterrupt.Vector,
			Port->KeyboardInterrupt.InterruptMode == LevelSensitive ? "level" : "edge");
	}
	if (Mouse == 0 && Port->MousePolled != 0)
	{
		DPRINT1("i8042: mouse IRQ (vector 0x%lx) never fired, polling it\n",
			Port->MouseInterrupt.Vector);
	}
}

VOID
i8042StartPolling(
	IN PPORT_DEVICE_EXTENSION DeviceExtension)
{
	LARGE_INTEGER DueTime;

	DPRINT1("i8042: keyboard %s%s, mouse %s%s\n",
		(DeviceExtension->Flags & KEYBOARD_PRESENT) ? "present" : "absent",
		(DeviceExtension->Flags & KEYBOARD_INITIALIZED) ? " and connected" : "",
		(DeviceExtension->Flags & MOUSE_PRESENT) ? "present" : "absent",
		(DeviceExtension->Flags & MOUSE_INITIALIZED) ? " and connected" : "");

	if (DeviceExtension->PollStarted || !DeviceExtension->HighestDIRQLInterrupt ||
		!(DeviceExtension->Flags & (KEYBOARD_INITIALIZED | MOUSE_INITIALIZED)))
	{
		return;
	}

	DeviceExtension->PollStarted = TRUE;
	KeInitializeDpc(&DeviceExtension->PollDpc, i8042PollDpc, DeviceExtension);
	KeInitializeTimerEx(&DeviceExtension->PollTimer, NotificationTimer);

	DueTime.QuadPart = -(LONGLONG)I8042_POLL_MS * 10000;
	KeSetTimerEx(&DeviceExtension->PollTimer, DueTime, I8042_POLL_MS, &DeviceExtension->PollDpc);
}
