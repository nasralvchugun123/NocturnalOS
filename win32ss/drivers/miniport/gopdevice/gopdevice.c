#include "gopdevice.h"

enum
{
    OverrideBaseLow,
    OverrideBaseHigh,
    OverrideWidth,
    OverrideHeight,
    OverrideStride,
    OverrideRgb,
    OverrideCount
};

static const ULONG GopSwitchRates[] = {60, 144, 240};

static const PCWSTR GopOverrideNames[OverrideCount] =
{
    L"FrameBufferBaseLow",
    L"FrameBufferBaseHigh",
    L"ScreenWidth",
    L"ScreenHeight",
    L"PixelsPerScanLine",
    L"PixelFormatRgb"
};

static
BOOLEAN
GopIsValidMode(
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ ULONG PixelsPerScanLine)
{
    if (Width < GOP_MIN_DIMENSION || Width > GOP_MAX_DIMENSION)
        return FALSE;

    if (Height < GOP_MIN_DIMENSION || Height > GOP_MAX_DIMENSION)
        return FALSE;

    if (PixelsPerScanLine < Width || PixelsPerScanLine > GOP_MAX_DIMENSION * 2)
        return FALSE;

    return TRUE;
}

static
VOID
GopNormalizeMasks(
    _Inout_ PGOP_FB_CONFIG Config)
{
    if (Config->RedMask == 0 && Config->GreenMask == 0 && Config->BlueMask == 0)
    {
        Config->RedMask = GOP_DEFAULT_RED_MASK;
        Config->GreenMask = GOP_DEFAULT_GREEN_MASK;
        Config->BlueMask = GOP_DEFAULT_BLUE_MASK;
    }
}

static
NTSTATUS
GopOpenKey(
    _In_opt_ HANDLE Parent,
    _In_ PUNICODE_STRING Name,
    _Out_ PHANDLE Handle)
{
    OBJECT_ATTRIBUTES Attributes;

    InitializeObjectAttributes(&Attributes,
                               Name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               Parent,
                               NULL);

    return ZwOpenKey(Handle, KEY_READ, &Attributes);
}

static
NTSTATUS
GopEnumSubKey(
    _In_ HANDLE Key,
    _In_ ULONG Index,
    _Out_ PGOP_KEY_NAME Buffer,
    _Out_ PUNICODE_STRING Name)
{
    ULONG ResultLength;
    NTSTATUS Status;

    Status = ZwEnumerateKey(Key,
                            Index,
                            KeyBasicInformation,
                            Buffer,
                            sizeof(*Buffer),
                            &ResultLength);
    if (!NT_SUCCESS(Status))
        return Status;

    Name->Buffer = Buffer->Basic.Name;
    Name->Length = (USHORT)Buffer->Basic.NameLength;
    Name->MaximumLength = Name->Length;
    return STATUS_SUCCESS;
}

