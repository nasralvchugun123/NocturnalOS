/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel
 * FILE:            ntoskrnl/io/iomgr/iomgr.c
 * PURPOSE:         I/O Manager Initialization and Misc Utility Functions
 *
 * PROGRAMMERS:     David Welch (welch@mcmail.com)
 */

/* INCLUDES ****************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

VOID
NTAPI
IopTimerDispatch(
    IN PKDPC Dpc,
    IN PVOID DeferredContext,
    IN PVOID SystemArgument1,
    IN PVOID SystemArgument2
);

BOOLEAN
NTAPI
WmiInitialize(
    VOID);

VOID
NTAPI
WmipCaptureSMBiosEntryPoint(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock);

/* DATA ********************************************************************/

ULONG IopTraceLevel = 0;
BOOLEAN PnpSystemInit = FALSE;

POBJECT_TYPE IoDeviceObjectType = NULL;
POBJECT_TYPE IoFileObjectType = NULL;
extern POBJECT_TYPE IoControllerObjectType;
ULONG IopCaseInsensitive =
#if (NTDDI_VERSION >= NTDDI_WIN7) || (DLL_EXPORT_VERSION >= _WIN32_WINNT_WIN7)
    TRUE;
#else
    FALSE;
#endif
BOOLEAN IoCountOperations = TRUE;
ULONG IoReadOperationCount = 0;
LARGE_INTEGER IoReadTransferCount = {{0, 0}};
ULONG IoWriteOperationCount = 0;
LARGE_INTEGER IoWriteTransferCount = {{0, 0}};
ULONG IoOtherOperationCount = 0;
LARGE_INTEGER IoOtherTransferCount = {{0, 0}};
KSPIN_LOCK IoStatisticsLock = 0;
ULONG IopAutoReboot;
ULONG IopNumTriageDumpDataBlocks;
PVOID IopTriageDumpDataBlocks[64];

GENERIC_MAPPING IopFileMapping = {
    FILE_GENERIC_READ,
    FILE_GENERIC_WRITE,
    FILE_GENERIC_EXECUTE,
    FILE_ALL_ACCESS};

extern LIST_ENTRY ShutdownListHead;
extern LIST_ENTRY LastChanceShutdownListHead;
extern KSPIN_LOCK ShutdownListLock;
extern POBJECT_TYPE IoAdapterObjectType;
extern ERESOURCE IopDatabaseResource;
ERESOURCE IopSecurityResource;
extern ERESOURCE IopDriverLoadResource;
extern LIST_ENTRY IopDiskFileSystemQueueHead;
extern LIST_ENTRY IopCdRomFileSystemQueueHead;
extern LIST_ENTRY IopTapeFileSystemQueueHead;
extern LIST_ENTRY IopNetworkFileSystemQueueHead;
extern LIST_ENTRY DriverBootReinitListHead;
extern LIST_ENTRY DriverReinitListHead;
extern LIST_ENTRY IopFsNotifyChangeQueueHead;
extern LIST_ENTRY IopErrorLogListHead;
extern LIST_ENTRY IopTimerQueueHead;
extern KDPC IopTimerDpc;
extern KTIMER IopTimer;
extern KSPIN_LOCK IoStatisticsLock;
extern KSPIN_LOCK DriverReinitListLock;
extern KSPIN_LOCK DriverBootReinitListLock;
extern KSPIN_LOCK IopLogListLock;
extern KSPIN_LOCK IopTimerLock;

extern PDEVICE_OBJECT IopErrorLogObject;
extern BOOLEAN PnPBootDriversInitialized;

GENERAL_LOOKASIDE IoLargeIrpLookaside;
GENERAL_LOOKASIDE IoSmallIrpLookaside;
GENERAL_LOOKASIDE IopMdlLookasideList;
extern GENERAL_LOOKASIDE IoCompletionPacketLookaside;

PLOADER_PARAMETER_BLOCK IopLoaderBlock;

