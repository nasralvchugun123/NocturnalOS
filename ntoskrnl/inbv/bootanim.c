/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot Theme & Animation
 * COPYRIGHT:   Copyright 2007 Alex Ionescu (alex.ionescu@reactos.org)
 *              Copyright 2007 Hervé Poussineau (hpoussin@reactos.org)
 *              Copyright 2012-2022 Hermès Bélusca-Maïto
 *              Copyright 2017-2018 Stanislav Motylkov
 *              Copyright 2019-2020 Yaroslav Kibysh
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#include <ntstrsafe.h>
#include <drivers/bootvid/framebuf.h>
#include <drivers/bootvid/nocsplash.h>
#include "inbv/logo.h"
#include "inbv/bootfont.h"

#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

extern ULONG ProgressBarLeft, ProgressBarTop;
extern BOOLEAN ShowProgressBar;
extern VOID (NTAPI *RtlpAssertCallback)(PCSTR Expression, PCSTR File, ULONG Line);

typedef enum _BOOT_ANIM_STATE
{
    AnimOff,
    AnimRunning,
    AnimFading,
    AnimDone,
    AnimFatal
} BOOT_ANIM_STATE;

#define ANIM_TAG            'nAtB'
#define ANIM_NEXT_TICK      (-10000LL)
#define ANIM_HOLD_MS        200
#define ANIM_FADE_MS        300

#define BADGE_MARGIN        24
#define BADGE_PAD           12
#define BADGE_ACCENT        3
#define BADGE_LINE_GAP      6
#define BADGE_PREFIX        "STATUS:FATAL!"
#define BADGE_NOTE_FATAL    "NocturnalOS has stopped working due to a fatal error!"
#define BADGE_NOTE_PANIC    "NocturnalOS has stopped. Details in 10 s or on any key."
#define BADGE_NOTE_SOFT     "NocturnalOS will try to continue without it."

#define CON_MARGIN          16
#define I8042_DATA          ((PUCHAR)0x60)
#define I8042_STATUS        ((PUCHAR)0x64)
#define I8042_OUTPUT_FULL   0x01
#define I8042_AUX_DATA      0x20

static BOOLEAN AnimAvailable = FALSE;
static volatile BOOT_ANIM_STATE AnimState = AnimOff;
static NOC_SPLASH Splash;
static KTIMER AnimTimer;
static KDPC AnimDpc;
static volatile LONG AnimTarget;
static LONG AnimShown;
static ULONGLONG AnimStart;
static ULONGLONG AnimFadeStart;
static ULONG AnimFrames;

static ULONG RedShift, GreenShift, BlueShift;
static ULONG BadgeX, BadgeY, BadgeW, BadgeH;

static BOOLEAN ConActive;
static BOOLEAN ConClearRow;
static ULONG ConScale, ConCols, ConRows, ConCol, ConRow;

/* FUNCTIONS *****************************************************************/

static
ULONG
BootAnimMaskShift(
    _In_ ULONG Mask)
{
    ULONG Shift = 0;

    while (Shift < 31 && !(Mask & (1UL << Shift)))
        Shift++;

    return Shift;
}

static
ULONG
BootAnimRgb(
    _In_ ULONG Red,
    _In_ ULONG Green,
    _In_ ULONG Blue)
{
    return 0xFF000000UL | (Red << RedShift) | (Green << GreenShift) | (Blue << BlueShift);
}

static
VOID
BootAnimFill(
    _In_ ULONG X,
    _In_ ULONG Y,
    _In_ ULONG Width,
    _In_ ULONG Height,
    _In_ ULONG Color)
{
    ULONG Column, Line;

    for (Line = 0; Line < Height; Line++)
    {
        PULONG Row = Splash.Fb + (Y + Line) * Splash.Pitch + X;

        for (Column = 0; Column < Width; Column++)
            Row[Column] = Color;
    }
}

