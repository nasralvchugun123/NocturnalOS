/*
 * PROJECT:     NocturnalOS Boot Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Graphics output: mode selection, shadow buffer, EDID
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ntloader.h>

DBG_DEFAULT_CHANNEL(DISPLAY);

/* GLOBALS ********************************************************************/

BL_DISPLAY BlDisplay;

/* Pixel format conversion for PixelBitMask framebuffers */
static ULONG BlpRedShift, BlpGreenShift, BlpBlueShift;
static ULONG BlpRedBits, BlpGreenBits, BlpBlueBits;

#define EDID_BLOCK_SIZE         128
#define EDID_DTD_FIRST          54
#define EDID_DTD_SIZE           18
#define EDID_DTD_COUNT          4
#define EDID_TAG_RANGE_LIMITS   0xFD

/* FUNCTIONS ******************************************************************/

static
VOID
BlpMaskToShift(
    _In_ ULONG Mask,
    _Out_ PULONG Shift,
    _Out_ PULONG Bits)
{
    ULONG Count = 0, Position = 0;

    if (Mask)
    {
        while (!(Mask & 1))
        {
            Mask >>= 1;
            Position++;
        }
        while (Mask & 1)
        {
            Mask >>= 1;
            Count++;
        }
    }

    *Shift = Position;
    *Bits = Count;
}

static __inline ULONG
BlpConvertPixel(
    _In_ ULONG Color)
{
    ULONG R = (Color >> 16) & 0xFF, G = (Color >> 8) & 0xFF, B = Color & 0xFF;

    switch (BlDisplay.PixelFormat)
    {
        case PixelRedGreenBlueReserved8BitPerColor:
            return R | (G << 8) | (B << 16);

        case PixelBitMask:
            return ((R >> (8 - min(BlpRedBits, 8))) << BlpRedShift) |
                   ((G >> (8 - min(BlpGreenBits, 8))) << BlpGreenShift) |
                   ((B >> (8 - min(BlpBlueBits, 8))) << BlpBlueShift);

        default:
            return Color;
    }
}

VOID
BlDisplayFlush(
    _In_ LONG X,
    _In_ LONG Y,
    _In_ LONG Width,
    _In_ LONG Height)
{
    LONG Row;

    if (!BlDisplay.Present)
        return;

    /* Clip */
    if (X < 0) { Width += X; X = 0; }
    if (Y < 0) { Height += Y; Y = 0; }
    if (X + Width > (LONG)BlDisplay.Width) Width = (LONG)BlDisplay.Width - X;
    if (Y + Height > (LONG)BlDisplay.Height) Height = (LONG)BlDisplay.Height - Y;
    if (Width <= 0 || Height <= 0)
        return;

    if (BlDisplay.PixelFormat == PixelBltOnly)
    {
        BlDisplay.Gop->Blt(BlDisplay.Gop,
                           (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)BlDisplay.Shadow,
                           EfiBltBufferToVideo,
                           X, Y, X, Y,
                           Width, Height,
                           BlDisplay.Width * sizeof(ULONG));
        return;
    }

    for (Row = Y; Row < Y + Height; Row++)
    {
        PULONG Source = BlDisplay.Shadow + (SIZE_T)Row * BlDisplay.Width + X;
        PULONG Target = (PULONG)(ULONG_PTR)BlDisplay.FrameBufferBase +
                        (SIZE_T)Row * BlDisplay.PixelsPerScanLine + X;

        if (BlDisplay.DirectWrite)
        {
            /* Same layout as the shadow: one string move per line */
            __movsd((PULONG)Target, Source, Width);
        }
        else
        {
            LONG Column;

            for (Column = 0; Column < Width; Column++)
                Target[Column] = BlpConvertPixel(Source[Column]);
        }
    }
}

VOID
BlDisplayFlushAll(VOID)
{
    BlDisplayFlush(0, 0, (LONG)BlDisplay.Width, (LONG)BlDisplay.Height);
}

VOID
BlDisplayClear(
    _In_ ULONG Color)
{
    SIZE_T Count = (SIZE_T)BlDisplay.Width * BlDisplay.Height;

    if (!BlDisplay.Shadow)
        return;

    __stosd((PULONG)BlDisplay.Shadow, Color, Count);
    BlDisplayFlushAll();
}

/*
 * EDID: refresh of the detailed timing matching the mode in use, else of the
 * preferred one, and the highest rate the monitor declares anywhere.
 */