/* INIT FUNCTIONS ************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
IopInitLookasideLists(VOID)
{
    ULONG LargeIrpSize, SmallIrpSize, MdlSize;
    LONG i;
    PKPRCB Prcb;
    PGENERAL_LOOKASIDE CurrentList = NULL;

    /* Calculate the sizes */
    LargeIrpSize = sizeof(IRP) + (8 * sizeof(IO_STACK_LOCATION));
    SmallIrpSize = sizeof(IRP) + sizeof(IO_STACK_LOCATION);
    MdlSize = sizeof(MDL) + (23 * sizeof(PFN_NUMBER));

    /* Initialize the Lookaside List for I\O Completion */
    ExInitializeSystemLookasideList(&IoCompletionPacketLookaside,
                                    NonPagedPool,
                                    sizeof(IOP_MINI_COMPLETION_PACKET),
                                    IOC_TAG1,
                                    32,
                                    &ExSystemLookasideListHead);

    /* Initialize the Lookaside List for Large IRPs */
    ExInitializeSystemLookasideList(&IoLargeIrpLookaside,
                                    NonPagedPool,
                                    LargeIrpSize,
                                    IO_LARGEIRP,
                                    64,
                                    &ExSystemLookasideListHead);


    /* Initialize the Lookaside List for Small IRPs */
    ExInitializeSystemLookasideList(&IoSmallIrpLookaside,
                                    NonPagedPool,
                                    SmallIrpSize,
                                    IO_SMALLIRP,
                                    32,
                                    &ExSystemLookasideListHead);

    /* Initialize the Lookaside List for MDLs */
    ExInitializeSystemLookasideList(&IopMdlLookasideList,
                                    NonPagedPool,
                                    MdlSize,
                                    TAG_MDL,
                                    128,
                                    &ExSystemLookasideListHead);

    /* Allocate the global lookaside list buffer */
    CurrentList = ExAllocatePoolWithTag(NonPagedPool,
                                        4 * KeNumberProcessors *
                                        sizeof(GENERAL_LOOKASIDE),
                                        TAG_IO);

    /* Loop all processors */
    for (i = 0; i < KeNumberProcessors; i++)
    {
        /* Get the PRCB for this CPU */
        Prcb = KiProcessorBlock[i];
        DPRINT("Setting up lookaside for CPU: %x, PRCB: %p\n", i, Prcb);

        /* Write IRP credit limit */
        Prcb->LookasideIrpFloat = 512 / KeNumberProcessors;

        /* Set the I/O Completion List */
        Prcb->PPLookasideList[LookasideCompletionList].L = &IoCompletionPacketLookaside;
        if (CurrentList)
        {
            /* Initialize the Lookaside List for mini-packets */
            ExInitializeSystemLookasideList(CurrentList,
                                            NonPagedPool,
                                            sizeof(IOP_MINI_COMPLETION_PACKET),
                                            IO_SMALLIRP_CPU,
                                            32,
                                            &ExSystemLookasideListHead);
            Prcb->PPLookasideList[LookasideCompletionList].P = CurrentList;
            CurrentList++;

        }
        else
        {
            Prcb->PPLookasideList[LookasideCompletionList].P = &IoCompletionPacketLookaside;
        }

        /* Set the Large IRP List */
        Prcb->PPLookasideList[LookasideLargeIrpList].L = &IoLargeIrpLookaside;
        if (CurrentList)
        {
            /* Initialize the Lookaside List for Large IRPs */
            ExInitializeSystemLookasideList(CurrentList,
                                            NonPagedPool,
                                            LargeIrpSize,
                                            IO_LARGEIRP_CPU,
                                            64,
                                            &ExSystemLookasideListHead);
            Prcb->PPLookasideList[LookasideLargeIrpList].P = CurrentList;
            CurrentList++;

        }
        else
        {
            Prcb->PPLookasideList[LookasideLargeIrpList].P = &IoLargeIrpLookaside;
        }

        /* Set the Small IRP List */
        Prcb->PPLookasideList[LookasideSmallIrpList].L = &IoSmallIrpLookaside;
        if (CurrentList)
        {
            /* Initialize the Lookaside List for Small IRPs */
            ExInitializeSystemLookasideList(CurrentList,
                                            NonPagedPool,
                                            SmallIrpSize,
                                            IO_SMALLIRP_CPU,
                                            32,
                                            &ExSystemLookasideListHead);
            Prcb->PPLookasideList[LookasideSmallIrpList].P = CurrentList;
            CurrentList++;

        }
        else
        {
            Prcb->PPLookasideList[LookasideSmallIrpList].P = &IoSmallIrpLookaside;
        }

        /* Set the MDL Completion List */
        Prcb->PPLookasideList[LookasideMdlList].L = &IopMdlLookasideList;
        if (CurrentList)
        {
            /* Initialize the Lookaside List for MDLs */
            ExInitializeSystemLookasideList(CurrentList,
                                            NonPagedPool,
                                            SmallIrpSize,
                                            TAG_MDL,
                                            128,
                                            &ExSystemLookasideListHead);

            Prcb->PPLookasideList[LookasideMdlList].P = CurrentList;
            CurrentList++;

        }
        else
        {
            Prcb->PPLookasideList[LookasideMdlList].P = &IopMdlLookasideList;
        }
    }
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
IopCreateObjectTypes(VOID)
{
    OBJECT_TYPE_INITIALIZER ObjectTypeInitializer;
    UNICODE_STRING Name;

    /* Initialize default settings */
    RtlZeroMemory(&ObjectTypeInitializer, sizeof(ObjectTypeInitializer));
    ObjectTypeInitializer.Length = sizeof(ObjectTypeInitializer);
    ObjectTypeInitializer.PoolType = NonPagedPool;
    ObjectTypeInitializer.InvalidAttributes = OBJ_OPENLINK;
    ObjectTypeInitializer.ValidAccessMask = FILE_ALL_ACCESS;
    ObjectTypeInitializer.UseDefaultObject = TRUE;
    ObjectTypeInitializer.GenericMapping = IopFileMapping;

    /* Do the Adapter Type */
    RtlInitUnicodeString(&Name, L"Adapter");
    if (!NT_SUCCESS(ObCreateObjectType(&Name,
                                       &ObjectTypeInitializer,
                                       NULL,
                                       &IoAdapterObjectType))) return FALSE;

    /* Do the Controller Type */
    RtlInitUnicodeString(&Name, L"Controller");
    ObjectTypeInitializer.DefaultNonPagedPoolCharge = sizeof(CONTROLLER_OBJECT);
    if (!NT_SUCCESS(ObCreateObjectType(&Name,
                                       &ObjectTypeInitializer,
                                       NULL,
                                       &IoControllerObjectType))) return FALSE;

    /* Do the Device Type */
    RtlInitUnicodeString(&Name, L"Device");
    ObjectTypeInitializer.DefaultNonPagedPoolCharge = sizeof(DEVICE_OBJECT);
    ObjectTypeInitializer.DeleteProcedure = IopDeleteDevice;
    ObjectTypeInitializer.ParseProcedure = IopParseDevice;
    ObjectTypeInitializer.SecurityProcedure = IopGetSetSecurityObject;
    ObjectTypeInitializer.CaseInsensitive = TRUE;
    if (!NT_SUCCESS(ObCreateObjectType(&Name,
                                       &ObjectTypeInitializer,
                                       NULL,
                                       &IoDeviceObjectType))) return FALSE;

    /* Initialize the Driver object type */
    RtlInitUnicodeString(&Name, L"Driver");
    ObjectTypeInitializer.DefaultNonPagedPoolCharge = sizeof(DRIVER_OBJECT);
    ObjectTypeInitializer.DeleteProcedure = IopDeleteDriver;
    ObjectTypeInitializer.ParseProcedure = NULL;
    ObjectTypeInitializer.SecurityProcedure = NULL;
    if (!NT_SUCCESS(ObCreateObjectType(&Name,
                                       &ObjectTypeInitializer,
                                       NULL,
                                       &IoDriverObjectType))) return FALSE;

    /* Initialize the I/O Completion object type */
    RtlInitUnicodeString(&Name, L"IoCompletion");
    ObjectTypeInitializer.DefaultNonPagedPoolCharge = sizeof(KQUEUE);
    ObjectTypeInitializer.ValidAccessMask = IO_COMPLETION_ALL_ACCESS;
    ObjectTypeInitializer.InvalidAttributes |= OBJ_PERMANENT;
    ObjectTypeInitializer.GenericMapping = IopCompletionMapping;
    ObjectTypeInitializer.DeleteProcedure = IopDeleteIoCompletion;
    if (!NT_SUCCESS(ObCreateObjectType(&Name,
                                       &ObjectTypeInitializer,
                                       NULL,
                                       &IoCompletionType))) return FALSE;

    /* Initialize the File object type  */
    RtlInitUnicodeString(&Name, L"File");
    ObjectTypeInitializer.DefaultNonPagedPoolCharge = sizeof(FILE_OBJECT);
    ObjectTypeInitializer.InvalidAttributes |= OBJ_EXCLUSIVE;
    ObjectTypeInitializer.MaintainHandleCount = TRUE;
    ObjectTypeInitializer.ValidAccessMask = FILE_ALL_ACCESS;
    ObjectTypeInitializer.GenericMapping = IopFileMapping;
    ObjectTypeInitializer.CloseProcedure = IopCloseFile;
    ObjectTypeInitializer.DeleteProcedure = IopDeleteFile;
    ObjectTypeInitializer.SecurityProcedure = IopGetSetSecurityObject;
    ObjectTypeInitializer.QueryNameProcedure = IopQueryName;
    ObjectTypeInitializer.ParseProcedure = IopParseFile;
    ObjectTypeInitializer.UseDefaultObject = FALSE;
    if (!NT_SUCCESS(ObCreateObjectType(&Name,
                                       &ObjectTypeInitializer,
                                       NULL,
                                       &IoFileObjectType))) return FALSE;

    /* Success */
    return TRUE;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
IopCreateRootDirectories(VOID)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING DirName;
    HANDLE Handle;
    NTSTATUS Status;

    /* Create the '\Driver' object directory */
    RtlInitUnicodeString(&DirName, L"\\Driver");
    InitializeObjectAttributes(&ObjectAttributes,
                               &DirName,
                               OBJ_PERMANENT,
                               NULL,
                               NULL);
    Status = NtCreateDirectoryObject(&Handle,
                                     DIRECTORY_ALL_ACCESS,
                                     &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to create \\Driver directory: 0x%lx\n", Status);
        return FALSE;
    }
    NtClose(Handle);

    /* Create the '\FileSystem' object directory */
    RtlInitUnicodeString(&DirName, L"\\FileSystem");
    InitializeObjectAttributes(&ObjectAttributes,
                               &DirName,
                               OBJ_PERMANENT,
                               NULL,
                               NULL);
    Status = NtCreateDirectoryObject(&Handle,
                                     DIRECTORY_ALL_ACCESS,
                                     &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to create \\FileSystem directory: 0x%lx\n", Status);
        return FALSE;
    }
    NtClose(Handle);

    /* Create the '\FileSystem' object directory */
    RtlInitUnicodeString(&DirName, L"\\FileSystem\\Filters");
    InitializeObjectAttributes(&ObjectAttributes,
                               &DirName,
                               OBJ_PERMANENT,
                               NULL,
                               NULL);
    Status = NtCreateDirectoryObject(&Handle,
                                     DIRECTORY_ALL_ACCESS,
                                     &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Failed to create \\FileSystem\\Filters directory: 0x%lx\n", Status);
        return FALSE;
    }
    NtClose(Handle);

    /* Return success */
    return TRUE;
}

