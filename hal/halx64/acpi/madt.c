/*
 * PROJECT:     NocturnalOS HAL
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     MADT parsing
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES *******************************************************************/

#include <hal.h>
#include <acpi.h>
/* ACPI_BIOS_ERROR defined in acoutput.h and bugcodes.h */
#undef ACPI_BIOS_ERROR
#include <smp.h>

#define NDEBUG
#include <debug.h>

/* DEFINITIONS ****************************************************************/

/* Local APIC NMI entries kept, one per processor plus the "all" ones is plenty */
#define HALP_MADT_MAX_LOCAL_NMI     64

/* Processor UID that means every processor */
#define HALP_MADT_ALL_PROCESSORS    0xFFFFFFFF

typedef struct _HALP_MADT_LOCAL_NMI
{
    ULONG ProcessorUid;
    USHORT IntiFlags;
    UCHAR Lint;
} HALP_MADT_LOCAL_NMI;

/* GLOBALS ********************************************************************/

/* Defined in generic/misc.c */
extern HALP_APIC_INFO_TABLE HalpApicInfoTable;

PROCESSOR_IDENTITY HalpProcessorIdentity[MAXIMUM_PROCESSORS];

extern ULONG HalpPicVectorRedirect[HALP_ISA_IRQ_COUNT];

static HALP_MADT_LOCAL_NMI HalpMadtLocalNmi[HALP_MADT_MAX_LOCAL_NMI];
static ULONG HalpMadtLocalNmiCount;

/* The table is parsed before debug output works, so it is all reported later */
static BOOLEAN HalpMadtPresent;
static BOOLEAN HalpMadtTruncated;
static BOOLEAN HalpMadtPcatCompat;
static ULONG HalpMadtIgnoredEntries;
static ULONG HalpMadtDisabledProcessors;
static ULONG HalpMadtNmiSources;
static ULONGLONG HalpMadtLapicOverride;

/* ENTRY HANDLERS *************************************************************/

static
VOID
HalpMadtAddProcessor(
    _In_ ULONG ApicId,
    _In_ ULONG ProcessorUid,
    _In_ ULONG Flags)
{
    ULONG Index;

    /* Present processors are enabled, online capable ones only come with hot plug */
    if (!(Flags & ACPI_MADT_ENABLED))
    {
        HalpMadtDisabledProcessors++;
        return;
    }

    /* The local APIC runs in xAPIC mode: 8-bit IDs, 0xFF is the broadcast ID */
    if (ApicId >= 0xFF)
    {
        HalpMadtIgnoredEntries++;
        return;
    }

    /* Firmware can describe a processor with both a local APIC and a local x2APIC entry */
    for (Index = 0; Index < HalpApicInfoTable.ProcessorCount; Index++)
    {
        if (HalpProcessorIdentity[Index].LapicId == ApicId)
            return;
    }

    if (Index >= RTL_NUMBER_OF(HalpProcessorIdentity))
    {
        HalpMadtIgnoredEntries++;
        return;
    }

    HalpProcessorIdentity[Index].ProcessorId = ProcessorUid;
    HalpProcessorIdentity[Index].LapicId = ApicId;
    HalpApicInfoTable.ProcessorCount++;
}

static
VOID
HalpMadtAddIoApic(
    _In_ ACPI_MADT_IO_APIC *IoApic)
{
    C_ASSERT(RTL_FIELD_SIZE(ACPI_MADT_IO_APIC, Id) == 1 &&
             RTL_NUMBER_OF_FIELD(HALP_APIC_INFO_TABLE, IoApicPA) >= 256);

    /* Keep the first unit when an ID is duplicated, some servers do that */
    if ((IoApic->Address == 0) || (HalpApicInfoTable.IoApicPA[IoApic->Id] != 0))
    {
        HalpMadtIgnoredEntries++;
        return;
    }

    HalpApicInfoTable.IoApicPA[IoApic->Id] = IoApic->Address;
    HalpApicInfoTable.IoApicIrqBase[IoApic->Id] = IoApic->GlobalIrqBase;
    HalpApicInfoTable.IOAPICCount++;
}

static
KINTERRUPT_POLARITY
HalpMadtPolarity(
    _In_ USHORT IntiFlags)
{
    switch (IntiFlags & ACPI_MADT_POLARITY_MASK)
    {
        case ACPI_MADT_POLARITY_ACTIVE_HIGH:
            return InterruptActiveHigh;

        case ACPI_MADT_POLARITY_ACTIVE_LOW:
            return InterruptActiveLow;

        default:
            return InterruptPolarityUnknown;
    }
}

