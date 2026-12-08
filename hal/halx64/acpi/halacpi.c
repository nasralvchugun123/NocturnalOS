/*
 * PROJECT:     NocturnalOS HAL
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI HAL setup
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES *******************************************************************/

#include <hal.h>
#define NDEBUG
#include <debug.h>

/* DEFINITIONS ****************************************************************/

/* FADT flags */
#define HALP_FADT_HW_REDUCED_ACPI       (1 << 20)

/* ACPI generic address space IDs */
#define HALP_GAS_SYSTEM_MEMORY          0
#define HALP_GAS_SYSTEM_IO              1

#define HALP_FADT_HAS(Fadt, Field) \
    ((Fadt)->Header.Length >= FIELD_OFFSET(FADT, Field) + RTL_FIELD_SIZE(FADT, Field))

/* GLOBALS ********************************************************************/

/* acpi/acpitbl.c: signature of the last table with a bad checksum */
extern ULONG HalpInvalidAcpiTable;

BOOLEAN HalpProcessedACPIPhase0;
BOOLEAN HalpPhysicalMemoryMayAppearAbove4GB;

/* Normalized copy of the FADT, zero filled past what the firmware provides */
FADT HalpFixedAcpiDescTable;
static ULONG HalpFadtNormalizedFields;

PDEBUG_PORT_TABLE HalpDebugPortTable;
PACPI_SRAT HalpAcpiSrat;
PBOOT_TABLE HalpSimpleBootFlagTable;

PHYSICAL_ADDRESS HalpMaxHotPlugMemoryAddress;
PHYSICAL_ADDRESS HalpLowStubPhysicalAddress;
PHARDWARE_PTE HalpPteForFlush;
PVOID HalpVirtAddrForFlush;
PVOID HalpLowStub;