/* Control\PnP\PollBootPartitionTimeout is in milliseconds */
#define IOP_BOOT_PARTITION_POLL_INTERVAL    200
#define IOP_BOOT_PARTITION_MAX_TIMEOUT      180000

CODE_SEG("INIT")
static
LONG
IopGetBootPartitionTimeout(VOID)
{
    UNICODE_STRING KeyName = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\PnP");
    PKEY_VALUE_FULL_INFORMATION Information;
    ULONG Timeout = 0;
    HANDLE KeyHandle;
    NTSTATUS Status;

    Status = IopOpenRegistryKeyEx(&KeyHandle, NULL, &KeyName, KEY_READ);
    if (!NT_SUCCESS(Status))
        return 0;

    Status = IopGetRegistryValue(KeyHandle, L"PollBootPartitionTimeout", &Information);
    if (NT_SUCCESS(Status))
    {
        if (Information->Type == REG_DWORD && Information->DataLength == sizeof(ULONG))
            Timeout = *(PULONG)((PUCHAR)Information + Information->DataOffset);

        ExFreePool(Information);
    }

    ZwClose(KeyHandle);

    if (Timeout < IOP_BOOT_PARTITION_POLL_INTERVAL)
        return 0;

    return (LONG)min(Timeout, IOP_BOOT_PARTITION_MAX_TIMEOUT);
}