static
BOOLEAN
GopQueryOverride(
    _Out_ PGOP_FB_CONFIG Config)
{
    RTL_QUERY_REGISTRY_TABLE Table[OverrideCount + 1];
    ULONG Values[OverrideCount];
    ULONG Stride;
    ULONG Index;
    NTSTATUS Status;

    RtlZeroMemory(Values, sizeof(Values));
    RtlZeroMemory(Table, sizeof(Table));

    for (Index = 0; Index < OverrideCount; Index++)
    {
        Table[Index].Flags = RTL_QUERY_REGISTRY_DIRECT;
        Table[Index].Name = (PWSTR)GopOverrideNames[Index];
        Table[Index].EntryContext = &Values[Index];
        Table[Index].DefaultType = REG_NONE;
    }

    Status = RtlQueryRegistryValues(RTL_REGISTRY_SERVICES,
                                    L"gopdevice\\Parameters",
                                    Table,
                                    NULL,
                                    NULL);
    if (!NT_SUCCESS(Status))
        return FALSE;

    if ((Values[OverrideBaseLow] | Values[OverrideBaseHigh]) == 0)
        return FALSE;

    Stride = Values[OverrideStride];
    if (Stride == 0)
        Stride = Values[OverrideWidth];

    if (!GopIsValidMode(Values[OverrideWidth], Values[OverrideHeight], Stride))
    {
        DbgPrint("GopDevice: invalid override mode %lux%lu pitch %lu\n",
                 Values[OverrideWidth],
                 Values[OverrideHeight],
                 Stride);
        return FALSE;
    }

    Config->Base.LowPart = Values[OverrideBaseLow];
    Config->Base.HighPart = (LONG)Values[OverrideBaseHigh];
    Config->Width = Values[OverrideWidth];
    Config->Height = Values[OverrideHeight];
    Config->PixelsPerScanLine = Stride;

    if (Values[OverrideRgb] != 0)
    {
        Config->RedMask = GOP_DEFAULT_BLUE_MASK;
        Config->GreenMask = GOP_DEFAULT_GREEN_MASK;
        Config->BlueMask = GOP_DEFAULT_RED_MASK;
    }
    else
    {
        Config->RedMask = GOP_DEFAULT_RED_MASK;
        Config->GreenMask = GOP_DEFAULT_GREEN_MASK;
        Config->BlueMask = GOP_DEFAULT_BLUE_MASK;
    }

    DbgPrint("GopDevice: using registry override\n");
    return TRUE;
}