static
ULONG
BootAnimDrawText(
    _In_ ULONG X,
    _In_ ULONG Y,
    _In_ PCSTR Text,
    _In_ ULONG MaxChars,
    _In_ ULONG Scale,
    _In_ ULONG Color)
{
    ULONG Count;

    for (Count = 0; Text[Count] && Count < MaxChars; Count++)
    {
        UCHAR Char = (UCHAR)Text[Count];
        const UCHAR *Glyph;
        ULONG Row, Bit;

        if (Char < BOOT_FONT_FIRST || Char > BOOT_FONT_LAST)
            Char = '?';

        Glyph = &BootFont[(Char - BOOT_FONT_FIRST) * BOOT_FONT_H];

        for (Row = 0; Row < BOOT_FONT_H; Row++)
        {
            for (Bit = 0; Bit < BOOT_FONT_W; Bit++)
            {
                if (Glyph[Row] & (0x80 >> Bit))
                {
                    BootAnimFill(X + (Count * BOOT_FONT_W + Bit) * Scale,
                                 Y + Row * Scale,
                                 Scale,
                                 Scale,
                                 Color);
                }
            }
        }
    }

    return Count;
}

/* lock free, this has to work from a bugcheck */
static
VOID
BootAnimDrawBadge(
    _In_ PCSTR Detail,
    _In_ PCSTR Note)
{
    ULONG Scale = (Splash.Height >= 1440) ? 2 : 1;
    ULONG CharW = BOOT_FONT_W * Scale;
    ULONG LineH = BOOT_FONT_H * Scale;
    ULONG PrefixChars = sizeof(BADGE_PREFIX);
    ULONG MaxChars = (Splash.Width - 2 * BADGE_MARGIN - 2 * BADGE_PAD) / CharW;
    ULONG TopChars = PrefixChars + (ULONG)strlen(Detail);
    ULONG NoteChars = (ULONG)strlen(Note);
    ULONG Chars, X, Y, Width, Height, TextX, TextY;

    TopChars = min(TopChars, MaxChars);
    NoteChars = min(NoteChars, MaxChars);
    Chars = max(TopChars, NoteChars);

    Width = Chars * CharW + 2 * BADGE_PAD;
    Height = BADGE_ACCENT + 2 * BADGE_PAD + 2 * LineH + BADGE_LINE_GAP;
    X = Splash.Width - BADGE_MARGIN - Width;
    Y = BADGE_MARGIN;

    if (BadgeW != 0)
        BootAnimFill(BadgeX, BadgeY, BadgeW, BadgeH, BootAnimRgb(0, 0, 0));

    BadgeX = X;
    BadgeY = Y;
    BadgeW = Width;
    BadgeH = Height;

    BootAnimFill(X, Y, Width, Height, BootAnimRgb(0x18, 0x18, 0x1C));
    BootAnimFill(X, Y, Width, BADGE_ACCENT, BootAnimRgb(0xFF, 0x3B, 0x30));

    TextX = X + BADGE_PAD;
    TextY = Y + BADGE_ACCENT + BADGE_PAD;

    BootAnimDrawText(TextX, TextY, BADGE_PREFIX, TopChars, Scale, BootAnimRgb(0xFF, 0x3B, 0x30));
    if (TopChars > PrefixChars)
    {
        BootAnimDrawText(TextX + PrefixChars * CharW,
                         TextY,
                         Detail,
                         TopChars - PrefixChars,
                         Scale,
                         BootAnimRgb(0xFF, 0xFF, 0xFF));
    }

    BootAnimDrawText(TextX,
                     TextY + LineH + BADGE_LINE_GAP,
                     Note,
                     NoteChars,
                     Scale,
                     BootAnimRgb(0xA8, 0xA8, 0xB0));
}

static
BOOLEAN
BootAnimIsVisible(VOID)
{
    return (AnimState == AnimRunning) || (AnimState == AnimFading);
}

static
VOID
BootAnimDriverName(
    _In_ PCUNICODE_STRING Driver,
    _Out_writes_z_(Size) PCHAR Name,
    _In_ ULONG Size)
{
    ULONG Count = min(Driver->Length / sizeof(WCHAR), Size - 1);
    ULONG Index;

    for (Index = 0; Index < Count && Driver->Buffer[Index] != L'.'; Index++)
    {
        WCHAR Char = Driver->Buffer[Index];
        Name[Index] = (Char >= 0x20 && Char < 0x7F) ? (CHAR)Char : '?';
    }

    Name[Index] = ANSI_NULL;
}