static NTSTATUS IopLastBootOpenStatus = STATUS_PENDING;

#ifdef KDBG
VOID
NTAPI
KdbReplayDmesg(
    _In_reads_(TagCount) PCSTR const *Tags,
    _In_ ULONG TagCount,
    _In_ ULONG MaxLines);
#endif

#define IOP_REPORT_DRIVER_PASS  0
#define IOP_REPORT_IDLE_PASS    1
#define IOP_REPORT_OTHER_PASS   2
#define IOP_REPORT_USB_PASS     3
#define IOP_REPORT_MAX_OTHER    8

typedef struct _IOP_BOOT_REPORT
{
    ULONG Pass;
    ULONG Column;
    ULONG Other;
    ULONG Nodes;
    ULONG Pci;
    CHAR Line[100];
} IOP_BOOT_REPORT, *PIOP_BOOT_REPORT;

CODE_SEG("INIT")
static
VOID
IopBootReportCopy(
    _In_ PUNICODE_STRING Source,
    _Out_writes_z_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    ULONG i, Count = Source->Length / sizeof(WCHAR);

    for (i = 0; i < Count && i + 1 < Size; i++)
        Target[i] = (CHAR)Source->Buffer[i];
    Target[i] = ANSI_NULL;
}

CODE_SEG("INIT")
static
VOID
IopBootReportDriverName(
    _In_ PDEVICE_NODE Node,
    _Out_writes_z_(Size) PCHAR Target,
    _In_ ULONG Size)
{
    PDEVICE_OBJECT Attached = Node->PhysicalDeviceObject ? Node->PhysicalDeviceObject->AttachedDevice : NULL;
    USHORT Skip = sizeof(L"\\Driver\\") - sizeof(WCHAR);
    UNICODE_STRING Name;

    Target[0] = ANSI_NULL;

    if (Attached && Attached->DriverObject && Attached->DriverObject->DriverName.Length > Skip)
    {
        Name.Buffer = Attached->DriverObject->DriverName.Buffer + Skip / sizeof(WCHAR);
        Name.Length = Name.MaximumLength = Attached->DriverObject->DriverName.Length - Skip;
        IopBootReportCopy(&Name, Target, Size);
    }
}