static
BOOLEAN
GopReadControllerConfig(
    _In_ HANDLE Key,
    _Out_ PGOP_FB_CONFIG Config)
{
    UNICODE_STRING ValueName = RTL_CONSTANT_STRING(L"Configuration Data");
    PKEY_VALUE_PARTIAL_INFORMATION Value;
    PCM_FULL_RESOURCE_DESCRIPTOR Full;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    CM_FRAMEBUF_DEVICE_DATA Blob;
    PHYSICAL_ADDRESS MemoryBase;
    BOOLEAN HaveMemory = FALSE;
    BOOLEAN HaveBlob = FALSE;
    BOOLEAN Result = FALSE;
    PUCHAR End;
    ULONG Length = 0;
    ULONG Extra;
    ULONG Index;
    NTSTATUS Status;

    MemoryBase.QuadPart = 0;

    Value = ExAllocatePoolWithTag(NonPagedPool, GOP_CONFIG_BUFFER_SIZE, GOP_TAG);
    if (Value == NULL)
        return FALSE;

    Status = ZwQueryValueKey(Key,
                             &ValueName,
                             KeyValuePartialInformation,
                             Value,
                             GOP_CONFIG_BUFFER_SIZE,
                             &Length);
    if (!NT_SUCCESS(Status) || Value->DataLength < sizeof(CM_FULL_RESOURCE_DESCRIPTOR))
        goto Cleanup;

    Full = (PCM_FULL_RESOURCE_DESCRIPTOR)Value->Data;
    End = Value->Data + Value->DataLength;
    Descriptor = Full->PartialResourceList.PartialDescriptors;

    for (Index = 0; Index < Full->PartialResourceList.Count; Index++)
    {
        if ((PUCHAR)Descriptor + sizeof(*Descriptor) > End)
            break;

        Extra = 0;

        if (Descriptor->Type == CmResourceTypeMemory)
        {
            if (!HaveMemory)
            {
                MemoryBase = Descriptor->u.Memory.Start;
                HaveMemory = (MemoryBase.QuadPart != 0);
            }
        }
        else if (Descriptor->Type == CmResourceTypeDeviceSpecific)
        {
            Extra = Descriptor->u.DeviceSpecificData.DataSize;
            if ((PUCHAR)(Descriptor + 1) + Extra > End)
                break;

            if (!HaveBlob && Extra >= sizeof(Blob))
            {
                RtlCopyMemory(&Blob, Descriptor + 1, sizeof(Blob));
                HaveBlob = TRUE;
            }
        }

        Descriptor = (PCM_PARTIAL_RESOURCE_DESCRIPTOR)((PUCHAR)(Descriptor + 1) + Extra);
    }

    if (!HaveBlob)
    {
        DbgPrint("GopDevice: DisplayController has no framebuffer data\n");
        goto Cleanup;
    }

    DbgPrint("GopDevice: firmware data %lux%lu pitch %lu bpp %lu\n",
             (ULONG)GOP_BLOB_WIDTH(&Blob),
             (ULONG)GOP_BLOB_HEIGHT(&Blob),
             (ULONG)GOP_BLOB_STRIDE(&Blob),
             (ULONG)GOP_BLOB_BPP(&Blob));

#ifdef GOP_BLOB_BASE
    if (!HaveMemory)
    {
        MemoryBase = GOP_BLOB_BASE(&Blob);
        HaveMemory = (MemoryBase.QuadPart != 0);
    }
#endif

    if (!HaveMemory)
    {
        DbgPrint("GopDevice: DisplayController has no framebuffer address\n");
        goto Cleanup;
    }

    if (GOP_BLOB_BPP(&Blob) != 32)
    {
        DbgPrint("GopDevice: unsupported bpp %lu\n", (ULONG)GOP_BLOB_BPP(&Blob));
        goto Cleanup;
    }

    if (!GopIsValidMode(GOP_BLOB_WIDTH(&Blob), GOP_BLOB_HEIGHT(&Blob), GOP_BLOB_STRIDE(&Blob)))
    {
        DbgPrint("GopDevice: firmware mode rejected\n");
        goto Cleanup;
    }

    Config->Base = MemoryBase;
    Config->Width = GOP_BLOB_WIDTH(&Blob);
    Config->Height = GOP_BLOB_HEIGHT(&Blob);
    Config->PixelsPerScanLine = GOP_BLOB_STRIDE(&Blob);
    Config->RefreshMilliHz = Blob.RefreshMilliHz;
    Config->MaxRefreshHz = Blob.MaxRefreshHz;

#if GOP_BLOB_HAS_MASKS
    Config->RedMask = GOP_BLOB_RED_MASK(&Blob);
    Config->GreenMask = GOP_BLOB_GREEN_MASK(&Blob);
    Config->BlueMask = GOP_BLOB_BLUE_MASK(&Blob);
#else
    Config->RedMask = 0;
    Config->GreenMask = 0;
    Config->BlueMask = 0;
#endif

    Result = TRUE;

Cleanup:
    ExFreePoolWithTag(Value, GOP_TAG);
    return Result;
}

static
BOOLEAN
GopScanControllerKeys(
    _In_ HANDLE ControllerKey,
    _Out_ PGOP_FB_CONFIG Config)
{
    GOP_KEY_NAME NameBuffer;
    UNICODE_STRING Name;
    HANDLE Child;
    NTSTATUS Status;
    ULONG Index;
    BOOLEAN Found = FALSE;

    for (Index = 0; Index < GOP_MAX_KEYS && !Found; Index++)
    {
        Status = GopEnumSubKey(ControllerKey, Index, &NameBuffer, &Name);
        if (Status == STATUS_BUFFER_OVERFLOW || Status == STATUS_BUFFER_TOO_SMALL)
            continue;

        if (!NT_SUCCESS(Status))
            break;

        Status = GopOpenKey(ControllerKey, &Name, &Child);
        if (!NT_SUCCESS(Status))
            continue;

        Found = GopReadControllerConfig(Child, Config);
        ZwClose(Child);
    }

    return Found;
}

