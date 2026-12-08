/*
 * PROJECT:     NocturnalOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot from an ISO image that Ventoy started off a USB stick
 *
 * Under Ventoy the firmware read the ISO through a virtual block device that
 * vanishes with the boot services. The kernel only has the real stick, so the
 * ISO file is mapped back from the fragment table Ventoy left behind: a
 * read-only \Device\CdRomN whose sectors are forwarded to the stick's whole
 * disk device. CDFS mounts on it like on any CD and the ARC boot name points
 * at it, so SystemRoot, drive letters and the rest work unchanged. The USB
 * stack and CDFS are boot drivers on the boot media already.
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#include <ntddcdrm.h>
#include <ntstrsafe.h>
#include <ventoy.h>

#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

#define TAG_VENTOY              'ytnV'

/* Largest read sent to the stick at once, the disk class splits it further */
#define VENTOY_MAX_TRANSFER     (128 * 1024)

/* A few disk numbers may be holes left by devices that went away */
#define VENTOY_EXTRA_DISKS      8

typedef struct _VENTOY_IMAGE_EXTENSION
{
    PDEVICE_OBJECT TargetDevice;        /* top of the stick's disk stack */
    PFILE_OBJECT TargetFile;            /* keeps TargetDevice referenced */
    ULONG DiskSectorSize;
    ULONG ImageSectorSize;
    ULONGLONG ImageSectors;
    ULONG DeviceNumber;
    ULONG RegionCount;
    PVENTOY_IMAGE_REGION Regions;
    ULONG LastRegion;                   /* reads are mostly sequential */
    KSPIN_LOCK QueueLock;
    LIST_ENTRY QueueHead;
    KSEMAPHORE QueueSemaphore;
} VENTOY_IMAGE_EXTENSION, *PVENTOY_IMAGE_EXTENSION;

static PVENTOY_HANDOFF IopVentoyHandoff;
static PDRIVER_OBJECT IopVentoyDriver;
static PDEVICE_OBJECT IopVentoyDevice;

/* PRIVATE FUNCTIONS *********************************************************/

static
NTSTATUS
IopVentoyDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG IoControlCode,
    _Out_writes_bytes_opt_(OutputLength) PVOID Output,
    _In_ ULONG OutputLength)
{
    IO_STATUS_BLOCK IoStatusBlock;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IoControlCode,
                                        DeviceObject,
                                        NULL,
                                        0,
                                        Output,
                                        OutputLength,
                                        FALSE,
                                        &Event,
                                        &IoStatusBlock);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* the stick is removable media, a pending verify must not fail us */
    IoGetNextIrpStackLocation(Irp)->Flags |= SL_OVERRIDE_VERIFY_VOLUME;

    Status = IoCallDriver(DeviceObject, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatusBlock.Status;
    }

    return Status;
}

static
NTSTATUS
IopVentoyReadDisk(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length)
{
    IO_STATUS_BLOCK IoStatusBlock;
    LARGE_INTEGER StartingOffset;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    StartingOffset.QuadPart = (LONGLONG)Offset;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_READ,
                                       DeviceObject,
                                       Buffer,
                                       Length,
                                       &StartingOffset,
                                       &Event,
                                       &IoStatusBlock);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    IoGetNextIrpStackLocation(Irp)->Flags |= SL_OVERRIDE_VERIFY_VOLUME;

    Status = IoCallDriver(DeviceObject, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatusBlock.Status;
    }

    if (NT_SUCCESS(Status) && IoStatusBlock.Information != Length)
        Status = STATUS_UNEXPECTED_IO_ERROR;

    return Status;
}

static
PVENTOY_IMAGE_REGION
IopVentoyFindRegion(
    _In_ PVENTOY_IMAGE_EXTENSION Extension,
    _In_ ULONGLONG ImageSector)
{
    ULONG Index = Extension->LastRegion;
    ULONG Tried;

    for (Tried = 0; Tried < Extension->RegionCount; Tried++)
    {
        PVENTOY_IMAGE_REGION Region = &Extension->Regions[Index];

        if (ImageSector >= Region->ImageStartSector &&
            ImageSector < (ULONGLONG)Region->ImageStartSector + Region->ImageSectorCount)
        {
            Extension->LastRegion = Index;
            return Region;
        }

        if (++Index == Extension->RegionCount)
            Index = 0;
    }

    return NULL;
}