static
BOOLEAN
BlpDisplayParseEdid(
    _In_reads_bytes_(Size) const UCHAR *Edid,
    _In_ ULONG Size)
{
    static const UCHAR Magic[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    ULONG Matched = 0, Preferred = 0, MaxHz = 0;
    UCHAR Sum = 0;
    ULONG Index;

    if (Size < EDID_BLOCK_SIZE || !RtlEqualMemory(Edid, Magic, sizeof(Magic)))
        return FALSE;

    for (Index = 0; Index < EDID_BLOCK_SIZE; Index++)
        Sum += Edid[Index];
    if (Sum != 0)
        return FALSE;

    for (Index = 0; Index < EDID_DTD_COUNT; Index++)
    {
        const UCHAR *D = Edid + EDID_DTD_FIRST + Index * EDID_DTD_SIZE;
        ULONG PixelClock = D[0] | (D[1] << 8);
        ULONG HActive, HBlank, VActive, VBlank, Rate;
        ULONGLONG Total;

        if (PixelClock == 0)
        {
            /* Display range limits; bit 1 of byte 4 adds 255 to the maximum */
            if (D[2] == 0 && D[3] == EDID_TAG_RANGE_LIMITS)
                MaxHz = max(MaxHz, (ULONG)D[6] + ((D[4] & 0x02) ? 255 : 0));
            continue;
        }

        HActive = D[2] | ((D[4] & 0xF0) << 4);
        HBlank = D[3] | ((D[4] & 0x0F) << 8);
        VActive = D[5] | ((D[7] & 0xF0) << 4);
        VBlank = D[6] | ((D[7] & 0x0F) << 8);
        Total = (ULONGLONG)(HActive + HBlank) * (VActive + VBlank);
        if (Total == 0)
            continue;

        Rate = (ULONG)((ULONGLONG)PixelClock * 10000000ULL / Total);
        MaxHz = max(MaxHz, (Rate + 500) / 1000);

        if (!Preferred)
            Preferred = Rate;
        if (!Matched && HActive == BlDisplay.Width && VActive == BlDisplay.Height)
            Matched = Rate;
    }

    if (!Preferred)
        return FALSE;

    BlDisplay.RefreshMilliHz = Matched ? Matched : Preferred;
    BlDisplay.MaxRefreshHz = MaxHz;
    return TRUE;
}
static
VOID
BlpDisplayQueryEdid(VOID)
{
    const EFI_GUID *Sources[2] = { &BlpEdidActiveProtocolGuid, &BlpEdidDiscoveredProtocolGuid };
    ULONG Source;

    for (Source = 0; Source < RTL_NUMBER_OF(Sources); Source++)
    {
        EFI_EDID_PROTOCOL *Edid;

        if (NT_SUCCESS(BlFwGetProtocol(BlDisplay.GopHandle, Sources[Source], (PVOID *)&Edid)) &&
            Edid->Edid && BlpDisplayParseEdid(Edid->Edid, Edid->SizeOfEdid))
        {
            return;
        }
    }

    /*
     * QEMU's std/bochs display has no EDID protocol in OVMF but exposes the
     * blob at the start of its MMIO BAR (BAR2), handy for testing refresh.
     */
    {
        ULONG Device;

        for (Device = 0; Device < 32; Device++)
        {
            ULONG Address = 0x80000000 | (Device << 11);
            ULONG Id, Bar;

            WRITE_PORT_ULONG((PULONG)0xCF8, Address);
            Id = READ_PORT_ULONG((PULONG)0xCFC);
            if (Id != 0x11111234)
                continue;

            WRITE_PORT_ULONG((PULONG)0xCF8, Address | 0x18);
            Bar = READ_PORT_ULONG((PULONG)0xCFC) & ~0xFUL;
            if (Bar)
                BlpDisplayParseEdid((const UCHAR *)(ULONG_PTR)Bar, EDID_BLOCK_SIZE);
            break;
        }
    }
}

static
VOID
BlpDisplayUpdateMode(VOID)
{
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info = BlDisplay.Gop->Mode->Info;
    ULONGLONG Needed;

    BlDisplay.Mode = BlDisplay.Gop->Mode->Mode;
    BlDisplay.Width = Info->HorizontalResolution;
    BlDisplay.Height = Info->VerticalResolution;
    BlDisplay.PixelsPerScanLine = Info->PixelsPerScanLine;
    BlDisplay.PixelFormat = Info->PixelFormat;
    BlDisplay.PixelMasks = Info->PixelInformation;
    BlDisplay.FrameBufferBase = BlDisplay.Gop->Mode->FrameBufferBase;
    BlDisplay.FrameBufferSize = BlDisplay.Gop->Mode->FrameBufferSize;

    switch (BlDisplay.PixelFormat)
    {
        case PixelBlueGreenRedReserved8BitPerColor:
            BlDisplay.PixelMasks.RedMask = 0x00FF0000;
            BlDisplay.PixelMasks.GreenMask = 0x0000FF00;
            BlDisplay.PixelMasks.BlueMask = 0x000000FF;
            BlDisplay.PixelMasks.ReservedMask = 0xFF000000;
            break;

        case PixelRedGreenBlueReserved8BitPerColor:
            BlDisplay.PixelMasks.RedMask = 0x000000FF;
            BlDisplay.PixelMasks.GreenMask = 0x0000FF00;
            BlDisplay.PixelMasks.BlueMask = 0x00FF0000;
            BlDisplay.PixelMasks.ReservedMask = 0xFF000000;
            break;

        case PixelBitMask:
            BlpMaskToShift(BlDisplay.PixelMasks.RedMask, &BlpRedShift, &BlpRedBits);
            BlpMaskToShift(BlDisplay.PixelMasks.GreenMask, &BlpGreenShift, &BlpGreenBits);
            BlpMaskToShift(BlDisplay.PixelMasks.BlueMask, &BlpBlueShift, &BlpBlueBits);
            break;

        default:
            break;
    }

    /* Some firmware reports only the visible part, or nothing at all */
    Needed = (ULONGLONG)BlDisplay.PixelsPerScanLine * BlDisplay.Height * sizeof(ULONG);
    if (BlDisplay.FrameBufferSize < Needed)
        BlDisplay.FrameBufferSize = Needed;

    BlDisplay.DirectWrite = (BlDisplay.PixelFormat == PixelBlueGreenRedReserved8BitPerColor);

    BlDisplay.RefreshMilliHz = 0;
    BlDisplay.MaxRefreshHz = 0;
    BlpDisplayQueryEdid();
}

static
NTSTATUS
BlpDisplayAllocateShadow(VOID)
{
    if (BlDisplay.Shadow)
    {
        BlMmFreeMemory(BlDisplay.Shadow);
        BlDisplay.Shadow = NULL;
    }

    BlDisplay.Shadow = BlMmAllocateMemory((SIZE_T)BlDisplay.Width * BlDisplay.Height * sizeof(ULONG),
                                          LoaderFirmwareTemporary);
    if (!BlDisplay.Shadow)
    {
        BlDisplay.Present = FALSE;
        return STATUS_NO_MEMORY;
    }

    BlDisplay.Present = TRUE;
    return STATUS_SUCCESS;
}

ULONG
BlDisplayGetModeCount(VOID)
{
    return BlDisplay.Gop ? BlDisplay.Gop->Mode->MaxMode : 0;
}

BOOLEAN
BlDisplayQueryMode(
    _In_ ULONG Mode,
    _Out_ PULONG Width,
    _Out_ PULONG Height)
{
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;
    UINTN Size;

    *Width = *Height = 0;

    if (!BlDisplay.Gop ||
        EFI_ERROR(BlDisplay.Gop->QueryMode(BlDisplay.Gop, Mode, &Size, &Info)))
    {
        return FALSE;
    }

    *Width = Info->HorizontalResolution;
    *Height = Info->VerticalResolution;

    /* Modes without a linear framebuffer are useless to the kernel */
    if (Info->PixelFormat == PixelBltOnly || Info->PixelFormat >= PixelFormatMax)
    {
        BlFwFreePool(Info);
        return FALSE;
    }

    BlFwFreePool(Info);
    return TRUE;
}

NTSTATUS
BlDisplaySetMode(
    _In_ ULONG Mode)
{
    EFI_STATUS Status;

    if (!BlDisplay.Gop)
        return STATUS_DEVICE_DOES_NOT_EXIST;

    if (Mode == BlDisplay.Gop->Mode->Mode && BlDisplay.Shadow)
        return STATUS_SUCCESS;

    Status = BlDisplay.Gop->SetMode(BlDisplay.Gop, Mode);
    if (EFI_ERROR(Status))
    {
        WARN("SetMode(%lu) failed: 0x%Ix\n", Mode, Status);
        return EfiStatusToNtStatus(Status);
    }

    BlpDisplayUpdateMode();
    TRACE("Display mode %lu: %lux%lu\n", BlDisplay.Mode, BlDisplay.Width, BlDisplay.Height);
    return BlpDisplayAllocateShadow();
}

ULONG
BlDisplayGetSavedPreference(VOID)
{
    ULONG Value = BL_VIDEO_MODE_AUTOMATIC;
    ULONG Size = sizeof(Value);

    if (!NT_SUCCESS(BlFwGetVariable(BL_VIDEO_MODE_VARIABLE, &BlpNocturnalVariableGuid,
                                    &Value, &Size, NULL)) ||
        Size != sizeof(Value))
    {
        return BL_VIDEO_MODE_AUTOMATIC;
    }

    return Value;
}

NTSTATUS
BlDisplaySavePreference(
    _In_ ULONG Preference)
{
    return BlFwSetVariable(BL_VIDEO_MODE_VARIABLE,
                           &BlpNocturnalVariableGuid,
                           EFI_VARIABLE_NON_VOLATILE |
                           EFI_VARIABLE_BOOTSERVICE_ACCESS |
                           EFI_VARIABLE_RUNTIME_ACCESS,
                           &Preference,
                           sizeof(Preference));
}

/*
 * The kernel and the display driver keep the mode chosen here, so pick the
 * biggest one within the limit, in the panel's own aspect ratio. When the
 * firmware already runs that mode nothing is switched (no monitor resync).
 */
static
ULONG
BlpDisplayChooseMode(VOID)
{
    ULONG Preference = BlDisplayGetSavedPreference();
    ULONG Current = BlDisplay.Gop->Mode->Mode;
    ULONG Count = BlDisplayGetModeCount();
    ULONG Mode, Width, Height, Best = MAXULONG;
    ULONG NativeWidth = 0, NativeHeight = 0;
    ULONGLONG BestArea = 0;

    if (Preference != BL_VIDEO_MODE_AUTOMATIC)
    {
        for (Mode = 0; Mode < Count; Mode++)
        {
            if (BlDisplayQueryMode(Mode, &Width, &Height) &&
                Width == (Preference >> 16) && Height == (Preference & 0xFFFF))
            {
                return Mode;
            }
        }
        WARN("Saved resolution %lux%lu is gone, back to automatic\n",
             Preference >> 16, Preference & 0xFFFF);
    }


    /* The largest mode is the panel's native one on practically every GOP */
    for (Mode = 0; Mode < Count; Mode++)
    {
        if (BlDisplayQueryMode(Mode, &Width, &Height) &&
            (ULONGLONG)Width * Height > (ULONGLONG)NativeWidth * NativeHeight)
        {
            NativeWidth = Width;
            NativeHeight = Height;
        }
    }

    for (Mode = 0; Mode < Count; Mode++)
    {
        ULONGLONG Area;

        if (!BlDisplayQueryMode(Mode, &Width, &Height) ||
            Width > BL_VIDEO_MAX_AUTO_WIDTH || Height > BL_VIDEO_MAX_AUTO_HEIGHT)
        {
            continue;
        }

        Area = (ULONGLONG)Width * Height;

        /* Same aspect ratio as the panel counts double, no stretched picture */
        if (NativeHeight && (ULONGLONG)Width * NativeHeight == (ULONGLONG)Height * NativeWidth)
            Area *= 2;

        if (Area > BestArea)
        {
            BestArea = Area;
            Best = Mode;
        }
    }

    return (Best != MAXULONG) ? Best : Current;
}

NTSTATUS
BlDisplayInitialize(
    _In_ BOOLEAN SelectMode)
{
    EFI_HANDLE *Handles = NULL;
    ULONG Count = 0, Index;
    PVOID Interface;
    NTSTATUS Status;

    RtlZeroMemory(&BlDisplay, sizeof(BlDisplay));

    /* The console's GOP is the screen the user looks at */
    if (BlpSystemTable->ConsoleOutHandle &&
        NT_SUCCESS(BlFwGetProtocol(BlpSystemTable->ConsoleOutHandle,
                                   &BlpGraphicsOutputProtocolGuid,
                                   &Interface)))
    {
        BlDisplay.Gop = Interface;
        BlDisplay.GopHandle = BlpSystemTable->ConsoleOutHandle;
    }
    else if (NT_SUCCESS(BlFwLocateHandles(&BlpGraphicsOutputProtocolGuid, &Handles, &Count)))
    {
        for (Index = 0; Index < Count; Index++)
        {
            if (NT_SUCCESS(BlFwGetProtocol(Handles[Index], &BlpGraphicsOutputProtocolGuid, &Interface)))
            {
                BlDisplay.Gop = Interface;
                BlDisplay.GopHandle = Handles[Index];
                break;
            }
        }
        BlFwFreePool(Handles);
    }

    if (!BlDisplay.Gop || !BlDisplay.Gop->Mode || !BlDisplay.Gop->Mode->Info)
    {
        WARN("No graphics output\n");
        BlDisplay.Gop = NULL;
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }

    BlpDisplayUpdateMode();

    if (SelectMode)
    {
        ULONG Mode = BlpDisplayChooseMode();

        if (Mode != BlDisplay.Mode)
        {
            Status = BlDisplaySetMode(Mode);
            if (NT_SUCCESS(Status))
                return Status;
        }
    }

    if (BlDisplay.PixelFormat >= PixelFormatMax)
        return STATUS_NOT_SUPPORTED;

    TRACE("Display %lux%lu stride %lu format %d fb 0x%I64x, %lu mHz\n",
          BlDisplay.Width, BlDisplay.Height, BlDisplay.PixelsPerScanLine,
          BlDisplay.PixelFormat, BlDisplay.FrameBufferBase, BlDisplay.RefreshMilliHz);

    return BlpDisplayAllocateShadow();
}

/* EOF */