static
BOOLEAN
GopSearchTree(
    _In_ HANDLE Key,
    _In_ ULONG Depth,
    _Out_ PGOP_FB_CONFIG Config)
{
    static const UNICODE_STRING ControllerName = RTL_CONSTANT_STRING(L"DisplayController");
    GOP_KEY_NAME NameBuffer;
    UNICODE_STRING Name;
    HANDLE Child;
    NTSTATUS Status;
    ULONG Index;
    BOOLEAN Found = FALSE;

    for (Index = 0; Index < GOP_MAX_KEYS && !Found; Index++)
    {
        Status = GopEnumSubKey(Key, Index, &NameBuffer, &Name);
        if (Status == STATUS_BUFFER_OVERFLOW || Status == STATUS_BUFFER_TOO_SMALL)
            continue;

        if (!NT_SUCCESS(Status))
            break;

        Status = GopOpenKey(Key, &Name, &Child);
        if (!NT_SUCCESS(Status))
            continue;

        if (RtlCompareUnicodeString(&Name, &ControllerName, TRUE) == 0)
            Found = GopScanControllerKeys(Child, Config);
        else if (Depth < GOP_MAX_SEARCH_DEPTH)
            Found = GopSearchTree(Child, Depth + 1, Config);

        ZwClose(Child);
    }

    return Found;
}

static
BOOLEAN
GopQueryFirmwareFramebuffer(
    _Out_ PGOP_FB_CONFIG Config)
{
    UNICODE_STRING RootName = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System");
    HANDLE Root;
    NTSTATUS Status;
    BOOLEAN Found;

    Status = GopOpenKey(NULL, &RootName, &Root);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint("GopDevice: cannot open hardware tree 0x%08lx\n", Status);
        return FALSE;
    }

    Found = GopSearchTree(Root, 0, Config);
    ZwClose(Root);

    if (!Found)
        DbgPrint("GopDevice: no usable DisplayController in hardware tree\n");

    return Found;
}

static
ULONG
GopPickFrequency(
    _In_ ULONG RefreshMilliHz)
{
    ULONG Frequency = (RefreshMilliHz + 500) / 1000;

    if (Frequency < GOP_MIN_FREQUENCY || Frequency > GOP_MAX_FREQUENCY)
    {
        DbgPrint("GopDevice: no EDID refresh, assuming %lu Hz\n", (ULONG)GOP_MODE_FREQUENCY);
        return GOP_MODE_FREQUENCY;
    }

    DbgPrint("GopDevice: EDID refresh %lu.%03lu Hz\n",
             RefreshMilliHz / 1000,
             RefreshMilliHz % 1000);
    return Frequency;
}

/* detected rate goes last, win32k defaults to the last of equal modes */
static
VOID
GopBuildModes(
    _Inout_ PGOP_DEVICE_EXTENSION DeviceExtension,
    _In_ ULONG Detected,
    _In_ ULONG MaxRefreshHz)
{
    ULONG Index;

    DeviceExtension->ModeCount = 0;

    for (Index = 0; Index < RTL_NUMBER_OF(GopSwitchRates); Index++)
    {
        ULONG Rate = GopSwitchRates[Index];

        if (Rate == Detected)
            continue;

        if (MaxRefreshHz != 0 && Rate > MaxRefreshHz)
            continue;

        DeviceExtension->ModeFrequency[DeviceExtension->ModeCount++] = Rate;
    }

    DeviceExtension->CurrentMode = DeviceExtension->ModeCount;
    DeviceExtension->ModeFrequency[DeviceExtension->ModeCount++] = Detected;

    for (Index = 0; Index < DeviceExtension->ModeCount; Index++)
    {
        DeviceExtension->ModeWidth[Index] = DeviceExtension->ScreenWidth;
        DeviceExtension->ModeHeight[Index] = DeviceExtension->ScreenHeight;
    }

    DeviceExtension->BaseModeCount = DeviceExtension->ModeCount;
    DeviceExtension->ShownWidth = DeviceExtension->ScreenWidth;
    DeviceExtension->ShownHeight = DeviceExtension->ScreenHeight;
}

/*
 * A hardware driver (amdrdna2) that owns the display engine can show the top
 * left of this frame buffer scaled onto the panel: more resolutions, same
 * address, same pitch. Asked for lazily, it starts after this miniport.
 */