/* Only the worker thread calls this, at PASSIVE_LEVEL */
static
NTSTATUS
IopVentoyReadImage(
    _In_ PVENTOY_IMAGE_EXTENSION Extension,
    _In_ ULONGLONG Offset,
    _Out_writes_bytes_(Length) PUCHAR Buffer,
    _In_ ULONG Length)
{
    ULONG SectorSize = Extension->ImageSectorSize;
    ULONGLONG Sector = Offset / SectorSize;
    ULONG Remaining = Length / SectorSize;
    NTSTATUS Status;

    while (Remaining)
    {
        PVENTOY_IMAGE_REGION Region = IopVentoyFindRegion(Extension, Sector);
        ULONGLONG DiskOffset;
        ULONG Count;

        if (!Region)
        {
            /* Ventoy describes the whole file, a hole is a broken table */
            DPRINT1("Ventoy: image sector %I64u is not mapped\n", Sector);
            return STATUS_DEVICE_DATA_ERROR;
        }

        Count = (ULONG)min((ULONGLONG)Remaining,
                           (ULONGLONG)Region->ImageStartSector + Region->ImageSectorCount - Sector);
        Count = min(Count, VENTOY_MAX_TRANSFER / SectorSize);

        DiskOffset = Region->DiskStartSector * Extension->DiskSectorSize +
                     (Sector - Region->ImageStartSector) * SectorSize;

        Status = IopVentoyReadDisk(Extension->TargetDevice,
                                   DiskOffset,
                                   Buffer,
                                   Count * SectorSize);
        if (!NT_SUCCESS(Status))
            return Status;

        Buffer += Count * SectorSize;
        Sector += Count;
        Remaining -= Count;
    }

    return STATUS_SUCCESS;
}

static
VOID
NTAPI
IopVentoyWorker(
    _In_ PVOID Context)
{
    PVENTOY_IMAGE_EXTENSION Extension = Context;

    for (;;)
    {
        PIO_STACK_LOCATION Stack;
        PLIST_ENTRY Entry;
        NTSTATUS Status;
        PUCHAR Buffer;
        PIRP Irp;

        KeWaitForSingleObject(&Extension->QueueSemaphore, Executive, KernelMode, FALSE, NULL);

        Entry = ExInterlockedRemoveHeadList(&Extension->QueueHead, &Extension->QueueLock);
        if (!Entry)
            continue;

        Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);
        Stack = IoGetCurrentIrpStackLocation(Irp);

        Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, HighPagePriority);
        if (!Buffer)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            Irp->IoStatus.Information = 0;
        }
        else
        {
            Status = IopVentoyReadImage(Extension,
                                        (ULONGLONG)Stack->Parameters.Read.ByteOffset.QuadPart,
                                        Buffer,
                                        Stack->Parameters.Read.Length);
            Irp->IoStatus.Information = NT_SUCCESS(Status) ? Stack->Parameters.Read.Length : 0;
        }

        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_DISK_INCREMENT);
    }
}

static
NTSTATUS
IopVentoyCompleteIrp(
    _In_ PIRP Irp,
    _In_ NTSTATUS Status,
    _In_ ULONG_PTR Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
IopVentoyDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, 0);
}

static
NTSTATUS
NTAPI
IopVentoyDispatchRead(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PVENTOY_IMAGE_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONGLONG ImageBytes = Extension->ImageSectors * Extension->ImageSectorSize;
    LONGLONG Offset = Stack->Parameters.Read.ByteOffset.QuadPart;
    ULONG Length = Stack->Parameters.Read.Length;

    if (Length == 0)
        return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, 0);

    if (Offset < 0 ||
        (Offset % Extension->ImageSectorSize) != 0 ||
        (Length % Extension->ImageSectorSize) != 0 ||
        !Irp->MdlAddress)
    {
        return IopVentoyCompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0);
    }

    if ((ULONGLONG)Offset >= ImageBytes || Length > ImageBytes - (ULONGLONG)Offset)
        return IopVentoyCompleteIrp(Irp, STATUS_END_OF_FILE, 0);

    /* the stick is read synchronously, so that happens on our own thread */
    IoMarkIrpPending(Irp);
    ExInterlockedInsertTailList(&Extension->QueueHead,
                                &Irp->Tail.Overlay.ListEntry,
                                &Extension->QueueLock);
    KeReleaseSemaphore(&Extension->QueueSemaphore, IO_NO_INCREMENT, 1, FALSE);
    return STATUS_PENDING;
}