static
VOID
HalpMadtAddInterruptOverride(
    _In_ ACPI_MADT_INTERRUPT_OVERRIDE *Override)
{
    ULONG Irq = Override->SourceIrq;

    /* Overrides only exist for ISA IRQs */
    if ((Override->Bus != 0) || (Irq >= HALP_ISA_IRQ_COUNT))
    {
        HalpMadtIgnoredEntries++;
        return;
    }

    HalpPicVectorRedirect[Irq] = Override->GlobalIrq;
    HalpApicInfoTable.IsaIrqGsi[Irq] = Override->GlobalIrq;
    HalpApicInfoTable.IsaIrqPolarity[Irq] = HalpMadtPolarity(Override->IntiFlags);
}

static
VOID
HalpMadtAddLocalNmi(
    _In_ ULONG ProcessorUid,
    _In_ USHORT IntiFlags,
    _In_ UCHAR Lint)
{
    if ((Lint > 1) || (HalpMadtLocalNmiCount >= RTL_NUMBER_OF(HalpMadtLocalNmi)))
    {
        HalpMadtIgnoredEntries++;
        return;
    }

    HalpMadtLocalNmi[HalpMadtLocalNmiCount].ProcessorUid = ProcessorUid;
    HalpMadtLocalNmi[HalpMadtLocalNmiCount].IntiFlags = IntiFlags;
    HalpMadtLocalNmi[HalpMadtLocalNmiCount].Lint = Lint;
    HalpMadtLocalNmiCount++;
}

/* Smallest length an entry type must have to be read */
static
ULONG
HalpMadtEntryMinimumLength(
    _In_ UCHAR Type)
{
    switch (Type)
    {
        case ACPI_MADT_TYPE_LOCAL_APIC:          return sizeof(ACPI_MADT_LOCAL_APIC);
        case ACPI_MADT_TYPE_IO_APIC:             return sizeof(ACPI_MADT_IO_APIC);
        case ACPI_MADT_TYPE_INTERRUPT_OVERRIDE:  return sizeof(ACPI_MADT_INTERRUPT_OVERRIDE);
        case ACPI_MADT_TYPE_NMI_SOURCE:          return sizeof(ACPI_MADT_NMI_SOURCE);
        case ACPI_MADT_TYPE_LOCAL_APIC_NMI:      return sizeof(ACPI_MADT_LOCAL_APIC_NMI);
        case ACPI_MADT_TYPE_LOCAL_APIC_OVERRIDE: return sizeof(ACPI_MADT_LOCAL_APIC_OVERRIDE);
        case ACPI_MADT_TYPE_LOCAL_X2APIC:        return sizeof(ACPI_MADT_LOCAL_X2APIC);
        case ACPI_MADT_TYPE_LOCAL_X2APIC_NMI:    return sizeof(ACPI_MADT_LOCAL_X2APIC_NMI);
        default:                                 return sizeof(ACPI_SUBTABLE_HEADER);
    }
}

/* PARSER *********************************************************************/

/**
 * @brief
 * Walks the interrupt controller entries of the MADT.
 *
 * @remarks
 * Entries are walked by their own length, so entries that grew in newer
 * ACPI revisions and types we do not know (GIC, LoongArch, OEM) are skipped
 * safely. A length running past the table ends the walk.
 */