BOOLEAN
NTAPI
BootAnimReportBugCheck(
    _In_ ULONG BugCheckCode,
    _In_opt_ PUNICODE_STRING Driver)
{
    CHAR Detail[128];
    CHAR Name[48];
    ANSI_STRING Text;

    if (!BootAnimIsVisible())
        return FALSE;

    AnimState = AnimFatal;

    /* the badge stays, nothing may print over it now */
    InbvInstallDisplayStringFilter(NULL);
    InbvEnableDisplayString(FALSE);

    if (Driver)
    {
        BootAnimDriverName(Driver, Name, sizeof(Name));
        RtlStringCbPrintfA(Detail, sizeof(Detail),
        "driver %s crashed the system (0x%08lX)", Name, BugCheckCode);
    }
    else if (KeGetBugMessageText(BugCheckCode, &Text))
    {
        USHORT Length = 0;

        while (Length < Text.Length && Text.Buffer[Length] != '\r' && Text.Buffer[Length] != '\n')
            Length++;

        RtlStringCbPrintfA(Detail, sizeof(Detail),
                           "Kernel panic %.*s (0x%08lX)", min(Length, 48), Text.Buffer, BugCheckCode);
    }
    else
    {
        RtlStringCbPrintfA(Detail, sizeof(Detail), "Kernel panic (0x%08lX)", BugCheckCode);
    }

    BootAnimDrawBadge(Detail, BADGE_NOTE_PANIC);
    return TRUE;
}

/* Bugcheck runs with interrupts off, so the keyboard is polled */
static
BOOLEAN
BootAnimKeyPressed(VOID)
{
    UCHAR Status = READ_PORT_UCHAR(I8042_STATUS);
    UCHAR Code;

    if (Status == 0xFF || !(Status & I8042_OUTPUT_FULL))
        return FALSE;

    Code = READ_PORT_UCHAR(I8042_DATA);
    if (Status & I8042_AUX_DATA)
        return FALSE;

    /* make codes only, prefixes and replies are all >= 0x80 */
    return !(Code & 0x80);
}

/* 0 waits forever */
static
BOOLEAN
BootAnimWaitKey(
    _In_ ULONG TimeoutSeconds)
{
    ULONG Step;

    /* drop what was queued before the crash, a held key included */
    for (Step = 0; Step < 32; Step++)
    {
        if (!(READ_PORT_UCHAR(I8042_STATUS) & I8042_OUTPUT_FULL))
            break;
        READ_PORT_UCHAR(I8042_DATA);
    }

    for (Step = 0; !TimeoutSeconds || Step < TimeoutSeconds * 100; Step++)
    {
        if (BootAnimKeyPressed())
            return TRUE;
        KeStallExecutionProcessor(10000);
    }

    return FALSE;
}

static
ULONG
BootAnimConColor(VOID)
{
    return BootAnimRgb(0x00, 0x00, 0xAA);
}

static
VOID
BootAnimConClearRow(
    _In_ ULONG Row)
{
    ULONG LineH = (BOOT_FONT_H + 1) * ConScale;

    BootAnimFill(0, CON_MARGIN + Row * LineH, Splash.Width, LineH, BootAnimConColor());
}

static
VOID
BootAnimConNewLine(VOID)
{
    ULONG LineH = (BOOT_FONT_H + 1) * ConScale;
    ULONG Top = CON_MARGIN;
    ULONG Line;

    ConCol = 0;
    if (++ConRow < ConRows)
        return;

    for (Line = Top; Line < Top + (ConRows - 1) * LineH; Line++)
    {
        RtlMoveMemory(Splash.Fb + Line * Splash.Pitch,
                      Splash.Fb + (Line + LineH) * Splash.Pitch,
                      Splash.Width * sizeof(ULONG));
    }

    ConRow = ConRows - 1;
    BootAnimConClearRow(ConRow);
}