static
NTSTATUS
NTAPI
IopVentoyDispatchWrite(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return IopVentoyCompleteIrp(Irp, STATUS_MEDIA_WRITE_PROTECTED, 0);
}

static
VOID
IopVentoyLbaToMsf(
    _In_ ULONGLONG Lba,
    _Out_writes_(4) PUCHAR Address)
{
    /* MSF counts from the 2 s lead-in, and runs out at 255 minutes */
    ULONGLONG Frames = min(Lba + 150, 255ULL * 60 * 75 + 59 * 75 + 74);

    Address[0] = 0;
    Address[1] = (UCHAR)(Frames / (60 * 75));
    Address[2] = (UCHAR)((Frames / 75) % 60);
    Address[3] = (UCHAR)(Frames % 75);
}

static
VOID
IopVentoyFillGeometry(
    _In_ PVENTOY_IMAGE_EXTENSION Extension,
    _Out_ PDISK_GEOMETRY Geometry)
{
    Geometry->MediaType = RemovableMedia;
    Geometry->TracksPerCylinder = 64;
    Geometry->SectorsPerTrack = 32;
    Geometry->BytesPerSector = Extension->ImageSectorSize;
    Geometry->Cylinders.QuadPart = (LONGLONG)(Extension->ImageSectors / (64 * 32));
}

static
NTSTATUS
NTAPI
IopVentoyDispatchDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PVENTOY_IMAGE_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG OutputLength = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID Output = Irp->AssociatedIrp.SystemBuffer;

    switch (Stack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_CDROM_CHECK_VERIFY:
        case IOCTL_DISK_CHECK_VERIFY:
        case IOCTL_STORAGE_CHECK_VERIFY:
        case IOCTL_STORAGE_CHECK_VERIFY2:
        {
            /* the image cannot change under us */
            if (OutputLength >= sizeof(ULONG))
            {
                *(PULONG)Output = 0;
                return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, sizeof(ULONG));
            }
            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, 0);
        }

        case IOCTL_CDROM_GET_DRIVE_GEOMETRY:
        case IOCTL_DISK_GET_DRIVE_GEOMETRY:
        {
            if (OutputLength < sizeof(DISK_GEOMETRY))
                return IopVentoyCompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            IopVentoyFillGeometry(Extension, Output);
            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, sizeof(DISK_GEOMETRY));
        }

        case IOCTL_CDROM_GET_DRIVE_GEOMETRY_EX:
        case IOCTL_DISK_GET_DRIVE_GEOMETRY_EX:
        {
            PDISK_GEOMETRY_EX GeometryEx = Output;

            if (OutputLength < FIELD_OFFSET(DISK_GEOMETRY_EX, Data))
                return IopVentoyCompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            IopVentoyFillGeometry(Extension, &GeometryEx->Geometry);
            GeometryEx->DiskSize.QuadPart =
                (LONGLONG)(Extension->ImageSectors * Extension->ImageSectorSize);
            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, FIELD_OFFSET(DISK_GEOMETRY_EX, Data));
        }

        case IOCTL_DISK_GET_LENGTH_INFO:
        {
            PGET_LENGTH_INFORMATION LengthInfo = Output;

            if (OutputLength < sizeof(GET_LENGTH_INFORMATION))
                return IopVentoyCompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            LengthInfo->Length.QuadPart =
                (LONGLONG)(Extension->ImageSectors * Extension->ImageSectorSize);
            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, sizeof(GET_LENGTH_INFORMATION));
        }

        case IOCTL_CDROM_READ_TOC:
        {
            /* one data track from LBA 0, then the lead-out */
            PCDROM_TOC Toc = Output;
            ULONG Size = FIELD_OFFSET(CDROM_TOC, TrackData) + 2 * sizeof(TRACK_DATA);

            if (OutputLength < Size)
                return IopVentoyCompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            RtlZeroMemory(Toc, Size);
            Toc->Length[0] = (UCHAR)((Size - 2) >> 8);
            Toc->Length[1] = (UCHAR)(Size - 2);
            Toc->FirstTrack = 1;
            Toc->LastTrack = 1;

            Toc->TrackData[0].Control = 4;
            Toc->TrackData[0].Adr = 1;
            Toc->TrackData[0].TrackNumber = 1;
            IopVentoyLbaToMsf(0, Toc->TrackData[0].Address);

            Toc->TrackData[1].Control = 4;
            Toc->TrackData[1].Adr = 1;
            Toc->TrackData[1].TrackNumber = 0xAA;
            IopVentoyLbaToMsf(Extension->ImageSectors, Toc->TrackData[1].Address);

            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, Size);
        }

        case IOCTL_CDROM_GET_LAST_SESSION:
        {
            /* single session at LBA 0, the address is a big endian LBA here */
            PCDROM_TOC_SESSION_DATA Session = Output;

            if (OutputLength < sizeof(CDROM_TOC_SESSION_DATA))
                return IopVentoyCompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            RtlZeroMemory(Session, sizeof(*Session));
            Session->Length[1] = sizeof(*Session) - 2;
            Session->FirstCompleteSession = 1;
            Session->LastCompleteSession = 1;
            Session->TrackData[0].Control = 4;
            Session->TrackData[0].Adr = 1;
            Session->TrackData[0].TrackNumber = 1;
            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, sizeof(*Session));
        }

        case IOCTL_STORAGE_GET_DEVICE_NUMBER:
        {
            PSTORAGE_DEVICE_NUMBER Number = Output;

            if (OutputLength < sizeof(STORAGE_DEVICE_NUMBER))
                return IopVentoyCompleteIrp(Irp, STATUS_BUFFER_TOO_SMALL, 0);

            Number->DeviceType = FILE_DEVICE_CD_ROM;
            Number->DeviceNumber = Extension->DeviceNumber;
            Number->PartitionNumber = ULONG_MAX;
            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, sizeof(STORAGE_DEVICE_NUMBER));
        }

        case IOCTL_DISK_IS_WRITABLE:
            return IopVentoyCompleteIrp(Irp, STATUS_MEDIA_WRITE_PROTECTED, 0);

        case IOCTL_STORAGE_MEDIA_REMOVAL:
        case IOCTL_STORAGE_EJECTION_CONTROL:
            return IopVentoyCompleteIrp(Irp, STATUS_SUCCESS, 0);

        default:
            /* READ_TOC_EX included: CDFS falls back to READ_TOC */
            return IopVentoyCompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
}