static
BOOLEAN
GopAcquireHwInterface(
    _Inout_ PGOP_DEVICE_EXTENSION DeviceExtension)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(RXGK_MODE_DEVICE_NAME);
    RXGK_MODE_INTERFACE Interface;
    PDEVICE_OBJECT Device;
    PFILE_OBJECT File;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    if (DeviceExtension->HwFile)
        return TRUE;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return FALSE;

    Status = IoGetDeviceObjectPointer(&Name, FILE_READ_ATTRIBUTES, &File, &Device);
    if (!NT_SUCCESS(Status))
        return FALSE;

    RtlZeroMemory(&Interface, sizeof(Interface));
    Interface.Size = sizeof(Interface);
    Interface.Version = RXGK_MODE_INTERFACE_VERSION;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_RXGK_QUERY_MODE_INTERFACE, Device, &Interface, sizeof(Interface),
                                        NULL, 0, TRUE, &Event, &IoStatus);
    if (!Irp)
    {
        ObDereferenceObject(File);
        return FALSE;
    }

    Status = IoCallDriver(Device, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }

    if (!NT_SUCCESS(Status) || !Interface.QueryModes || !Interface.SetMode)
    {
        ObDereferenceObject(File);
        return FALSE;
    }

    /* Only for this very frame buffer */
    if (Interface.Pitch != DeviceExtension->Stride ||
        (Interface.FrameBuffer != (ULONGLONG)DeviceExtension->FrameBufferPhysical.QuadPart &&
         Interface.FrameBufferAlt != (ULONGLONG)DeviceExtension->FrameBufferPhysical.QuadPart))
    {
        DbgPrint("GopDevice: the display driver scans out 0x%I64x/0x%I64x pitch %lu, not this frame buffer\n",
                 Interface.FrameBuffer, Interface.FrameBufferAlt, Interface.Pitch);
        ObDereferenceObject(File);
        return FALSE;
    }

    DeviceExtension->Hw = Interface;
    DeviceExtension->HwFile = File;
    return TRUE;
}

static
VOID
GopRefreshHwModes(
    _Inout_ PGOP_DEVICE_EXTENSION DeviceExtension)
{
    RXGK_MODE Modes[RXGK_MODE_MAX];
    ULONG Count = 0, Index;
    NTSTATUS Status;

    /* Once the list grew it stays: win32k keeps indices */
    if (DeviceExtension->ModeCount > DeviceExtension->BaseModeCount)
        return;

    if (!GopAcquireHwInterface(DeviceExtension))
        return;

    Status = DeviceExtension->Hw.QueryModes(DeviceExtension->Hw.Context, Modes, &Count);
    if (!NT_SUCCESS(Status))
        return;

    for (Index = 0; Index < Count && DeviceExtension->ModeCount < GOP_MAX_MODES; Index++)
    {
        ULONG Mode = DeviceExtension->ModeCount;

        /* The native resolution is there already, at its rates */
        if (Modes[Index].Flags & RXGK_MODE_NATIVE)
            continue;
        if (Modes[Index].Width > DeviceExtension->ScreenWidth || Modes[Index].Height > DeviceExtension->ScreenHeight)
            continue;

        DeviceExtension->ModeWidth[Mode] = Modes[Index].Width;
        DeviceExtension->ModeHeight[Mode] = Modes[Index].Height;
        DeviceExtension->ModeFrequency[Mode] = Modes[Index].RefreshHz ?
            Modes[Index].RefreshHz : DeviceExtension->ModeFrequency[DeviceExtension->BaseModeCount - 1];
        DeviceExtension->ModeCount++;
    }

    DbgPrint("GopDevice: %lu scaled modes from the display driver\n",
             DeviceExtension->ModeCount - DeviceExtension->BaseModeCount);
}