static
VOID
HalpMadtParseEntries(
    _In_ ACPI_TABLE_MADT *MadtTable)
{
    ACPI_SUBTABLE_HEADER *Entry;
    ULONG_PTR TableEnd;

    TableEnd = (ULONG_PTR)MadtTable + MadtTable->Header.Length;
    Entry = (ACPI_SUBTABLE_HEADER *)(MadtTable + 1);

    while ((ULONG_PTR)Entry < TableEnd)
    {
        if (((ULONG_PTR)(Entry + 1) > TableEnd) ||
            (Entry->Length < sizeof(*Entry)) ||
            ((ULONG_PTR)Entry + Entry->Length > TableEnd))
        {
            HalpMadtTruncated = TRUE;
            return;
        }

        if (Entry->Length < HalpMadtEntryMinimumLength(Entry->Type))
        {
            HalpMadtIgnoredEntries++;
            goto NextEntry;
        }

        switch (Entry->Type)
        {
            case ACPI_MADT_TYPE_LOCAL_APIC:
            {
                ACPI_MADT_LOCAL_APIC *LocalApic = (ACPI_MADT_LOCAL_APIC *)Entry;

                HalpMadtAddProcessor(LocalApic->Id,
                                     LocalApic->ProcessorId,
                                     LocalApic->LapicFlags);
                break;
            }

            case ACPI_MADT_TYPE_LOCAL_X2APIC:
            {
                ACPI_MADT_LOCAL_X2APIC *LocalX2Apic = (ACPI_MADT_LOCAL_X2APIC *)Entry;

                HalpMadtAddProcessor(LocalX2Apic->LocalApicId,
                                     LocalX2Apic->Uid,
                                     LocalX2Apic->LapicFlags);
                break;
            }

            case ACPI_MADT_TYPE_IO_APIC:
                HalpMadtAddIoApic((ACPI_MADT_IO_APIC *)Entry);
                break;

            case ACPI_MADT_TYPE_INTERRUPT_OVERRIDE:
                HalpMadtAddInterruptOverride((ACPI_MADT_INTERRUPT_OVERRIDE *)Entry);
                break;

            case ACPI_MADT_TYPE_NMI_SOURCE:
                /* An I/O APIC input wired to NMI, only reported for now */
                HalpMadtNmiSources++;
                break;

            case ACPI_MADT_TYPE_LOCAL_APIC_NMI:
            {
                ACPI_MADT_LOCAL_APIC_NMI *Nmi = (ACPI_MADT_LOCAL_APIC_NMI *)Entry;

                HalpMadtAddLocalNmi((Nmi->ProcessorId == 0xFF) ? HALP_MADT_ALL_PROCESSORS :
                                                                 Nmi->ProcessorId,
                                    Nmi->IntiFlags,
                                    Nmi->Lint);
                break;
            }

            case ACPI_MADT_TYPE_LOCAL_X2APIC_NMI:
            {
                ACPI_MADT_LOCAL_X2APIC_NMI *Nmi = (ACPI_MADT_LOCAL_X2APIC_NMI *)Entry;

                HalpMadtAddLocalNmi(Nmi->Uid, Nmi->IntiFlags, Nmi->Lint);
                break;
            }

            case ACPI_MADT_TYPE_LOCAL_APIC_OVERRIDE:
            {
                ACPI_MADT_LOCAL_APIC_OVERRIDE *Override = (ACPI_MADT_LOCAL_APIC_OVERRIDE *)Entry;

                HalpMadtLapicOverride = Override->Address;
                break;
            }

            default:
                break;
        }

NextEntry:
        Entry = (ACPI_SUBTABLE_HEADER *)((ULONG_PTR)Entry + Entry->Length);
    }
}

/**
 * @brief
 * Moves the boot processor to the first entry, since NT processor numbers
 * follow the entry order.
 *
 * @remarks
 * When the MADT does not describe the boot processor, only the boot
 * processor is kept so that no other processor is started.
 */
static
VOID
HalpMadtPlaceBootProcessor(VOID)
{
    PROCESSOR_IDENTITY BootProcessor;
    ULONG Index;
    UCHAR BootApicId;

    /* The kernel fills this from CPUID before initializing the processor with the HAL */
    BootApicId = (UCHAR)KeGetCurrentPrcb()->InitialApicId;

    for (Index = 0; Index < HalpApicInfoTable.ProcessorCount; Index++)
    {
        if (HalpProcessorIdentity[Index].LapicId == BootApicId)
            break;
    }

    if (Index == HalpApicInfoTable.ProcessorCount)
    {
        RtlZeroMemory(&BootProcessor, sizeof(BootProcessor));
        BootProcessor.LapicId = BootApicId;
        BootProcessor.ProcessorId = HALP_MADT_ALL_PROCESSORS;
        HalpApicInfoTable.ProcessorCount = 1;
    }
    else
    {
        BootProcessor = HalpProcessorIdentity[Index];
        RtlMoveMemory(&HalpProcessorIdentity[1],
                      &HalpProcessorIdentity[0],
                      Index * sizeof(BootProcessor));
    }

    BootProcessor.BSPCheck = TRUE;
    HalpProcessorIdentity[0] = BootProcessor;
}

VOID
HalpParseApicTables(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    ACPI_TABLE_MADT *MadtTable;

    MadtTable = HalAcpiGetTable(LoaderBlock, APIC_SIGNATURE);
    if (MadtTable && (MadtTable->Header.Length >= sizeof(*MadtTable)))
    {
        HalpMadtPresent = TRUE;
        HalpMadtPcatCompat = !!(MadtTable->Flags & ACPI_MADT_PCAT_COMPAT);
        HalpApicInfoTable.LocalApicPA = MadtTable->Address;
        HalpMadtParseEntries(MadtTable);

        /* The 64-bit override wins, as long as our 32-bit field can hold it */
        if (HalpMadtLapicOverride && (HalpMadtLapicOverride <= MAXULONG))
            HalpApicInfoTable.LocalApicPA = (ULONG)HalpMadtLapicOverride;
    }
    else
    {
        HalpMadtTruncated = TRUE;
    }

    HalpMadtPlaceBootProcessor();
}