CODE_SEG("INIT")
static
BOOLEAN
IopBootReportHasPrefix(
    _In_ PUNICODE_STRING Path,
    _In_ PCWSTR Prefix)
{
    SIZE_T Count = wcslen(Prefix);

    return (Path->Length >= Count * sizeof(WCHAR)) &&
           (_wcsnicmp(Path->Buffer, Prefix, Count) == 0);
}

CODE_SEG("INIT")
static
VOID
IopBootReportFlush(
    _Inout_ PIOP_BOOT_REPORT Report)
{
    if (Report->Column)
        DbgPrint("%s\n", Report->Line);

    Report->Line[0] = ANSI_NULL;
    Report->Column = 0;
}

CODE_SEG("INIT")
static
VOID
IopBootReportAdd(
    _Inout_ PIOP_BOOT_REPORT Report,
    _In_z_ PCSTR Entry,
    _In_ ULONG PerLine)
{
    RtlStringCbCatA(Report->Line, sizeof(Report->Line), Entry);

    if (++Report->Column == PerLine)
        IopBootReportFlush(Report);
}

/* USB host controllers by class code, 0C03xx: returns the programming interface */
CODE_SEG("INIT")
static
BOOLEAN
IopBootReportUsbClass(
    _In_ PDEVICE_NODE Node,
    _Out_ PWCHAR ProgIf)
{
    WCHAR Ids[256];
    ULONG Length = 0;
    PWCHAR Id;

    if (!Node->PhysicalDeviceObject ||
        !NT_SUCCESS(IoGetDeviceProperty(Node->PhysicalDeviceObject,
                                        DevicePropertyCompatibleIDs,
                                        sizeof(Ids) - sizeof(WCHAR),
                                        Ids,
                                        &Length)))
    {
        return FALSE;
    }

    Ids[min(Length / sizeof(WCHAR), RTL_NUMBER_OF(Ids) - 1)] = UNICODE_NULL;

    for (Id = Ids; *Id; Id += wcslen(Id) + 1)
    {
        PWCHAR Cc = wcsstr(Id, L"CC_0C03");

        if (Cc && Cc[7] && Cc[8])
        {
            ProgIf[0] = Cc[7];
            ProgIf[1] = Cc[8];
            return TRUE;
        }
    }

    return FALSE;
}

CODE_SEG("INIT")
static
VOID
IopBootReportNode(
    _In_ PDEVICE_NODE Node,
    _Inout_ PIOP_BOOT_REPORT Report)
{
    PUNICODE_STRING Path = &Node->InstancePath;
    CHAR Entry[80], Service[12], Text[48], Id[10];
    PDEVICE_NODE Child;

    IopBootReportDriverName(Node, Service, sizeof(Service));

    if (Path->Buffer && IopBootReportHasPrefix(Path, L"PCI\\VEN_") && Path->Length >= 21 * sizeof(WCHAR))
    {
        Id[0] = (CHAR)Path->Buffer[8];
        Id[1] = (CHAR)Path->Buffer[9];
        Id[2] = (CHAR)Path->Buffer[10];
        Id[3] = (CHAR)Path->Buffer[11];
        Id[4] = ':';
        Id[5] = (CHAR)Path->Buffer[17];
        Id[6] = (CHAR)Path->Buffer[18];
        Id[7] = (CHAR)Path->Buffer[19];
        Id[8] = (CHAR)Path->Buffer[20];
        Id[9] = ANSI_NULL;

        if (Report->Pass == IOP_REPORT_DRIVER_PASS)
        {
            Report->Nodes++;
            Report->Pci++;
        }

        if (Report->Pass == IOP_REPORT_DRIVER_PASS && Service[0])
        {
            RtlStringCbPrintfA(Entry, sizeof(Entry), "%s/%c%c %-8.8s s%x p%-2lu ",
                               Id,
                               (CHAR)Path->Buffer[Path->Length / sizeof(WCHAR) - 2],
                               (CHAR)Path->Buffer[Path->Length / sizeof(WCHAR) - 1],
                               Service,
                               Node->State,
                               Node->Problem);
            IopBootReportAdd(Report, Entry, 2);
        }
        else if (Report->Pass == IOP_REPORT_IDLE_PASS && !Service[0])
        {
            RtlStringCbPrintfA(Entry, sizeof(Entry), "%s ", Id);
            IopBootReportAdd(Report, Entry, 7);
        }
        else if (Report->Pass == IOP_REPORT_USB_PASS)
        {
            WCHAR ProgIf[2];

            /* 00 UHCI, 10 OHCI, 20 EHCI, 30 xHCI, 40 USB4 */
            if (IopBootReportUsbClass(Node, ProgIf))
            {
                RtlStringCbPrintfA(Entry, sizeof(Entry), "%s/%c%c %-7.7s s%x p%-2lu ",
                                   Id, (CHAR)ProgIf[0], (CHAR)ProgIf[1],
                                   Service[0] ? Service : "-",
                                   Node->State, Node->Problem);
                IopBootReportAdd(Report, Entry, 3);
            }
        }
    }
    else if (Path->Buffer)
    {
        if (Report->Pass == IOP_REPORT_DRIVER_PASS)
            Report->Nodes++;

        if (Report->Pass == IOP_REPORT_OTHER_PASS &&
            Report->Other < IOP_REPORT_MAX_OTHER &&
            (IopBootReportHasPrefix(Path, L"USB\\") ||
             IopBootReportHasPrefix(Path, L"USBSTOR\\") ||
             IopBootReportHasPrefix(Path, L"SCSI\\") ||
             IopBootReportHasPrefix(Path, L"ACPI\\PNP0A08") ||
             IopBootReportHasPrefix(Path, L"ACPI\\PNP0A03")))
        {
            Report->Other++;
            IopBootReportCopy(Path, Text, sizeof(Text));
            RtlStringCbPrintfA(Entry, sizeof(Entry), "%-47s %-8.8s s%x p%lu",
                               Text, Service, Node->State, Node->Problem);
            IopBootReportAdd(Report, Entry, 1);
        }
    }

    for (Child = Node->Child; Child; Child = Child->Sibling)
        IopBootReportNode(Child, Report);
}