BOOLEAN
NTAPI
BootAnimConsoleActive(VOID)
{
    return ConActive;
}

/* Same rules as bootvid: \r alone rewrites the row */
VOID
NTAPI
BootAnimConsolePrint(
    _In_ PCSTR String)
{
    ULONG LineH = (BOOT_FONT_H + 1) * ConScale;
    CHAR Char[2] = { 0, 0 };

    for (; *String; String++)
    {
        if (*String == '\n')
        {
            BootAnimConNewLine();
            ConClearRow = FALSE;
        }
        else if (*String == '\r')
        {
            ConCol = 0;
            if (String[1] != '\n')
                ConClearRow = TRUE;
        }
        else
        {
            if (ConClearRow)
            {
                BootAnimConClearRow(ConRow);
                ConClearRow = FALSE;
            }
            if (ConCol >= ConCols)
                BootAnimConNewLine();

            Char[0] = *String;
            BootAnimDrawText(CON_MARGIN + ConCol * BOOT_FONT_W * ConScale,
                             CON_MARGIN + ConRow * LineH,
                             Char,
                             1,
                             ConScale,
                             BootAnimRgb(0xFF, 0xFF, 0xFF));
            ConCol++;
        }
    }
}

/* Details come up on a key, or on their own: a USB-only keyboard is dead here */
#define DETAILS_AUTO_SECONDS    10

/* TRUE when the blue screen now owns the splash framebuffer */
BOOLEAN
NTAPI
BootAnimWaitForDetails(
    _In_ ULONG TimeoutSeconds)
{
    if (AnimState != AnimFatal)
        return FALSE;

    /* no i8042 at all: nobody can press anything */
    if (READ_PORT_UCHAR(I8042_STATUS) != 0xFF)
    {
        if (!TimeoutSeconds || TimeoutSeconds > DETAILS_AUTO_SECONDS)
            TimeoutSeconds = DETAILS_AUTO_SECONDS;
        BootAnimWaitKey(TimeoutSeconds);
    }

    ConScale = (Splash.Height >= 1440) ? 2 : 1;
    ConCols = (Splash.Width - 2 * CON_MARGIN) / (BOOT_FONT_W * ConScale);
    ConRows = (Splash.Height - 2 * CON_MARGIN) / ((BOOT_FONT_H + 1) * ConScale);
    ConCol = ConRow = 0;
    ConClearRow = FALSE;

    BootAnimFill(0, 0, Splash.Width, Splash.Height, BootAnimConColor());
    ConActive = TRUE;
    return TRUE;
}

/* keep the details up for a photo, the caller reboots afterwards */
VOID
NTAPI
BootAnimHoldDetails(VOID)
{
    if (!ConActive)
        return;

    BootAnimConsolePrint("\r\nRestarting in 60 s, any key restarts now.");
    BootAnimWaitKey(60);
}

VOID
NTAPI
BootAnimReportDriverFailure(
    _In_ PCUNICODE_STRING Driver,
    _In_ NTSTATUS Status)
{
    CHAR Detail[128];
    CHAR Name[48];

    if (!BootAnimIsVisible())
        return;

    BootAnimDriverName(Driver, Name, sizeof(Name));
    RtlStringCbPrintfA(Detail, sizeof(Detail),
    "driver %s failed to start (0x%08lX)", Name, Status);

    InbvAcquireLock();
    BootAnimDrawBadge(Detail, BADGE_NOTE_SOFT);
    InbvReleaseLock();
}

static
VOID
NTAPI
BootAnimReportAssert(
    _In_ PCSTR Expression,
    _In_ PCSTR File,
    _In_ ULONG Line)
{
    CHAR Detail[128];
    SIZE_T Length = strlen(File);
    BOOLEAN UseLock = (KeGetCurrentIrql() <= DISPATCH_LEVEL);

    UNREFERENCED_PARAMETER(Expression);

    if (!BootAnimIsVisible())
        return;

    RtlStringCbPrintfA(Detail, sizeof(Detail),
                       "ASSERT failed %s:%lu", (Length > 48) ? File + Length - 48 : File, Line);

    if (UseLock) InbvAcquireLock();
    BootAnimDrawBadge(Detail, BADGE_NOTE_FATAL);
    if (UseLock) InbvReleaseLock();
}