/**
 * @brief
 * Tells which local APIC input of a processor is wired to NMI.
 *
 * @param[in] ProcessorIndex
 * NT processor number.
 *
 * @return
 * FALSE when the MADT says nothing for this processor.
 */
BOOLEAN
HalpMadtGetLocalNmi(
    _In_ ULONG ProcessorIndex,
    _Out_ PUCHAR Lint,
    _Out_ PUSHORT IntiFlags)
{
    ULONG Uid, Index;
    BOOLEAN Found = FALSE;

    if (ProcessorIndex >= HalpApicInfoTable.ProcessorCount)
        return FALSE;

    Uid = HalpProcessorIdentity[ProcessorIndex].ProcessorId;

    /* An entry for this very processor wins over one for all of them */
    for (Index = 0; Index < HalpMadtLocalNmiCount; Index++)
    {
        if ((HalpMadtLocalNmi[Index].ProcessorUid == Uid) && (Uid != HALP_MADT_ALL_PROCESSORS))
        {
            *Lint = HalpMadtLocalNmi[Index].Lint;
            *IntiFlags = HalpMadtLocalNmi[Index].IntiFlags;
            return TRUE;
        }

        if (!Found && (HalpMadtLocalNmi[Index].ProcessorUid == HALP_MADT_ALL_PROCESSORS))
        {
            *Lint = HalpMadtLocalNmi[Index].Lint;
            *IntiFlags = HalpMadtLocalNmi[Index].IntiFlags;
            Found = TRUE;
        }
    }

    return Found;
}

VOID
HalpPrintApicTables(VOID)
{
#if DBG
    ULONG i;

    DPRINT1("MADT: %s, local APIC at 0x%08lx%s, PC-AT 8259 %s\n",
            HalpMadtPresent ? "present" : "missing",
            HalpApicInfoTable.LocalApicPA,
            HalpMadtLapicOverride ? " (overridden)" : "",
            HalpMadtPcatCompat ? "present" : "absent");

    DPRINT1("Physical processor count: %lu\n", HalpApicInfoTable.ProcessorCount);
    for (i = 0; i < HalpApicInfoTable.ProcessorCount; i++)
    {
        DPRINT1(" Processor %lu: ProcessorId %u, LapicId %u, ProcessorStarted %u, BSPCheck %u, ProcessorPrcb %p\n",
                i,
                HalpProcessorIdentity[i].ProcessorId,
                HalpProcessorIdentity[i].LapicId,
                HalpProcessorIdentity[i].ProcessorStarted,
                HalpProcessorIdentity[i].BSPCheck,
                HalpProcessorIdentity[i].ProcessorPrcb);
    }

    for (i = 0; i < HALP_APIC_INFO_TABLE_IOAPIC_NUMBER; i++)
    {
        if (HalpApicInfoTable.IoApicPA[i] != 0)
        {
            DPRINT1(" I/O APIC %lu: Address 0x%08lx, GlobalIrqBase %lu\n",
                    i,
                    HalpApicInfoTable.IoApicPA[i],
                    HalpApicInfoTable.IoApicIrqBase[i]);
        }
    }

    for (i = 0; i < HalpMadtLocalNmiCount; i++)
    {
        DPRINT1(" Local NMI: processor UID 0x%lx on LINT%u, flags 0x%x\n",
                HalpMadtLocalNmi[i].ProcessorUid,
                HalpMadtLocalNmi[i].Lint,
                HalpMadtLocalNmi[i].IntiFlags);
    }

    if (HalpMadtDisabledProcessors || HalpMadtNmiSources)
    {
        DPRINT1(" Disabled processors: %lu, I/O APIC NMI sources: %lu\n",
                HalpMadtDisabledProcessors,
                HalpMadtNmiSources);
    }

    if (HalpMadtTruncated || (HalpMadtIgnoredEntries != 0))
    {
        DPRINT1("MADT missing or malformed: %u, entries ignored: %lu\n",
                HalpMadtTruncated,
                HalpMadtIgnoredEntries);
    }
#endif
}

/* EOF */