/* The screen holds about 37 lines, so this has to fit on one photo */
CODE_SEG("INIT")
static
VOID
IopBootDeviceReport(VOID)
{
    static IOP_BOOT_REPORT Report;
    ULONG Pass;
#ifdef KDBG
    static const PCSTR Tags[] =
    {
        "xHCI", "NVMeStorm", "USBSTOR_", "PCI ", "Boot resources", "Failed to translate",
        "Failed to fixup", "conflict: Memory", "conflict: Bus", "Unable to satisfy",
        /* No ACPI nodes, no PCI root: why the tree stayed empty */
        "ACPI", "AE_", "DSDT", "acpi"
    };
#endif

    DbgPrint("\n=== BOOT DEVICE REPORT, disks %lu ===\n", IoGetConfigurationInformation()->DiskCount);

    for (Pass = IOP_REPORT_DRIVER_PASS; Pass <= IOP_REPORT_USB_PASS; Pass++)
    {
        Report.Pass = Pass;

        if (Pass == IOP_REPORT_DRIVER_PASS)
            DbgPrint("-- PCI with driver: id/slot service state problem\n");
        else if (Pass == IOP_REPORT_IDLE_PASS)
            DbgPrint("-- PCI without driver\n");
        else if (Pass == IOP_REPORT_OTHER_PASS)
            DbgPrint("-- nodes %lu, pci %lu, other\n", Report.Nodes, Report.Pci);
        else
            DbgPrint("-- USB controllers: id/progif service state problem\n");

        IopBootReportNode(IopRootDeviceNode, &Report);
        IopBootReportFlush(&Report);
    }

    /* Last, so that it stays on the screen */
#ifdef KDBG
    KdbReplayDmesg(Tags, RTL_NUMBER_OF(Tags), 12);
#endif

    DbgPrint("=== end of report, photo this screen ===\n");
}

CODE_SEG("INIT")
static
NTSTATUS
IopOpenBootPartition(
    _In_ PUNICODE_STRING DeviceName)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    PFILE_OBJECT FileObject;
    HANDLE FileHandle;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes,
                               DeviceName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);

    Status = ZwOpenFile(&FileHandle,
                        FILE_READ_ATTRIBUTES,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        0,
                        FILE_NON_DIRECTORY_FILE);
    if (Status != IopLastBootOpenStatus)
    {
        IopLastBootOpenStatus = Status;
        DPRINT1("Opening boot partition '%wZ': 0x%08lx\n", DeviceName, Status);
    }
    if (!NT_SUCCESS(Status))
        return Status;

    /* Get the DO */
    Status = ObReferenceObjectByHandle(FileHandle,
                                       0,
                                       IoFileObjectType,
                                       KernelMode,
                                       (PVOID *)&FileObject,
                                       NULL);
    if (!NT_SUCCESS(Status))
    {
        NtClose(FileHandle);
        return Status;
    }

    /* Mark it as the boot partition */
    FileObject->DeviceObject->Flags |= DO_SYSTEM_BOOT_PARTITION;

    /* Save a copy of the DO for the I/O Error Logger */
    ObReferenceObject(FileObject->DeviceObject);
    IopErrorLogObject = FileObject->DeviceObject;

    NtClose(FileHandle);
    ObDereferenceObject(FileObject);
    return STATUS_SUCCESS;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