/* Under the lock, so a frame drawing on another CPU is finished first */
static
VOID
BootAnimStop(VOID)
{
    InbvAcquireLock();
    if (BootAnimIsVisible())
    {
        KeCancelTimer(&AnimTimer);
        AnimState = AnimDone;
    }
    InbvReleaseLock();
}

/* a DPC so the frames keep coming whatever the init thread is doing */
static
VOID
NTAPI
BootAnimDpcRoutine(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2)
{
    ULONGLONG Now = KeQueryInterruptTime();
    LONG Target = AnimTarget;
    LONG Previous;
    LARGE_INTEGER DueTime;
    ULONG Alpha = 256;
    BOOLEAN Finished = FALSE;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);

    InbvAcquireLock();

    if (!BootAnimIsVisible() || InbvGetDisplayState() != INBV_DISPLAY_STATE_OWNED)
    {
        KeCancelTimer(&AnimTimer);
        if (BootAnimIsVisible())
            AnimState = AnimDone;
        InbvReleaseLock();
        return;
    }

    Previous = AnimShown;
    if (AnimShown < Target)
        AnimShown = min(AnimShown + (Target - AnimShown) / 8 + 12, Target);

    if (AnimState == AnimRunning && AnimShown >= NOC_PROGRESS_MAX)
    {
        AnimState = AnimFading;
        AnimFadeStart = Now;
    }

    if (AnimState == AnimFading)
    {
        ULONG Elapsed = (ULONG)((Now - AnimFadeStart) / 10000);

        if (Elapsed >= ANIM_HOLD_MS + ANIM_FADE_MS)
        {
            Alpha = 0;
            Finished = TRUE;
        }
        else if (Elapsed > ANIM_HOLD_MS)
        {
            Alpha = 256 - (Elapsed - ANIM_HOLD_MS) * 256 / ANIM_FADE_MS;
        }
    }

    if (Alpha < 256)
    {
        NocSplashDrawLogo(&Splash, 256, Alpha);
        NocSplashDrawBar(&Splash, (ULONG)AnimShown, Alpha);
    }
    else if (AnimShown != Previous)
    {
        NocSplashAdvanceBar(&Splash, (ULONG)Previous, (ULONG)AnimShown);
    }

    AnimFrames++;

    if (Finished)
    {
        AnimState = AnimDone;
        DPRINT1("BootAnim: %lu frames in %lu ms\n",
                AnimFrames,
                (ULONG)((Now - AnimStart) / 10000));
    }
    else
    {
        /* one shot, a slow frame must never starve the boot */
        DueTime.QuadPart = ANIM_NEXT_TICK;
        KeSetTimer(&AnimTimer, DueTime, &AnimDpc);
    }

    InbvReleaseLock();
}

CODE_SEG("INIT")
static
BOOLEAN
BootAnimFindFramebuffer(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _Out_ PPHYSICAL_ADDRESS Base,
    _Out_ PCM_FRAMEBUF_DEVICE_DATA Data)
{
    PCONFIGURATION_COMPONENT_DATA Entry;
    PCM_PARTIAL_RESOURCE_LIST List;
    BOOLEAN HaveBase = FALSE;
    BOOLEAN HaveData = FALSE;
    ULONG Index;

    Entry = KeFindConfigurationEntry(LoaderBlock->ConfigurationRoot,
                                     ControllerClass,
                                     DisplayController,
                                     NULL);
    if (!Entry || !Entry->ConfigurationData ||
        Entry->ComponentEntry.ConfigurationDataLength < sizeof(CM_PARTIAL_RESOURCE_LIST))
    {
        return FALSE;
    }

    List = Entry->ConfigurationData;
    if (List->Version < 1 || (List->Version == 1 && List->Revision < 2))
        return FALSE;

    for (Index = 0; Index < List->Count; Index++)
    {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor = &List->PartialDescriptors[Index];

        if (Descriptor->Type == CmResourceTypeMemory && !HaveBase)
        {
            *Base = Descriptor->u.Memory.Start;
            HaveBase = TRUE;
        }
        else if (Descriptor->Type == CmResourceTypeDeviceSpecific &&
                 Descriptor->u.DeviceSpecificData.DataSize >= sizeof(*Data))
        {
            RtlCopyMemory(Data, Descriptor + 1, sizeof(*Data));
            HaveData = TRUE;
        }
    }

    return HaveBase && HaveData;
}