/* ISA IRQ to global system interrupt, identity unless the MADT overrides it */
ULONG HalpPicVectorRedirect[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

/* This determines the HAL type */
BOOLEAN HalDisableFirmwareMapper = TRUE;
PWCHAR HalHardwareIdString = L"acpipic_up";
PWCHAR HalName = L"ACPI Compatible Eisa/Isa HAL";

/* FADT ***********************************************************************/

/**
 * @brief
 * Makes one register block available through both FADT encodings.
 *
 * ACPI 1.0 only has the 32-bit I/O port fields, ACPI 2.0+ adds generic
 * address structures that take precedence and may be the only ones filled
 * (hardware reduced platforms, MMIO register blocks).
 */
static
VOID
HalpNormalizeFadtBlock(
    _Inout_ PULONG LegacyPort,
    _Inout_ PGEN_ADDR Extended,
    _In_ UCHAR LegacyLength)
{
    if (Extended->Address.QuadPart != 0)
    {
        /*
         * Fill the port field from the extended block when only the latter
         * exists. When both exist and disagree the port is kept: real
         * firmware gets the 32-bit fields right more often (ACPICA default).
         */
        if ((*LegacyPort == 0) &&
            (Extended->AddressSpaceID == HALP_GAS_SYSTEM_IO) &&
            (Extended->Address.QuadPart <= 0xFFFF))
        {
            *LegacyPort = (ULONG)Extended->Address.QuadPart;
            HalpFadtNormalizedFields++;
        }
    }
    else if (*LegacyPort != 0)
    {
        /* ACPI 1.0 style table, build the generic address from the port */
        Extended->AddressSpaceID = HALP_GAS_SYSTEM_IO;
        Extended->BitWidth = (UCHAR)(LegacyLength * 8);
        Extended->BitOffset = 0;
        Extended->Reserved = 0;
        Extended->Address.QuadPart = *LegacyPort;
        HalpFadtNormalizedFields++;
    }
}

/**
 * @brief
 * Copies the firmware FADT into HalpFixedAcpiDescTable and fills both
 * representations of every register block.
 */
static
VOID
HalpInitializeFadt(
    _In_ PFADT Fadt)
{
    PFADT Local = &HalpFixedAcpiDescTable;
    ULONG Length;

    /* Older FADTs are shorter, newer ones longer: copy what we know about */
    RtlZeroMemory(Local, sizeof(*Local));
    Length = min(Fadt->Header.Length, sizeof(*Local));
    RtlCopyMemory(Local, Fadt, Length);

    /* Fields past the firmware's table stay zero and are not reported as present */
    if (!HALP_FADT_HAS(Fadt, x_gp1_blk))
        return;

    HalpNormalizeFadtBlock(&Local->pm1a_evt_blk_io_port, &Local->x_pm1a_evt_blk, Local->pm1_evt_len);
    HalpNormalizeFadtBlock(&Local->pm1b_evt_blk_io_port, &Local->x_pm1b_evt_blk, Local->pm1_evt_len);
    HalpNormalizeFadtBlock(&Local->pm1a_ctrl_blk_io_port, &Local->x_pm1a_ctrl_blk, Local->pm1_ctrl_len);
    HalpNormalizeFadtBlock(&Local->pm1b_ctrl_blk_io_port, &Local->x_pm1b_ctrl_blk, Local->pm1_ctrl_len);
    HalpNormalizeFadtBlock(&Local->pm2_ctrl_blk_io_port, &Local->x_pm2_ctrl_blk, Local->pm2_ctrl_len);
    HalpNormalizeFadtBlock(&Local->pm_tmr_blk_io_port, &Local->x_pm_tmr_blk, Local->pm_tmr_len);
    HalpNormalizeFadtBlock(&Local->gp0_blk_io_port, &Local->x_gp0_blk, Local->gp0_blk_len);
    HalpNormalizeFadtBlock(&Local->gp1_blk_io_port, &Local->x_gp1_blk, Local->gp1_blk_len);
}

static
PCSTR
HalpGetAcpiVersionString(
    _In_ PFADT Fadt)
{
    /*
     * v1.0+: Revision is major version.
     * v5.1+: minor_revision is minor version.
     * v6.4+: errata bits are errata version.
     */
    UCHAR Minor = HALP_FADT_HAS(Fadt, minor_revision) ? Fadt->minor_revision : 0;

    switch (Fadt->Header.Revision)
    {
        case 1: return "1.0-1.0b";
        case 3: return "1.5-2.0_C";
        case 4: return "3.0-4.0_A";
        case 5: return (Minor == 0) ? "5.0-5.0_B" : (Minor == 1) ? "5.1-5.1_B" : NULL;
        case 6:
            switch (Minor & 0x0F)
            {
                case 0: return "6.0-6.0_A";
                case 1: return "6.1-6.1_A";
                case 2: return "6.2-6.2_B";
                case 3: return "6.3-6.3_A";
                case 4: return (Minor & 0xF0) ? "6.4_A" : "6.4";
                case 5: return "6.5-6.6";
                default: return NULL;
            }
        default:
            return NULL;
    }
}

/* SRAT / BOOT ****************************************************************/

VOID
NTAPI
HalpNumaInitializeStaticConfiguration(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    HalpAcpiSrat = HalAcpiGetTable(LoaderBlock, SRAT_SIGNATURE);
}

VOID
NTAPI
HalpDynamicSystemResourceConfiguration(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    /* Hot plug memory ranges come from the SRAT, which NUMA already fetched */
    if (!HalpAcpiSrat)
        HalpAcpiSrat = HalAcpiGetTable(LoaderBlock, SRAT_SIGNATURE);
}

VOID
NTAPI
HalpInitBootTable(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PBOOT_TABLE BootTable;

    /* Simple Boot Flag specification: the CMOS index must not hit the RTC registers */
    BootTable = HalAcpiGetTable(LoaderBlock, BOOT_SIGNATURE);
    if (BootTable &&
        (BootTable->Header.Length >= sizeof(BOOT_TABLE)) &&
        (BootTable->CMOSIndex >= 9))
    {
        HalpSimpleBootFlagTable = BootTable;
        DPRINT1("ACPI: Simple Boot Flag table at CMOS index %u (not used)\n",
                BootTable->CMOSIndex);
    }
    else
    {
        HalpSimpleBootFlagTable = NULL;
    }
}

/* PHASE 0 ********************************************************************/

VOID
NTAPI
HaliAcpiTimerInit(IN ULONG TimerPort,
                  IN ULONG TimerValExt)
{
    PAGED_CODE();

    if (!TimerPort)
    {
        TimerPort = HalpFixedAcpiDescTable.pm_tmr_blk_io_port;
        TimerValExt = HalpFixedAcpiDescTable.flags & ACPI_TMR_VAL_EXT;
    }

    if (TimerPort)
    {
        DPRINT1("ACPI: PM timer at port 0x%lx, %u bits\n", TimerPort, TimerValExt ? 32 : 24);
    }
    else
    {
        /* Hardware reduced ACPI and some MMIO-only FADTs have no PM timer */
        DPRINT1("ACPI: no PM timer I/O port\n");
    }

    /* FIXME: Now proceed to the timer initialization */
    //HalaAcpiTimerInit(TimerPort, TimerValExt);
}

CODE_SEG("INIT")
NTSTATUS
NTAPI
HalpSetupAcpiPhase0(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    NTSTATUS Status;
    PFADT Fadt;
    PCSTR Version;
    PHYSICAL_ADDRESS PhysicalAddress;

    if (HalpProcessedACPIPhase0)
        return STATUS_SUCCESS;

    /* Find the tables, on whatever firmware this is */
    Status = HalpAcpiTableCacheInit(LoaderBlock);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("HAL: no usable ACPI tables (0x%lx)\n", Status);
        return Status;
    }

    /* The FADT is mandatory on every ACPI system */
    Fadt = HalAcpiGetTable(LoaderBlock, FADT_SIGNATURE);
    if (!Fadt)
    {
        DPRINT1("HAL: Didn't find the FACP\n");
        HalpAcpiDumpTables();
        return STATUS_NOT_FOUND;
    }

    HalpInitializeFadt(Fadt);

    /* Optional tables */
    HalpDebugPortTable = HalAcpiGetTable(LoaderBlock, DBGP_SIGNATURE);
    HalpNumaInitializeStaticConfiguration(LoaderBlock);
    HalpDynamicSystemResourceConfiguration(LoaderBlock);
    if (HalpAcpiSrat)
        DPRINT1("ACPI: SRAT present, NUMA and memory hot plug are not supported yet\n");

    /* Memory above 4 GB matters for DMA later */
    if (HalpMaxHotPlugMemoryAddress.HighPart >= 1)
        HalpPhysicalMemoryMayAppearAbove4GB = TRUE;

    HaliAcpiTimerInit(0, 0);

    /* Processor startup stub, it must be below 1 MB */
    if (!HalpLowStubPhysicalAddress.QuadPart)
    {
        HalpLowStubPhysicalAddress.QuadPart = HalpAllocPhysicalMemory(LoaderBlock,
                                                                      0x100000,
                                                                      HALP_LOW_STUB_SIZE_IN_PAGES,
                                                                      FALSE);
        if (HalpLowStubPhysicalAddress.QuadPart)
        {
            HalpLowStub = HalpMapPhysicalMemory64(HalpLowStubPhysicalAddress,
                                                  HALP_LOW_STUB_SIZE_IN_PAGES);
        }
        else
        {
            DPRINT1("No memory below 1 MB for the processor startup stub\n");
        }
    }

    /* Grab a page for flushes */
    PhysicalAddress.QuadPart = 0x100000;
    HalpVirtAddrForFlush = HalpMapPhysicalMemory64(PhysicalAddress, 1);
    HalpPteForFlush = HalAddressToPte(HalpVirtAddrForFlush);

    HalpProcessedACPIPhase0 = TRUE;

    HalpInitBootTable(LoaderBlock);

    /* Report what this machine has */
    Version = HalpGetAcpiVersionString(&HalpFixedAcpiDescTable);
    if (Version)
    {
        DPRINT1("ACPI v%s detected, OEM '%.6s' '%.8s'\n",
                Version, Fadt->Header.OEMID, Fadt->Header.OEMTableID);
    }
    else
    {
        DPRINT1("ACPI vUnknown_%u_%u detected, OEM '%.6s' '%.8s'\n",
                Fadt->Header.Revision,
                HALP_FADT_HAS(Fadt, minor_revision) ? Fadt->minor_revision : 0,
                Fadt->Header.OEMID, Fadt->Header.OEMTableID);
    }

    if (HalpFixedAcpiDescTable.flags & HALP_FADT_HW_REDUCED_ACPI)
        DPRINT1("ACPI: hardware reduced platform\n");
    if (HalpFadtNormalizedFields)
        DPRINT1("ACPI: %lu FADT register block(s) normalized\n", HalpFadtNormalizedFields);
    if (HalpInvalidAcpiTable)
        DPRINT1("ACPI: table %.4s has a bad checksum, used anyway\n", (PCHAR)&HalpInvalidAcpiTable);

    HalpAcpiDumpTables();

    return STATUS_SUCCESS;
}