static
BOOLEAN
GopApplyMode(
    _Inout_ PGOP_DEVICE_EXTENSION DeviceExtension,
    _In_ ULONG Mode)
{
    ULONG Width = DeviceExtension->ModeWidth[Mode];
    ULONG Height = DeviceExtension->ModeHeight[Mode];
    NTSTATUS Status;

    if (Width == DeviceExtension->ShownWidth && Height == DeviceExtension->ShownHeight)
        return TRUE;

    if (!DeviceExtension->HwFile || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return FALSE;

    Status = DeviceExtension->Hw.SetMode(DeviceExtension->Hw.Context, Width, Height);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint("GopDevice: the display driver refused %lux%lu (0x%lx)\n", Width, Height, Status);
        return FALSE;
    }

    DeviceExtension->ShownWidth = Width;
    DeviceExtension->ShownHeight = Height;
    return TRUE;
}

static
VOID
GopFillModeInfo(
    _In_ PGOP_DEVICE_EXTENSION DeviceExtension,
    _In_ ULONG Mode,
    _Out_ PVIDEO_MODE_INFORMATION ModeInfo)
{
    VideoPortZeroMemory(ModeInfo, sizeof(*ModeInfo));

    ModeInfo->Length = sizeof(*ModeInfo);
    ModeInfo->ModeIndex = Mode;
    ModeInfo->VisScreenWidth = DeviceExtension->ModeWidth[Mode];
    ModeInfo->VisScreenHeight = DeviceExtension->ModeHeight[Mode];
    ModeInfo->ScreenStride = DeviceExtension->Stride;
    ModeInfo->NumberOfPlanes = 1;
    ModeInfo->BitsPerPlane = 32;
    ModeInfo->Frequency = DeviceExtension->ModeFrequency[Mode];
    ModeInfo->XMillimeter = DeviceExtension->ScreenWidth * 254 / (GOP_MODE_DPI * 10);
    ModeInfo->YMillimeter = DeviceExtension->ScreenHeight * 254 / (GOP_MODE_DPI * 10);
    ModeInfo->NumberRedBits = 8;
    ModeInfo->NumberGreenBits = 8;
    ModeInfo->NumberBlueBits = 8;
    ModeInfo->RedMask = DeviceExtension->RedMask;
    ModeInfo->GreenMask = DeviceExtension->GreenMask;
    ModeInfo->BlueMask = DeviceExtension->BlueMask;
    ModeInfo->AttributeFlags = VIDEO_MODE_GRAPHICS |
                               VIDEO_MODE_COLOR |
                               VIDEO_MODE_NO_OFF_SCREEN;
    ModeInfo->VideoMemoryBitmapWidth = DeviceExtension->Stride / 4;
    ModeInfo->VideoMemoryBitmapHeight = DeviceExtension->ModeHeight[Mode];
}

static 
BOOLEAN 
GopMapVideoMemory(
    _In_ PGOP_DEVICE_EXTENSION DeviceExtension,
    _In_ PVIDEO_MEMORY RequestedAddress,
    _Out_ PVIDEO_MEMORY_INFORMATION MapInformation,
    _Out_ PSTATUS_BLOCK StatusBlock)
{
    VP_STATUS Status;
    ULONG MemSpace = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_P6CACHE;

    MapInformation->VideoRamBase = RequestedAddress->RequestedVirtualAddress;
    MapInformation->VideoRamLength = DeviceExtension->VideoRamLength;

    Status = VideoPortMapMemory(DeviceExtension,
                                DeviceExtension->FrameBufferPhysical,
                                &MapInformation->VideoRamLength,
                                &MemSpace,
                                &MapInformation->VideoRamBase);

    if (Status != NO_ERROR) {
        StatusBlock->Status = Status;
        return FALSE;
    }

    MapInformation->FrameBufferBase = MapInformation->VideoRamBase;
    MapInformation->FrameBufferLength = DeviceExtension->FrameBufferLength;

    StatusBlock->Information = sizeof(*MapInformation);
    StatusBlock->Status = NO_ERROR;
    return TRUE;
}