CODE_SEG("INIT")
BOOLEAN
NTAPI
BootAnimInitialize(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ ULONG Count)
{
    CM_FRAMEBUF_DEVICE_DATA Data;
    PHYSICAL_ADDRESS Base;
    PCSTR Options = LoaderBlock->LoadOptions;
    PULONG Framebuffer;
    PUCHAR Logo;
    SIZE_T Size;

    UNREFERENCED_PARAMETER(Count);

    /* text boots keep the plain screen */
    if (Options && (strstr(Options, "SOS") ||
                    strstr(Options, "NOGUIBOOT") ||
                    strstr(Options, "DEBUGPORT=SCREEN")))
    {
        return TRUE;
    }

    if (!BootAnimFindFramebuffer(LoaderBlock, &Base, &Data) ||
        Data.BitsPerPixel != 32 ||
        Data.ScreenWidth < SCREEN_WIDTH ||
        Data.ScreenHeight < SCREEN_HEIGHT)
    {
        return TRUE;
    }

    Base.QuadPart += Data.FrameBufferOffset;
    Size = (SIZE_T)Data.ScreenHeight * Data.PixelsPerScanLine * sizeof(ULONG);

    Framebuffer = MmMapIoSpace(Base, Size, MmFrameBufferCached);
    if (!Framebuffer)
        Framebuffer = MmMapIoSpace(Base, Size, MmNonCached);
    if (!Framebuffer)
        return TRUE;

    NocSplashSetup(&Splash,
                   Framebuffer,
                   Data.ScreenWidth,
                   Data.ScreenHeight,
                   Data.PixelsPerScanLine);

    Logo = ExAllocatePoolWithTag(NonPagedPool, NocSplashLogoBytes(&Splash), ANIM_TAG);
    if (!Logo)
    {
        MmUnmapIoSpace(Framebuffer, Size);
        return TRUE;
    }

    NocSplashBuildLogo(&Splash, Logo);

    RedShift = BootAnimMaskShift(Data.PixelMasks.RedMask);
    GreenShift = BootAnimMaskShift(Data.PixelMasks.GreenMask);
    BlueShift = BootAnimMaskShift(Data.PixelMasks.BlueMask);

    KeInitializeTimerEx(&AnimTimer, SynchronizationTimer);
    KeInitializeDpc(&AnimDpc, BootAnimDpcRoutine, NULL);

    RtlpAssertCallback = BootAnimReportAssert;
    AnimAvailable = TRUE;

    return TRUE;
}

/**
 * @brief
 * Ticks the progress bar. Used by InbvUpdateProgressBar() and related.
 *
 * @param[in]   SubPercentTimes100
 * The progress percentage, scaled up by 100.
 *
 * @return None.
 **/
VOID
NTAPI
BootAnimTickProgressBar(
    _In_ ULONG SubPercentTimes100)
{
    ULONG FillCount;

    if (AnimAvailable)
    {
        LONG Target = NOC_LOADER_SHARE +
                      (LONG)(SubPercentTimes100 * (NOC_PROGRESS_MAX - NOC_LOADER_SHARE) / NOC_PROGRESS_MAX);

        if (Target > AnimTarget)
            AnimTarget = Target;

        return;
    }

    /* Make sure the progress bar is enabled, that we own and are installed */
    ASSERT(ShowProgressBar &&
           InbvBootDriverInstalled &&
           (InbvGetDisplayState() == INBV_DISPLAY_STATE_OWNED));

    /* Compute fill count */
    FillCount = VID_PROGRESS_BAR_WIDTH * SubPercentTimes100 / (100 * 100);

    /* Acquire the lock */
    InbvAcquireLock();

    /* Fill the progress bar */
    VidSolidColorFill(ProgressBarLeft,
                      ProgressBarTop,
                      ProgressBarLeft + FillCount,
                      ProgressBarTop + VID_PROGRESS_BAR_HEIGHT,
                      BV_COLOR_WHITE);

    /* Release the lock */
    InbvReleaseLock();
}