IopMarkBootPartition(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    STRING DeviceString;
    CHAR Buffer[256];
    UNICODE_STRING DeviceName;
    LARGE_INTEGER Interval;
    NTSTATUS Status;
    LONG Timeout;

    /* Build the ARC device name */
    Status = RtlStringCbPrintfA(Buffer,
                                sizeof(Buffer),
                                "\\ArcName\\%s",
                                LoaderBlock->ArcBootDeviceName);
    if (!NT_SUCCESS(Status)) return FALSE;

    RtlInitAnsiString(&DeviceString, Buffer);
    Status = RtlAnsiStringToUnicodeString(&DeviceName, &DeviceString, TRUE);
    if (!NT_SUCCESS(Status)) return FALSE;

    Timeout = IopGetBootPartitionTimeout();
    Interval.QuadPart = Int32x32To64(IOP_BOOT_PARTITION_POLL_INTERVAL, -10000);

    if (Timeout > 0)
        DPRINT1("Polling up to %ld ms for the boot device\n", Timeout);

    /* A boot disk behind a USB hub can still be enumerating, so name the disks
       that arrived since the last pass and try again until the timeout runs out */
    Status = IopOpenBootPartition(&DeviceName);
    for (;;)
    {
        /* Booted by Ventoy: the image is a file on a stick that may only be
           showing up now. Only tried once no real device took the name. */
        if (!NT_SUCCESS(Status) && NT_SUCCESS(IopVentoyCreateBootDevice(LoaderBlock)))
            Status = IopOpenBootPartition(&DeviceName);

        if (NT_SUCCESS(Status) || Timeout <= 0)
            break;

        KeDelayExecutionThread(KernelMode, FALSE, &Interval);
        Timeout -= IOP_BOOT_PARTITION_POLL_INTERVAL;

        IopCreateArcNames(LoaderBlock);
        Status = IopOpenBootPartition(&DeviceName);
    }

    if (!NT_SUCCESS(Status))
    {
        IopBootDeviceReport();

        /* Without a serial port this screen is the only way out for the log */
        if (LoaderBlock->LoadOptions && strstr(LoaderBlock->LoadOptions, "DEBUGPORT=SCREEN"))
        {
            Interval.QuadPart = Int32x32To64(5 * 60 * 1000, -10000);
            KeDelayExecutionThread(KernelMode, FALSE, &Interval);
        }

        KeBugCheckEx(INACCESSIBLE_BOOT_DEVICE,
                     (ULONG_PTR)&DeviceName,
                     Status,
                     0,
                     0);
    }

    RtlFreeUnicodeString(&DeviceName);
    return TRUE;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
IoInitSystem(IN PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    LARGE_INTEGER ExpireTime;
    NTSTATUS Status;
    CHAR Buffer[256];
    ANSI_STRING NtBootPath, RootString;

    /* Initialize empty NT Boot Path */
    RtlInitEmptyAnsiString(&NtBootPath, Buffer, sizeof(Buffer));

    /* Initialize the lookaside lists */
    IopInitLookasideLists();

    /* Initialize all locks and lists */
    ExInitializeResourceLite(&IopDatabaseResource);
    ExInitializeResourceLite(&IopSecurityResource);
    ExInitializeResourceLite(&IopDriverLoadResource);
    InitializeListHead(&IopDiskFileSystemQueueHead);
    InitializeListHead(&IopCdRomFileSystemQueueHead);
    InitializeListHead(&IopTapeFileSystemQueueHead);
    InitializeListHead(&IopNetworkFileSystemQueueHead);
    InitializeListHead(&DriverBootReinitListHead);
    InitializeListHead(&DriverReinitListHead);
    InitializeListHead(&ShutdownListHead);
    InitializeListHead(&LastChanceShutdownListHead);
    InitializeListHead(&IopFsNotifyChangeQueueHead);
    InitializeListHead(&IopErrorLogListHead);
    KeInitializeSpinLock(&IoStatisticsLock);
    KeInitializeSpinLock(&DriverReinitListLock);
    KeInitializeSpinLock(&DriverBootReinitListLock);
    KeInitializeSpinLock(&ShutdownListLock);
    KeInitializeSpinLock(&IopLogListLock);

    /* Initialize PnP notifications */
    PiInitializeNotifications();

    /* Initialize the reserve IRP */
    if (!IopInitializeReserveIrp(&IopReserveIrpAllocator))
    {
        DPRINT1("IopInitializeReserveIrp failed!\n");
        return FALSE;
    }

    /* Initialize Timer List Lock */
    KeInitializeSpinLock(&IopTimerLock);

    /* Initialize Timer List */
    InitializeListHead(&IopTimerQueueHead);

    /* Initialize the DPC/Timer which will call the other Timer Routines */
    ExpireTime.QuadPart = -10000000;
    KeInitializeDpc(&IopTimerDpc, IopTimerDispatch, NULL);
    KeInitializeTimerEx(&IopTimer, SynchronizationTimer);
    KeSetTimerEx(&IopTimer, ExpireTime, 1000, &IopTimerDpc);

    /* Create Object Types */
    if (!IopCreateObjectTypes())
    {
        DPRINT1("IopCreateObjectTypes failed!\n");
        return FALSE;
    }

    /* Create Object Directories */
    if (!IopCreateRootDirectories())
    {
        DPRINT1("IopCreateRootDirectories failed!\n");
        return FALSE;
    }

    /* Initialize Kernel Shim engine */
    KseInitialize(0, LoaderBlock);

    /* Initialize PnP manager */
    IopInitializePlugPlayServices();

    /* Initialize SHIM engine */
    ApphelpCacheInitialize();

    /* Initialize WMI */
    WmipCaptureSMBiosEntryPoint(LoaderBlock);
    WmiInitialize();

    /* Finish Kernel Shim engine initialization */
    KseInitialize(1, LoaderBlock);

    /* Initialize HAL Root Bus Driver */
    HalInitPnpDriver();

    /* Reenumerate what HAL has added (synchronously)
     * This function call should eventually become a 2nd stage of the PnP initialization */
    PiQueueDeviceAction(IopRootDeviceNode->PhysicalDeviceObject,
                        PiActionEnumRootDevices,
                        NULL,
                        NULL);

    /* Make loader block available for the whole kernel */
    IopLoaderBlock = LoaderBlock;

    /* Load boot start drivers */
    IopInitializeBootDrivers();

    /* Call back drivers that asked for */
    IopReinitializeBootDrivers();

    /* Check if this was a ramdisk boot */
    if (!_strnicmp(LoaderBlock->ArcBootDeviceName, "ramdisk(0)", 10))
    {
        /* Initialize the ramdisk driver */
        IopStartRamdisk(LoaderBlock);
    }

    /* Keep what Ventoy told the loader, the boot image may be a file on a stick */
    IopVentoyCaptureParameters(LoaderBlock);

    /* No one should need loader block any longer */
    IopLoaderBlock = NULL;

    /* Create ARC names for boot devices */
    Status = IopCreateArcNames(LoaderBlock);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("IopCreateArcNames failed: %lx\n", Status);
        return FALSE;
    }

    /* Mark the system boot partition */
    if (!IopMarkBootPartition(LoaderBlock))
    {
        DPRINT1("IopMarkBootPartition failed!\n");
        return FALSE;
    }

    /* The disk subsystem is initialized here and the SystemRoot is set too.
     * We can finally load other drivers from the boot volume. */
    PnPBootDriversInitialized = TRUE;

    /* Load system start drivers */
    IopInitializeSystemDrivers();
    PnpSystemInit = TRUE;

    /* Reinitialize drivers that requested it */
    IopReinitializeDrivers();

    /* Convert SystemRoot from ARC to NT path */
    Status = IopReassignSystemRoot(LoaderBlock, &NtBootPath);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("IopReassignSystemRoot failed: %lx\n", Status);
        return FALSE;
    }

    /* Set the ANSI_STRING for the root path */
    RootString.MaximumLength = NtSystemRoot.MaximumLength / sizeof(WCHAR);
    RootString.Length = 0;
    RootString.Buffer = ExAllocatePoolWithTag(PagedPool,
                                              RootString.MaximumLength,
                                              TAG_IO);

    /* Convert the path into the ANSI_STRING */
    Status = RtlUnicodeStringToAnsiString(&RootString, &NtSystemRoot, FALSE);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlUnicodeStringToAnsiString failed: %lx\n", Status);
        return FALSE;
    }

    /* Assign drive letters */
    IoAssignDriveLetters(LoaderBlock,
                         &NtBootPath,
                         (PUCHAR)RootString.Buffer,
                         &RootString);

    /* Update system root */
    Status = RtlAnsiStringToUnicodeString(&NtSystemRoot, &RootString, FALSE);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("RtlAnsiStringToUnicodeString failed: %lx\n", Status);
        return FALSE;
    }

    /* Load the System DLL and its entrypoints */
    Status = PsLocateSystemDll();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("PsLocateSystemDll failed: %lx\n", Status);
        return FALSE;
    }

    /* Return success */
    return TRUE;
}

BOOLEAN
NTAPI
IoInitializeCrashDump(IN HANDLE PageFileHandle)
{
    UNIMPLEMENTED;
    return FALSE;
}

/* EOF */