static
VP_STATUS
NTAPI
GopFindAdapter(
    _In_ PVOID HwDeviceExtension,
    _In_ PVOID HwContext,
    _In_ PWSTR ArgumentString,
    _Inout_ PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    _Out_ PUCHAR Again)
{
    PGOP_DEVICE_EXTENSION DeviceExtension = HwDeviceExtension;
    GOP_FB_CONFIG Config;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = 0;

    RtlZeroMemory(&Config, sizeof(Config));

    if (!GopQueryOverride(&Config) && !GopQueryFirmwareFramebuffer(&Config))
        return ERROR_DEV_NOT_EXIST;

    GopNormalizeMasks(&Config);

    VideoPortZeroMemory(DeviceExtension, sizeof(*DeviceExtension));

    DeviceExtension->FrameBufferPhysical = Config.Base;
    DeviceExtension->ScreenWidth = Config.Width;
    DeviceExtension->ScreenHeight = Config.Height;
    DeviceExtension->Stride = Config.PixelsPerScanLine * 4;
    DeviceExtension->FrameBufferLength = DeviceExtension->Stride * Config.Height;
    DeviceExtension->VideoRamLength = (ULONG)ROUND_TO_PAGES(DeviceExtension->FrameBufferLength);
    DeviceExtension->RedMask = Config.RedMask;
    DeviceExtension->GreenMask = Config.GreenMask;
    DeviceExtension->BlueMask = Config.BlueMask;
    GopBuildModes(DeviceExtension,
                  GopPickFrequency(Config.RefreshMilliHz),
                  Config.MaxRefreshHz);

    DbgPrint("GopDevice: %lux%lu pitch %lu phys 0x%08lx%08lx len 0x%lx masks %08lx/%08lx/%08lx\n",
             DeviceExtension->ScreenWidth,
             DeviceExtension->ScreenHeight,
             DeviceExtension->Stride,
             (ULONG)Config.Base.HighPart,
             Config.Base.LowPart,
             DeviceExtension->VideoRamLength,
             DeviceExtension->RedMask,
             DeviceExtension->GreenMask,
             DeviceExtension->BlueMask);

    ConfigInfo->VdmPhysicalVideoMemoryAddress.QuadPart = 0;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0;
    ConfigInfo->HardwareStateSize = 0;
    return NO_ERROR;
}

static
BOOLEAN
NTAPI
GopInitialize(
    _In_ PVOID HwDeviceExtension)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    return TRUE;
}