static
NTSTATUS
NTAPI
IopVentoyDispatchUnsupported(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    return IopVentoyCompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
}

static
NTSTATUS
NTAPI
IopVentoyDriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = IopVentoyDispatchUnsupported;

    DriverObject->MajorFunction[IRP_MJ_CREATE] = IopVentoyDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = IopVentoyDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = IopVentoyDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_READ] = IopVentoyDispatchRead;
    DriverObject->MajorFunction[IRP_MJ_WRITE] = IopVentoyDispatchWrite;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = IopVentoyDispatchDeviceControl;

    IopVentoyDriver = DriverObject;
    return STATUS_SUCCESS;
}

/* The stick: Ventoy's size, and its GUID and signature in sector 0 */
CODE_SEG("INIT")
static
NTSTATUS
IopVentoyOpenStick(
    _In_ ULONG DiskNumber,
    _Out_ PFILE_OBJECT *FileObject,
    _Out_ PDEVICE_OBJECT *DeviceObject)
{
    PVENTOY_OS_PARAM Param = &IopVentoyHandoff->OsParam;
    ULONG SectorSize = IopVentoyHandoff->Location.DiskSectorSize;
    GET_LENGTH_INFORMATION LengthInfo;
    UNICODE_STRING DeviceName;
    WCHAR Buffer[64];
    PUCHAR Sector;
    NTSTATUS Status;

    RtlStringCbPrintfW(Buffer, sizeof(Buffer), L"\\Device\\Harddisk%lu\\Partition0", DiskNumber);
    RtlInitUnicodeString(&DeviceName, Buffer);

    Status = IoGetDeviceObjectPointer(&DeviceName, FILE_READ_ATTRIBUTES, FileObject, DeviceObject);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = IopVentoyDeviceControl(*DeviceObject,
                                    IOCTL_DISK_GET_LENGTH_INFO,
                                    &LengthInfo,
                                    sizeof(LengthInfo));
    if (!NT_SUCCESS(Status) || (ULONGLONG)LengthInfo.Length.QuadPart != Param->DiskSize)
    {
        ObDereferenceObject(*FileObject);
        return STATUS_NO_MATCH;
    }

    Sector = ExAllocatePoolWithTag(NonPagedPoolCacheAligned, SectorSize, TAG_VENTOY);
    if (!Sector)
    {
        ObDereferenceObject(*FileObject);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = IopVentoyReadDisk(*DeviceObject, 0, Sector, SectorSize);
    if (NT_SUCCESS(Status) &&
        (!RtlEqualMemory(Sector + VENTOY_MBR_DISK_GUID_OFFSET, Param->DiskGuid, sizeof(Param->DiskGuid)) ||
         !RtlEqualMemory(Sector + VENTOY_MBR_SIGNATURE_OFFSET, Param->DiskSignature, sizeof(Param->DiskSignature))))
    {
        Status = STATUS_NO_MATCH;
    }

    ExFreePoolWithTag(Sector, TAG_VENTOY);

    if (!NT_SUCCESS(Status))
        ObDereferenceObject(*FileObject);

    return Status;
}

/* PUBLIC FUNCTIONS **********************************************************/

/* Loader memory goes away after phase 1, keep a copy */
CODE_SEG("INIT")
BOOLEAN
NTAPI
IopVentoyCaptureParameters(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PLOADER_PARAMETER_EXTENSION Extension = LoaderBlock->Extension;
    PVENTOY_HANDOFF Handoff;
    ULONG Size;

    if (!Extension ||
        Extension->Size < RTL_SIZEOF_THROUGH_FIELD(LOADER_PARAMETER_EXTENSION, VentoyParam) ||
        !Extension->VentoyParam)
    {
        return FALSE;
    }

    Handoff = Extension->VentoyParam;
    Size = Handoff->Size;

    if (Size < FIELD_OFFSET(VENTOY_HANDOFF, Location) ||
        !VentoyIsValidOsParam(&Handoff->OsParam) ||
        !VentoyIsValidLocation(&Handoff->Location, Size - FIELD_OFFSET(VENTOY_HANDOFF, Location)))
    {
        DPRINT1("Ventoy: the loader passed an invalid image description\n");
        return FALSE;
    }

    /* Only ISO images map onto a CD, disk images would need a partition stack */
    if (Handoff->Location.ImageSectorSize != VENTOY_ISO_SECTOR_SIZE)
    {
        DPRINT1("Ventoy: %lu byte image sectors are not supported\n",
                Handoff->Location.ImageSectorSize);
        return FALSE;
    }

    IopVentoyHandoff = ExAllocatePoolWithTag(NonPagedPool, Size, TAG_VENTOY);
    if (!IopVentoyHandoff)
        return FALSE;

    RtlCopyMemory(IopVentoyHandoff, Handoff, Size);
    IopVentoyHandoff->OsParam.ImagePath[sizeof(IopVentoyHandoff->OsParam.ImagePath) - 1] = ANSI_NULL;

    DPRINT1("Ventoy boot: '%s', %lu fragment(s)\n",
            IopVentoyHandoff->OsParam.ImagePath,
            IopVentoyHandoff->Location.RegionCount);
    return TRUE;
}

/*
 * Called while waiting for the boot device. Succeeds once the image device
 * exists and the ARC boot name points at it. STATUS_NOT_FOUND: not a Ventoy
 * boot. STATUS_NO_SUCH_DEVICE: the stick did not show up yet, try again.
 */
CODE_SEG("INIT")
NTSTATUS
NTAPI
IopVentoyCreateBootDevice(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\VentoyImage");
    PVENTOY_IMAGE_LOCATION Location;
    PVENTOY_IMAGE_EXTENSION Extension;
    PCONFIGURATION_INFORMATION ConfigInfo;
    UNICODE_STRING DeviceName, ArcName;
    PDEVICE_OBJECT TargetDevice, DeviceObject = NULL;
    PFILE_OBJECT TargetFile = NULL;
    WCHAR DeviceBuffer[32];
    CHAR ArcBuffer[256];
    ANSI_STRING ArcString;
    ULONGLONG ImageSectors = 0;
    HANDLE ThreadHandle;
    ULONG DiskNumber, DiskCount, Number, i;
    NTSTATUS Status;

    if (!IopVentoyHandoff)
        return STATUS_NOT_FOUND;

    if (IopVentoyDevice)
        return STATUS_SUCCESS;

    Location = &IopVentoyHandoff->Location;
    ConfigInfo = IoGetConfigurationInformation();

    /* Find the stick among the disks that arrived so far */
    Status = STATUS_NO_SUCH_DEVICE;
    DiskCount = ConfigInfo->DiskCount + VENTOY_EXTRA_DISKS;
    for (DiskNumber = 0; DiskNumber < DiskCount; DiskNumber++)
    {
        Status = IopVentoyOpenStick(DiskNumber, &TargetFile, &TargetDevice);
        if (NT_SUCCESS(Status))
            break;
    }

    if (!NT_SUCCESS(Status))
        return STATUS_NO_SUCH_DEVICE;

    DPRINT1("Ventoy: the stick is harddisk %lu\n", DiskNumber);

    for (i = 0; i < Location->RegionCount; i++)
    {
        PVENTOY_IMAGE_REGION Region = &Location->Regions[i];
        ImageSectors = max(ImageSectors, (ULONGLONG)Region->ImageStartSector + Region->ImageSectorCount);
    }

    if (!IopVentoyDriver)
    {
        Status = IoCreateDriver(&DriverName, IopVentoyDriverEntry);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Ventoy: IoCreateDriver failed 0x%08lx\n", Status);
            goto Fail;
        }
    }

    /* A CdRom name and number, so drive letters and ARC scans see a CD */
    for (Number = ConfigInfo->CdRomCount; Number < ConfigInfo->CdRomCount + 32; Number++)
    {
        RtlStringCbPrintfW(DeviceBuffer, sizeof(DeviceBuffer), L"\\Device\\CdRom%lu", Number);
        RtlInitUnicodeString(&DeviceName, DeviceBuffer);

        Status = IoCreateDevice(IopVentoyDriver,
                                sizeof(VENTOY_IMAGE_EXTENSION),
                                &DeviceName,
                                FILE_DEVICE_CD_ROM,
                                FILE_REMOVABLE_MEDIA | FILE_READ_ONLY_DEVICE,
                                FALSE,
                                &DeviceObject);
        if (Status != STATUS_OBJECT_NAME_COLLISION)
            break;
    }

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Ventoy: IoCreateDevice failed 0x%08lx\n", Status);
        goto Fail;
    }

    Extension = DeviceObject->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->TargetDevice = TargetDevice;
    Extension->TargetFile = TargetFile;
    Extension->DiskSectorSize = Location->DiskSectorSize;
    Extension->ImageSectorSize = Location->ImageSectorSize;
    Extension->ImageSectors = ImageSectors;
    Extension->DeviceNumber = Number;
    Extension->RegionCount = Location->RegionCount;
    Extension->Regions = Location->Regions;
    KeInitializeSpinLock(&Extension->QueueLock);
    InitializeListHead(&Extension->QueueHead);
    KeInitializeSemaphore(&Extension->QueueSemaphore, 0, MAXLONG);

    DeviceObject->Flags |= DO_DIRECT_IO;
    DeviceObject->AlignmentRequirement = max(TargetDevice->AlignmentRequirement,
                                             DeviceObject->AlignmentRequirement);

    Status = PsCreateSystemThread(&ThreadHandle,
                                  THREAD_ALL_ACCESS,
                                  NULL,
                                  NULL,
                                  NULL,
                                  IopVentoyWorker,
                                  Extension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Ventoy: no worker thread 0x%08lx\n", Status);
        goto Fail;
    }
    ZwClose(ThreadHandle);

    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    ConfigInfo->CdRomCount = max(ConfigInfo->CdRomCount, Number + 1);

    /* The loader booted the image as a CD, give that name to our device */
    RtlStringCbPrintfA(ArcBuffer, sizeof(ArcBuffer), "\\ArcName\\%s", LoaderBlock->ArcBootDeviceName);
    RtlInitAnsiString(&ArcString, ArcBuffer);
    Status = RtlAnsiStringToUnicodeString(&ArcName, &ArcString, TRUE);
    if (NT_SUCCESS(Status))
    {
        IoDeleteSymbolicLink(&ArcName);
        Status = IoAssignArcName(&ArcName, &DeviceName);
        RtlFreeUnicodeString(&ArcName);
    }

    /* The device works from here on, the thread owns it: keep it either way */
    IopVentoyDevice = DeviceObject;

    DPRINT1("Ventoy: %wZ maps %I64u sectors, ARC name 0x%08lx\n", &DeviceName, ImageSectors, Status);
    return Status;

Fail:
    if (DeviceObject)
        IoDeleteDevice(DeviceObject);
    ObDereferenceObject(TargetFile);
    return Status;
}

/* EOF */