static
VOID
DisplayBootText(VOID)
{
    /* Set text-mode colors and scroll region */
    InbvSetTextColor(BV_COLOR_WHITE);
    InbvSolidColorFill(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1,
                       BV_COLOR_DARK_GRAY);
    InbvSetScrollRegion(VID_SCROLL_AREA_LEFT, VID_SCROLL_AREA_TOP,
                        VID_SCROLL_AREA_RIGHT, VID_SCROLL_AREA_BOTTOM);
}

/*
 * Stays installed until the first real text arrives, which can be long after
 * the INIT section is gone (AUTOCHK, SMSS): must not live in INIT itself.
 */
static
VOID
NTAPI
DisplayFilter(
    _Inout_ PCSTR* String)
{
    /* AUTOCHK prints dots while it has nothing to say, keep the splash */
    if (strcmp(*String, ".") == 0)
        *String = "";

    if (**String)
    {
        /* Remove the filter */
        InbvInstallDisplayStringFilter(NULL);

        /* the splash boot skips the palette setup, text needs it */
        BootAnimStop();
        InbvResetDisplay();

        DisplayBootText();
    }
}

CODE_SEG("INIT")
VOID
NTAPI
DisplayBootBitmap(
    _In_ BOOLEAN TextMode)
{
    ShowProgressBar = FALSE;

    if (TextMode)
    {
        DisplayBootText();
    }
    else
    {
        /* Is the boot driver installed? */
        if (!InbvBootDriverInstalled) return;

        /* Clear the screen, the splash continues the loader's picture instead */
        if (!AnimAvailable)
        {
            InbvSolidColorFill(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1,
                               BV_COLOR_BLACK);
        }

        /* Set progress bar coordinates and display it */
        InbvSetProgressBarCoordinates(VID_PROGRESS_BAR_LEFT,
                                      VID_PROGRESS_BAR_TOP);

        /* Set filter which will draw text display if needed */
        InbvInstallDisplayStringFilter(DisplayFilter);

        if (AnimAvailable)
        {
            LARGE_INTEGER DueTime;

            AnimTarget = AnimShown = NOC_LOADER_SHARE;
            AnimStart = KeQueryInterruptTime();

            NocSplashDrawLogo(&Splash, 256, 256);
            NocSplashDrawBar(&Splash, (ULONG)AnimShown, 256);

            AnimState = AnimRunning;
            DueTime.QuadPart = ANIM_NEXT_TICK;
            KeSetTimer(&AnimTimer, DueTime, &AnimDpc);
        }
    }
}

CODE_SEG("INIT")
VOID
NTAPI
FinalizeBootLogo(VOID)
{
    /* the splash fades out by itself */
    if (AnimAvailable)
        return;

    /* Acquire lock and check the display state */
    InbvAcquireLock();
    if (InbvGetDisplayState() == INBV_DISPLAY_STATE_OWNED)
    {
        /* Clear the screen */
        VidSolidColorFill(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1,
                          BV_COLOR_BLACK);
    }
    InbvReleaseLock();
}

VOID
NTAPI
DisplayShutdownBitmap(VOID)
{
    InbvInstallDisplayStringFilter(NULL);
    InbvEnableDisplayString(TRUE);
    InbvSolidColorFill(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1,
                       BV_COLOR_BLACK);
    InbvSetScrollRegion(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1);
}

VOID
NTAPI
DisplayShutdownText(VOID)
{
    ULONG i;

    for (i = 0; i < 25; ++i) InbvDisplayString("\r\n");
    InbvDisplayString("                       ");
    InbvDisplayString("The system may be powered off now.\r\n");
}