static
BOOLEAN
NTAPI
GopStartIO(
    _In_ PVOID HwDeviceExtension,
    _Inout_ PVIDEO_REQUEST_PACKET RequestPacket)
{
    PGOP_DEVICE_EXTENSION DeviceExtension = HwDeviceExtension;
    PSTATUS_BLOCK StatusBlock = RequestPacket->StatusBlock;

    StatusBlock->Information = 0;
    StatusBlock->Status = ERROR_INVALID_FUNCTION;

    switch (RequestPacket->IoControlCode)
    {
        case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
            if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY) ||
                RequestPacket->OutputBufferLength < sizeof(VIDEO_MEMORY_INFORMATION))
            {
                StatusBlock->Status = ERROR_INSUFFICIENT_BUFFER;
                return FALSE;
            }
            return GopMapVideoMemory(DeviceExtension,
                                     RequestPacket->InputBuffer,
                                     RequestPacket->OutputBuffer,
                                     StatusBlock);

        case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
            StatusBlock->Status = NO_ERROR;
            return TRUE;

        case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
        {
            PVIDEO_NUM_MODES NumModes = RequestPacket->OutputBuffer;

            if (RequestPacket->OutputBufferLength < sizeof(VIDEO_NUM_MODES))
            {
                StatusBlock->Status = ERROR_INSUFFICIENT_BUFFER;
                return FALSE;
            }
            GopRefreshHwModes(DeviceExtension);
            NumModes->NumModes = DeviceExtension->ModeCount;
            NumModes->ModeInformationLength = sizeof(VIDEO_MODE_INFORMATION);
            StatusBlock->Information = sizeof(VIDEO_NUM_MODES);
            StatusBlock->Status = NO_ERROR;
            return TRUE;
        }

        case IOCTL_VIDEO_QUERY_AVAIL_MODES:
        {
            PVIDEO_MODE_INFORMATION Modes = RequestPacket->OutputBuffer;
            ULONG Size = DeviceExtension->ModeCount * sizeof(VIDEO_MODE_INFORMATION);
            ULONG Index;

            if (RequestPacket->OutputBufferLength < Size)
            {
                StatusBlock->Status = ERROR_INSUFFICIENT_BUFFER;
                return FALSE;
            }
            for (Index = 0; Index < DeviceExtension->ModeCount; Index++)
                GopFillModeInfo(DeviceExtension, Index, &Modes[Index]);

            StatusBlock->Information = Size;
            StatusBlock->Status = NO_ERROR;
            return TRUE;
        }

        case IOCTL_VIDEO_QUERY_CURRENT_MODE:
            if (RequestPacket->OutputBufferLength < sizeof(VIDEO_MODE_INFORMATION))
            {
                StatusBlock->Status = ERROR_INSUFFICIENT_BUFFER;
                return FALSE;
            }
            GopFillModeInfo(DeviceExtension,
                            DeviceExtension->CurrentMode,
                            RequestPacket->OutputBuffer);
            StatusBlock->Information = sizeof(VIDEO_MODE_INFORMATION);
            StatusBlock->Status = NO_ERROR;
            return TRUE;

        case IOCTL_VIDEO_SET_CURRENT_MODE:
        {
            PVIDEO_MODE Mode = RequestPacket->InputBuffer;
            ULONG Index;

            if (RequestPacket->InputBufferLength < sizeof(VIDEO_MODE))
            {
                StatusBlock->Status = ERROR_INSUFFICIENT_BUFFER;
                return FALSE;
            }

            Index = Mode->RequestedMode & 0x3FFFFFFF;
            if (Index >= DeviceExtension->ModeCount)
            {
                StatusBlock->Status = ERROR_INVALID_PARAMETER;
                return FALSE;
            }

            /* The timing stays the firmware's: a smaller mode is scaled onto the panel by the display driver */
            if (!GopApplyMode(DeviceExtension, Index))
            {
                StatusBlock->Status = ERROR_INVALID_PARAMETER;
                return FALSE;
            }

            DeviceExtension->CurrentMode = Index;
            DbgPrint("GopDevice: mode %lu: %lux%lu, reported refresh %lu Hz\n", Index,
                     DeviceExtension->ModeWidth[Index], DeviceExtension->ModeHeight[Index],
                     DeviceExtension->ModeFrequency[Index]);
            StatusBlock->Status = NO_ERROR;
            return TRUE;
        }

        case IOCTL_VIDEO_SET_COLOR_REGISTERS:
        case IOCTL_VIDEO_RESET_DEVICE:
            StatusBlock->Status = NO_ERROR;
            return TRUE;

        default:
            return FALSE;
    }
}

ULONG
NTAPI
DriverEntry(
    _In_ PVOID Context1,
    _In_ PVOID Context2)
{
    VIDEO_HW_INITIALIZATION_DATA InitData;

    VideoPortZeroMemory(&InitData, sizeof(InitData));
    InitData.HwInitDataSize = sizeof(InitData);
    InitData.AdapterInterfaceType = Internal;
    InitData.HwFindAdapter = GopFindAdapter;
    InitData.HwInitialize = GopInitialize;
    InitData.HwStartIO = GopStartIO;
    InitData.HwDeviceExtensionSize = sizeof(GOP_DEVICE_EXTENSION);

    return VideoPortInitialize(Context1, Context2, &InitData, NULL);
}