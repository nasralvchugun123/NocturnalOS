/*
 * PROJECT:         ReactOS HAL
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            hal/halx86/generic/reboot.c
 * PURPOSE:         Reboot functions
 * PROGRAMMERS:     Alex Ionescu (alex.ionescu@reactos.org)
 *                  Eric Kohl
 */

/* INCLUDES ******************************************************************/

#include <hal.h>

/* PRIVATE FUNCTIONS *********************************************************/

/*
 * A reset that does not happen leaves the CPU halted with interrupts off:
 * the machine hangs at "restarting" until the power button. The keyboard
 * controller alone is not enough, many laptops have none (or one that does
 * not reset), so the ways Windows and Linux use are tried in turn.
 */

/* FADT flags: the reset register is valid */
#define HALP_FADT_RESET_REG_SUP     0x400

/* Time each way gets to take effect */
#define HALP_RESET_WAIT_US          50000

#ifdef _M_AMD64
/* acpi/halacpi.c: every x64 HAL is an ACPI one */
extern FADT HalpFixedAcpiDescTable;

/* The ACPI reset register (FADT, ACPI 2.0+) */
static VOID
HalpAcpiReset(VOID)
{
    PFADT Fadt = &HalpFixedAcpiDescTable;
    ULONG64 Address;

    if (Fadt->Header.Length < FIELD_OFFSET(FADT, reset_val) + sizeof(Fadt->reset_val) ||
        !(Fadt->flags & HALP_FADT_RESET_REG_SUP))
    {
        return;
    }

    Address = (ULONG64)Fadt->reset_reg.Address.QuadPart;
    if (!Address)
        return;

    switch (Fadt->reset_reg.AddressSpaceID)
    {
        case 0: /* System memory */
        {
            PHYSICAL_ADDRESS Physical;
            PUCHAR Mapping;

            Physical.QuadPart = (LONGLONG)(Address & ~(ULONG64)(PAGE_SIZE - 1));
            Mapping = HalpMapPhysicalMemory64(Physical, 1);
            if (Mapping)
                WRITE_REGISTER_UCHAR(Mapping + (Address & (PAGE_SIZE - 1)), Fadt->reset_val);
            break;
        }

        case 1: /* System I/O */
            if (Address <= 0xFFFF)
                WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)Address, Fadt->reset_val);
            break;

        case 2: /* PCI configuration space of bus 0 */
        {
            ULONG Device = (ULONG)(Address >> 32) & 0x1F;
            ULONG Function = (ULONG)(Address >> 16) & 0x7;
            ULONG Offset = (ULONG)Address & 0xFF;

            WRITE_PORT_ULONG((PULONG)0xCF8,
                             0x80000000 | (Device << 11) | (Function << 8) | (Offset & 0xFC));
            WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)(0xCFC + (Offset & 3)), Fadt->reset_val);
            break;
        }

        default:
            break;
    }

    KeStallExecutionProcessor(HALP_RESET_WAIT_US);
}
#endif

static VOID
HalpWriteResetCommand(VOID)
{
    ULONG i;

    /* Wait (briefly) for the keyboard controller to take a command; one
     * that is not there reads 0xFF and is skipped quickly */
    for (i = 0; i < 10000; i++)
    {
        UCHAR Status = READ_PORT_UCHAR((PUCHAR)0x64);

        if (Status == 0xFF)
            break;
        if (!(Status & 0x02))
            break;
        KeStallExecutionProcessor(10);
    }

    /* Generate RESET signal via keyboard controller */
    WRITE_PORT_UCHAR((PUCHAR)0x64, 0xFE);
    KeStallExecutionProcessor(HALP_RESET_WAIT_US);

    /* The chipset reset control register: soft, then full reset */
    WRITE_PORT_UCHAR((PUCHAR)0xCF9, 0x02);
    KeStallExecutionProcessor(50);
    WRITE_PORT_UCHAR((PUCHAR)0xCF9, 0x0E);
    KeStallExecutionProcessor(HALP_RESET_WAIT_US);
}

/* Last resort: no IDT, so the next exception is a triple fault, which resets */
DECLSPEC_NORETURN
static VOID
HalpTripleFault(VOID)
{
#ifdef _M_AMD64
    struct
    {
        USHORT Pad[3];
        USHORT Limit;
        ULONG64 Base;
    } Idtr = { { 0, 0, 0 }, 0, 0 };

    __lidt(&Idtr.Limit);
#else
    struct
    {
        USHORT Pad;
        USHORT Limit;
        ULONG Base;
    } Idtr = { 0, 0, 0 };

    __lidt(&Idtr.Limit);
#endif
    __debugbreak();

    for (;;)
        __halt();
}

DECLSPEC_NORETURN
VOID
HalpReboot(VOID)
{
    PHYSICAL_ADDRESS PhysicalAddress;
    UCHAR Data;
    PVOID ZeroPageMapping;

    /* Map the first physical page */
    PhysicalAddress.QuadPart = 0;
    ZeroPageMapping = HalpMapPhysicalMemory64(PhysicalAddress, 1);

    /* Enable warm reboot */
    ((PUSHORT)ZeroPageMapping)[0x239] = 0x1234;

    /* Lock CMOS Access (and disable interrupts) */
    HalpAcquireCmosSpinLock();

    /* Setup control register B */
    WRITE_PORT_UCHAR((PUCHAR)0x70, 0x0B);
    KeStallExecutionProcessor(1);

    /* Read periodic register and clear the interrupt enable */
    Data = READ_PORT_UCHAR((PUCHAR)0x71);
    WRITE_PORT_UCHAR((PUCHAR)0x71, Data & ~0x40);
    KeStallExecutionProcessor(1);

    /* Setup control register A */
    WRITE_PORT_UCHAR((PUCHAR)0x70, 0x0A);
    KeStallExecutionProcessor(1);

    /* Read divider rate and reset it */
    Data = READ_PORT_UCHAR((PUCHAR)0x71);
    WRITE_PORT_UCHAR((PUCHAR)0x71, (Data & ~0x9) | 0x06);
    KeStallExecutionProcessor(1);

    /* Reset neutral CMOS address */
    WRITE_PORT_UCHAR((PUCHAR)0x70, 0x15);
    KeStallExecutionProcessor(1);

    /* Flush write buffers and reset the machine, whichever way works here */
    KeFlushWriteBuffer();
#ifdef _M_AMD64
    HalpAcpiReset();
#endif
    HalpWriteResetCommand();

    /* Still running: nothing above reset this machine */
    HalpTripleFault();
    UNREACHABLE;
}

/* PUBLIC FUNCTIONS **********************************************************/

#ifndef _MINIHAL_
/*
 * @implemented
 */
VOID
NTAPI
HalReturnToFirmware(
    _In_ FIRMWARE_REENTRY Action)
{
    /* Check what kind of action this is */
    switch (Action)
    {
        /* All recognized actions */
        case HalHaltRoutine:
        case HalPowerDownRoutine:
        case HalRestartRoutine:
        case HalRebootRoutine:
        {
            /* Acquire the display */
            InbvAcquireDisplayOwnership();

            /* Call the internal reboot function */
            HalpReboot();
        }

        /* Anything else */
        default:
        {
            /* Print message and break */
            DbgPrint("HalReturnToFirmware called!\n");
            DbgBreakPoint();
        }
    }
}
#endif // _MINIHAL_

/* EOF */