/* BUSES **********************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
HalpInitializePciBus(VOID)
{
    /* Setup the PCI stub support */
    HalpInitializePciStubs();

    /* Set the NMI crash flag */
    HalpGetNMICrashFlag();
}

VOID
NTAPI
HalpInitNonBusHandler(VOID)
{
    /* These should be written by the PCI driver later, but we give defaults */
    HalPciTranslateBusAddress = HalpTranslateBusAddress;
    HalPciAssignSlotResources = HalpAssignSlotResources;
    HalFindBusAddressTranslation = HalpFindBusAddressTranslation;
}

CODE_SEG("INIT")
VOID
NTAPI
HalpInitBusHandlers(VOID)
{
    /* On ACPI, we only have a fake PCI bus to worry about */
    HalpInitNonBusHandler();
}

CODE_SEG("INIT")
VOID
NTAPI
HalpBuildAddressMap(VOID)
{
    /* ACPI describes the address map, nothing to build */
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
HalpGetDebugPortTable(VOID)
{
    return ((HalpDebugPortTable) &&
            (HalpDebugPortTable->Header.Length >= sizeof(DEBUG_PORT_TABLE)) &&
            (HalpDebugPortTable->BaseAddress.AddressSpaceID == HALP_GAS_SYSTEM_IO));
}

CODE_SEG("INIT")
ULONG
NTAPI
HalpIs16BitPortDecodeSupported(VOID)
{
    /* All ACPI systems are at least "EISA" so they support this */
    return CM_RESOURCE_PORT_16_BIT_DECODE;
}

/* RESOURCES ******************************************************************/

/**
 * @brief
 * The interrupt the SCI arrives on. It is an ISA IRQ, subject to MADT
 * overrides, when below 16; otherwise it already is a global system interrupt.
 */
static
ULONG
HalpGetSciInterrupt(VOID)
{
    ULONG Sci = HalpFixedAcpiDescTable.sci_int_vector;

    if (Sci < RTL_NUMBER_OF(HalpPicVectorRedirect))
        return HalpPicVectorRedirect[Sci];

    return Sci;
}

VOID
NTAPI
HalpAcpiDetectResourceListSize(OUT PULONG ListSize)
{
    PAGED_CODE();

    /* One element if there is a SCI */
    *ListSize = HalpFixedAcpiDescTable.sci_int_vector ? 1 : 0;
}

NTSTATUS
NTAPI
HalpBuildAcpiResourceList(IN PIO_RESOURCE_REQUIREMENTS_LIST ResourceList)
{
    PIO_RESOURCE_DESCRIPTOR Descriptor;
    ULONG Interrupt;

    PAGED_CODE();
    ASSERT(ResourceList != NULL);

    ResourceList->BusNumber = -1;
    ResourceList->AlternativeLists = 1;
    ResourceList->InterfaceType = PNPBus;
    ResourceList->List[0].Version = 1;
    ResourceList->List[0].Revision = 1;
    ResourceList->List[0].Count = 0;

    if (HalpFixedAcpiDescTable.sci_int_vector)
    {
        /* The SCI is shared, level triggered, active low */
        Descriptor = &ResourceList->List[0].Descriptors[0];
        Descriptor->Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
        Descriptor->Type = CmResourceTypeInterrupt;
        Descriptor->ShareDisposition = CmResourceShareShared;

        Interrupt = HalpGetSciInterrupt();
        Descriptor->u.Interrupt.MinimumVector = Interrupt;
        Descriptor->u.Interrupt.MaximumVector = Interrupt;

        ResourceList->List[0].Count++;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HalpQueryAcpiResourceRequirements(OUT PIO_RESOURCE_REQUIREMENTS_LIST *Requirements)
{
    PIO_RESOURCE_REQUIREMENTS_LIST RequirementsList;
    ULONG Count, ListSize;
    NTSTATUS Status;

    PAGED_CODE();

    HalpAcpiDetectResourceListSize(&Count);

    ListSize = FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List[0].Descriptors) +
               (Count * sizeof(IO_RESOURCE_DESCRIPTOR));
    RequirementsList = ExAllocatePoolWithTag(PagedPool, ListSize, TAG_HAL);
    if (!RequirementsList)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(RequirementsList, ListSize);
    RequirementsList->ListSize = ListSize;

    Status = HalpBuildAcpiResourceList(RequirementsList);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(RequirementsList, TAG_HAL);
        return STATUS_NO_SUCH_DEVICE;
    }

    ASSERT(RequirementsList->List[0].Count == Count);
    *Requirements = RequirementsList;
    return STATUS_SUCCESS;
}

/*
 * @implemented
 */
CODE_SEG("INIT")
VOID
NTAPI
HalReportResourceUsage(VOID)
{
    INTERFACE_TYPE InterfaceType;
    UNICODE_STRING HalString;

    /* FIXME: Initialize DMA 64-bit support */

    /* FIXME: Initialize MCA bus */

    HalpInitializePciBus();

    switch (HalpBusType)
    {
        case MACHINE_TYPE_ISA:
            InterfaceType = Isa;
            break;

        case MACHINE_TYPE_EISA:
            InterfaceType = Eisa;
            break;

        case MACHINE_TYPE_MCA:
            InterfaceType = MicroChannel;
            break;

        default:
            InterfaceType = Internal;
            break;
    }

    RtlInitUnicodeString(&HalString, HalName);
    HalpReportResourceUsage(&HalString, InterfaceType);

    /* Setup PCI debugging and Hibernation */
    HalpRegisterPciDebuggingDeviceInfo();
}

/* EOF */
