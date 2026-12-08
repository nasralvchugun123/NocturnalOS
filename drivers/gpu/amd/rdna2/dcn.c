/*
 * PROJECT:     NocturnalOS AMD RDNA2 graphics driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     DCN 3.1.6: the pipe of the firmware, scaled modes, the mode interface
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "rdna2.h"

/*
 * The firmware (GOP) lit one pipe: HUBP n -> DPP n -> MPC -> OPP -> OTG ->
 * the eDP panel. The timing, clocks and the link are left alone. A smaller
 * mode is the top left Width x Height of the same surface: the HUBP viewport
 * shrinks and DSCL scales it up, 2 taps with the hardcoded bilinear
 * coefficients (dpp1_dscl_set_scaler_manual_scale), keeping the aspect: the
 * rest of the panel is the black MPC background.
 *
 * Everything is written with the OTG master update lock held, so it lands at
 * one VUPDATE. An underflow after the switch puts the native state back.
 */

#define RDNA2_MIN_WIDTH             640
#define RDNA2_MIN_HEIGHT            480
#define RDNA2_FORMAT_ARGB8888       8
#define RDNA2_DSCL_MODE_RGB         1
#define RDNA2_LB_MEMORY_CONFIG_0    0
#define RDNA2_LB_MEMORY_CONFIG_1    1
#define RDNA2_LB_MEMORY_CONFIG_2    2
#define RDNA2_LB_MAX_PARTITIONS     63
#define RDNA2_SETTLE_FRAMES         3

static const struct { USHORT Width, Height; } Rdna2StandardModes[] =
{
    {  640,  480 }, {  800,  600 }, { 1024,  768 }, { 1152,  864 }, { 1280,  720 },
    { 1280,  768 }, { 1280,  800 }, { 1280,  960 }, { 1280, 1024 }, { 1360,  768 },
    { 1366,  768 }, { 1400, 1050 }, { 1440,  900 }, { 1600,  900 }, { 1600, 1024 },
    { 1600, 1200 }, { 1680, 1050 }, { 1920, 1080 }, { 1920, 1200 }, { 2048, 1152 },
    { 2560, 1440 }, { 2560, 1600 },
};

/* Registers a mode switch touches: saved at start, put back for the native mode */
typedef enum _RDNA2_SAVED
{
    SavedViewportStart = 0,
    SavedViewportDim,
    SavedAutocal,
    SavedDsclControl,
    SavedRecoutStart,
    SavedRecoutSize,
    SavedMpcSize,
    SavedSclMode,
    SavedLbMemoryCtrl,
    SavedHRatio,
    SavedHInit,
    SavedHRatioC,
    SavedHInitC,
    SavedVRatio,
    SavedVInit,
    SavedVInitBot,
    SavedVRatioC,
    SavedVInitC,
    SavedVInitBotC,
    SavedTapControl,
    SavedTwoTap,
    SavedCount
} RDNA2_SAVED;

static ULONG Rdna2SavedReg[SavedCount];
static ULONG Rdna2SavedValue[SavedCount];
static PDEVICE_OBJECT Rdna2ModeDeviceObject;

/* STATE **********************************************************************/

static
VOID
Rdna2DcnRegisterList(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Pipe)
{
    Rdna2SavedReg[SavedViewportStart] = DCN_REG(Adapter, regHUBP0_DCSURF_PRI_VIEWPORT_START, HUBP, Pipe);
    Rdna2SavedReg[SavedViewportDim]   = DCN_REG(Adapter, regHUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, HUBP, Pipe);
    Rdna2SavedReg[SavedAutocal]       = DCN_REG(Adapter, regDSCL0_DSCL_AUTOCAL, DSCL, Pipe);
    Rdna2SavedReg[SavedDsclControl]   = DCN_REG(Adapter, regDSCL0_DSCL_CONTROL, DSCL, Pipe);
    Rdna2SavedReg[SavedRecoutStart]   = DCN_REG(Adapter, regDSCL0_RECOUT_START, DSCL, Pipe);
    Rdna2SavedReg[SavedRecoutSize]    = DCN_REG(Adapter, regDSCL0_RECOUT_SIZE, DSCL, Pipe);
    Rdna2SavedReg[SavedMpcSize]       = DCN_REG(Adapter, regDSCL0_MPC_SIZE, DSCL, Pipe);
    Rdna2SavedReg[SavedSclMode]       = DCN_REG(Adapter, regDSCL0_SCL_MODE, DSCL, Pipe);
    Rdna2SavedReg[SavedLbMemoryCtrl]  = DCN_REG(Adapter, regDSCL0_LB_MEMORY_CTRL, DSCL, Pipe);
    Rdna2SavedReg[SavedHRatio]        = DCN_REG(Adapter, regDSCL0_SCL_HORZ_FILTER_SCALE_RATIO, DSCL, Pipe);
    Rdna2SavedReg[SavedHInit]         = DCN_REG(Adapter, regDSCL0_SCL_HORZ_FILTER_INIT, DSCL, Pipe);
    Rdna2SavedReg[SavedHRatioC]       = DCN_REG(Adapter, regDSCL0_SCL_HORZ_FILTER_SCALE_RATIO_C, DSCL, Pipe);
    Rdna2SavedReg[SavedHInitC]        = DCN_REG(Adapter, regDSCL0_SCL_HORZ_FILTER_INIT_C, DSCL, Pipe);
    Rdna2SavedReg[SavedVRatio]        = DCN_REG(Adapter, regDSCL0_SCL_VERT_FILTER_SCALE_RATIO, DSCL, Pipe);
    Rdna2SavedReg[SavedVInit]         = DCN_REG(Adapter, regDSCL0_SCL_VERT_FILTER_INIT, DSCL, Pipe);
    Rdna2SavedReg[SavedVInitBot]      = DCN_REG(Adapter, regDSCL0_SCL_VERT_FILTER_INIT_BOT, DSCL, Pipe);
    Rdna2SavedReg[SavedVRatioC]       = DCN_REG(Adapter, regDSCL0_SCL_VERT_FILTER_SCALE_RATIO_C, DSCL, Pipe);
    Rdna2SavedReg[SavedVInitC]        = DCN_REG(Adapter, regDSCL0_SCL_VERT_FILTER_INIT_C, DSCL, Pipe);
    Rdna2SavedReg[SavedVInitBotC]     = DCN_REG(Adapter, regDSCL0_SCL_VERT_FILTER_INIT_BOT_C, DSCL, Pipe);
    Rdna2SavedReg[SavedTapControl]    = DCN_REG(Adapter, regDSCL0_SCL_TAP_CONTROL, DSCL, Pipe);
    Rdna2SavedReg[SavedTwoTap]        = DCN_REG(Adapter, regDSCL0_DSCL_2TAP_CONTROL, DSCL, Pipe);
}

static
ULONG
Rdna2DcnFrameCount(
    _In_ PRDNA2_ADAPTER Adapter)
{
    return FGET(RDCN(Adapter, regOTG0_OTG_STATUS_FRAME_COUNT, OTG, Adapter->Display.Otg),
                OTG0_OTG_STATUS_FRAME_COUNT, OTG_FRAME_COUNT);
}

#define RDNA2_REFRESH_FRAMES        30
#define RDNA2_FRAME_COUNT_MASK      (OTG0_OTG_STATUS_FRAME_COUNT__OTG_FRAME_COUNT_MASK >> \
                                     OTG0_OTG_STATUS_FRAME_COUNT__OTG_FRAME_COUNT__SHIFT)

/* Busy waits for the frame counter to move past Count, at most 100 ms; the time it moved */
static
BOOLEAN
Rdna2DcnFrameEdge(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Count,
    _Out_ PLARGE_INTEGER When)
{
    ULONG Waited;

    for (Waited = 0; Waited < 100000; Waited += 10)
    {
        if (((Rdna2DcnFrameCount(Adapter) - Count) & RDNA2_FRAME_COUNT_MASK) != 0)
        {
            *When = KeQueryPerformanceCounter(NULL);
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

/*
 * The real refresh: from one frame edge to the one RDNA2_REFRESH_FRAMES later,
 * against the performance counter. Sleeping only the middle of it: the timer
 * tick is 10-15 ms, the edges are caught to some microseconds.
 */
static
ULONG
Rdna2DcnMeasureRefresh(
    _In_ PRDNA2_ADAPTER Adapter)
{
    LARGE_INTEGER Start, End, Frequency;
    ULONG First, Target;
    LONGLONG Ticks;

    KeQueryPerformanceCounter(&Frequency);

    if (!Rdna2DcnFrameEdge(Adapter, Rdna2DcnFrameCount(Adapter), &Start))
        return 0;
    First = Rdna2DcnFrameCount(Adapter);
    Target = (First + RDNA2_REFRESH_FRAMES - 1) & RDNA2_FRAME_COUNT_MASK;

    /* Short sleeps while far from the end (a tick is a few frames at high rates), then busy */
    for (;;)
    {
        ULONG Left = (Target - Rdna2DcnFrameCount(Adapter)) & RDNA2_FRAME_COUNT_MASK;

        if (Left == 0 || Left >= RDNA2_REFRESH_FRAMES)
            break;
        if (Left > 8)
            Rdna2SleepMs(5);
        else
            KeStallExecutionProcessor(10);
    }

    /* Overslept past the target: the end edge would be late, no number then */
    if (Rdna2DcnFrameCount(Adapter) != Target)
        return 0;

    if (!Rdna2DcnFrameEdge(Adapter, Target, &End))
        return 0;

    Ticks = End.QuadPart - Start.QuadPart;
    if (Ticks <= 0)
        return 0;

    return (ULONG)((ULONGLONG)RDNA2_REFRESH_FRAMES * 1000 * Frequency.QuadPart / (ULONGLONG)Ticks);
}

static
VOID
Rdna2DcnBuildModes(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_DISPLAY Display = &Adapter->Display;
    ULONG Refresh = (Display->RefreshMilliHz + 500) / 1000;
    ULONG i;

    Display->ModeCount = 0;
    Display->Modes[0].Width = Display->HActive;
    Display->Modes[0].Height = Display->VActive;
    Display->Modes[0].RefreshHz = Refresh;
    Display->Modes[0].Flags = RXGK_MODE_NATIVE;
    Display->ModeCount = 1;

    if (!Rdna2Config.Modes || !Rdna2StageAllowed(Rdna2StageModeSet))
        return;

    for (i = 0; i < RTL_NUMBER_OF(Rdna2StandardModes) && Display->ModeCount < RXGK_MODE_MAX; i++)
    {
        ULONG W = Rdna2StandardModes[i].Width, H = Rdna2StandardModes[i].Height;

        if (W > Display->HActive || H > Display->VActive || (W == Display->HActive && H == Display->VActive))
            continue;
        if (W < RDNA2_MIN_WIDTH || H < RDNA2_MIN_HEIGHT)
            continue;

        Display->Modes[Display->ModeCount].Width = W;
        Display->Modes[Display->ModeCount].Height = H;
        Display->Modes[Display->ModeCount].RefreshHz = Refresh;
        Display->Modes[Display->ModeCount].Flags = 0;
        Display->ModeCount++;
    }
}

NTSTATUS
Rdna2DcnInitialize(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_DISPLAY Display = &Adapter->Display;
    ULONG Pipe, i;

    PAGED_CODE();

    Display->Found = FALSE;
    Rdna2Log("rdna2: DMCUB_CNTL 0x%08lx\n", Rdna2Read(Adapter, RDNA2_REG(Adapter, Dcn, regDMCUB_CNTL)));

    for (Pipe = 0; Pipe < DCN_PIPES; Pipe++)
    {
        ULONG Clk = RDCN(Adapter, regHUBP0_HUBP_CLK_CNTL, HUBP, Pipe);
        ULONG Cntl = RDCN(Adapter, regHUBP0_DCHUBP_CNTL, HUBP, Pipe);
        ULONG Otg = FGET(Cntl, HUBP0_DCHUBP_CNTL, HUBP_VTG_SEL);
        ULONG OtgCntl = 0, Hbs, Hbe, Vbs, Vbe;

        Rdna2Log("rdna2: pipe %lu: HUBP clock %lu, blank %lu, OTG %lu\n", Pipe,
                 FGET(Clk, HUBP0_HUBP_CLK_CNTL, HUBP_CLOCK_ENABLE),
                 FGET(Cntl, HUBP0_DCHUBP_CNTL, HUBP_BLANK_EN), Otg);

        if (!FGET(Clk, HUBP0_HUBP_CLK_CNTL, HUBP_CLOCK_ENABLE) || FGET(Cntl, HUBP0_DCHUBP_CNTL, HUBP_BLANK_EN))
            continue;
        if (Otg >= DCN_PIPES)
            continue;

        OtgCntl = RDCN(Adapter, regOTG0_OTG_CONTROL, OTG, Otg);
        if (!FGET(OtgCntl, OTG0_OTG_CONTROL, OTG_MASTER_EN) || Display->Found)
            continue;

        Hbs = RDCN(Adapter, regOTG0_OTG_H_BLANK_START_END, OTG, Otg);
        Vbs = RDCN(Adapter, regOTG0_OTG_V_BLANK_START_END, OTG, Otg);
        Hbe = FGET(Hbs, OTG0_OTG_H_BLANK_START_END, OTG_H_BLANK_END);
        Hbs = FGET(Hbs, OTG0_OTG_H_BLANK_START_END, OTG_H_BLANK_START);
        Vbe = FGET(Vbs, OTG0_OTG_V_BLANK_START_END, OTG_V_BLANK_END);
        Vbs = FGET(Vbs, OTG0_OTG_V_BLANK_START_END, OTG_V_BLANK_START);

        Display->Found = TRUE;
        Display->Pipe = Pipe;
        Display->Otg = Otg;
        Display->HActive = Hbs - Hbe;
        Display->VActive = Vbs - Vbe;
        Display->HTotal = FGET(RDCN(Adapter, regOTG0_OTG_H_TOTAL, OTG, Otg), OTG0_OTG_H_TOTAL, OTG_H_TOTAL) + 1;
        Display->VTotal = FGET(RDCN(Adapter, regOTG0_OTG_V_TOTAL, OTG, Otg), OTG0_OTG_V_TOTAL, OTG_V_TOTAL) + 1;
        Display->SurfaceMc =
            ((ULONGLONG)FGET(RDCN(Adapter, regHUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, HUBPREQ, Pipe),
                             HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, PRIMARY_SURFACE_ADDRESS_HIGH) << 32) |
            RDCN(Adapter, regHUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS, HUBPREQ, Pipe);
        Display->PitchPixels = FGET(RDCN(Adapter, regHUBPREQ0_DCSURF_SURFACE_PITCH, HUBPREQ, Pipe),
                                    HUBPREQ0_DCSURF_SURFACE_PITCH, PITCH) + 1;
        Display->Format = FGET(RDCN(Adapter, regHUBP0_DCSURF_SURFACE_CONFIG, HUBP, Pipe),
                               HUBP0_DCSURF_SURFACE_CONFIG, SURFACE_PIXEL_FORMAT);
        Display->SwMode = FGET(RDCN(Adapter, regHUBP0_DCSURF_TILING_CONFIG, HUBP, Pipe),
                               HUBP0_DCSURF_TILING_CONFIG, SW_MODE);
    }

    if (!Display->Found)
    {
        Rdna2Log("rdna2: no lit pipe: the firmware did not light a panel through DCN\n");
        return STATUS_NO_SUCH_DEVICE;
    }

    Rdna2DcnRegisterList(Adapter, Display->Pipe);
    for (i = 0; i < SavedCount; i++)
        Rdna2SavedValue[i] = Rdna2Read(Adapter, Rdna2SavedReg[i]);

    Display->ViewportDim = Rdna2SavedValue[SavedViewportDim];
    Display->Width = FGET(Display->ViewportDim, HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, PRI_VIEWPORT_WIDTH);
    Display->Height = FGET(Display->ViewportDim, HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, PRI_VIEWPORT_HEIGHT);
    Display->SclMode = Rdna2SavedValue[SavedSclMode];
    Display->MemPwrCtrl = RDCN(Adapter, regDSCL0_DSCL_MEM_PWR_CTRL, DSCL, Display->Pipe);

    for (i = 0; i < 3 && !Display->RefreshMilliHz; i++)
        Display->RefreshMilliHz = Rdna2DcnMeasureRefresh(Adapter);

    Rdna2Log("rdna2: pipe %lu on OTG %lu: %lux%lu active (%lux%lu total) at %lu.%03lu Hz, "
             "surface MC 0x%I64x pitch %lu px, format %lu, swizzle %lu, viewport %lux%lu, DSCL mode %lu, "
             "recout 0x%08lx, MPC 0x%08lx, LB 0x%08lx, taps 0x%08lx, mem pwr 0x%08lx\n",
             Display->Pipe, Display->Otg, Display->HActive, Display->VActive, Display->HTotal, Display->VTotal,
             Display->RefreshMilliHz / 1000, Display->RefreshMilliHz % 1000,
             Display->SurfaceMc, Display->PitchPixels, Display->Format, Display->SwMode,
             Display->Width, Display->Height, FGET(Display->SclMode, DSCL0_SCL_MODE, DSCL_MODE),
             Rdna2SavedValue[SavedRecoutSize], Rdna2SavedValue[SavedMpcSize],
             Rdna2SavedValue[SavedLbMemoryCtrl], Rdna2SavedValue[SavedTapControl], Display->MemPwrCtrl);

    if (Display->Width != Display->HActive || Display->Height != Display->VActive)
        Rdna2Log("rdna2: the firmware already scales %lux%lu onto the panel\n", Display->Width, Display->Height);

    Rdna2DcnBuildModes(Adapter);
    return STATUS_SUCCESS;
}

VOID
Rdna2DcnShutdown(
    _In_ PRDNA2_ADAPTER Adapter)
{
    UNREFERENCED_PARAMETER(Adapter);
}

BOOLEAN
Rdna2DcnIsScanOut(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONGLONG Mc)
{
    return Adapter->Display.Found && Adapter->Display.SurfaceMc == Mc;
}

/* MODE SET *******************************************************************/

static
NTSTATUS
Rdna2DcnLock(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ BOOLEAN Lock)
{
    ULONG Otg = Adapter->Display.Otg;
    ULONG Tmp;

    if (!Lock)
    {
        WDCN(Adapter, regOTG0_OTG_MASTER_UPDATE_LOCK, OTG, Otg, 0);
        return STATUS_SUCCESS;
    }

    /* optc3_lock */
    Tmp = RDCN(Adapter, regOTG0_OTG_GLOBAL_CONTROL2, OTG, Otg);
    WDCN(Adapter, regOTG0_OTG_GLOBAL_CONTROL2, OTG, Otg,
         FSET(Tmp, OTG0_OTG_GLOBAL_CONTROL2, OTG_MASTER_UPDATE_LOCK_SEL, Otg));
    WDCN(Adapter, regOTG0_OTG_MASTER_UPDATE_LOCK, OTG, Otg,
         FSET(0, OTG0_OTG_MASTER_UPDATE_LOCK, OTG_MASTER_UPDATE_LOCK, 1));

    if (!Rdna2WaitReg(Adapter, DCN_REG(Adapter, regOTG0_OTG_MASTER_UPDATE_LOCK, OTG, Otg),
                      OTG0_OTG_MASTER_UPDATE_LOCK__UPDATE_LOCK_STATUS_MASK,
                      OTG0_OTG_MASTER_UPDATE_LOCK__UPDATE_LOCK_STATUS_MASK, 100000))
    {
        WDCN(Adapter, regOTG0_OTG_MASTER_UPDATE_LOCK, OTG, Otg, 0);
        Rdna2Log("rdna2: OTG %lu master update lock never took\n", Otg);
        return STATUS_IO_TIMEOUT;
    }

    return STATUS_SUCCESS;
}

static
VOID
Rdna2DcnClearUnderflow(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_DISPLAY Display = &Adapter->Display;
    ULONG Tmp;

    Tmp = RDCN(Adapter, regHUBP0_DCHUBP_CNTL, HUBP, Display->Pipe);
    WDCN(Adapter, regHUBP0_DCHUBP_CNTL, HUBP, Display->Pipe, FSET(Tmp, HUBP0_DCHUBP_CNTL, HUBP_UNDERFLOW_CLEAR, 1));
    Tmp = RDCN(Adapter, regODM0_OPTC_INPUT_GLOBAL_CONTROL, ODM, Display->Otg);
    WDCN(Adapter, regODM0_OPTC_INPUT_GLOBAL_CONTROL, ODM, Display->Otg,
         FSET(Tmp, ODM0_OPTC_INPUT_GLOBAL_CONTROL, OPTC_UNDERFLOW_CLEAR, 1));
}

static
BOOLEAN
Rdna2DcnUnderflow(
    _In_ PRDNA2_ADAPTER Adapter)
{
    PRDNA2_DISPLAY Display = &Adapter->Display;
    ULONG Hubp = RDCN(Adapter, regHUBP0_DCHUBP_CNTL, HUBP, Display->Pipe);
    ULONG Optc = RDCN(Adapter, regODM0_OPTC_INPUT_GLOBAL_CONTROL, ODM, Display->Otg);

    if (FGET(Hubp, HUBP0_DCHUBP_CNTL, HUBP_UNDERFLOW_STATUS) ||
        FGET(Optc, ODM0_OPTC_INPUT_GLOBAL_CONTROL, OPTC_UNDERFLOW_OCCURRED_STATUS))
    {
        Rdna2Log("rdna2: underflow: DCHUBP_CNTL 0x%08lx, OPTC_INPUT_GLOBAL_CONTROL 0x%08lx\n", Hubp, Optc);
        return TRUE;
    }
    return FALSE;
}

static
VOID
Rdna2DcnWaitFrames(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Frames)
{
    ULONG Start = Rdna2DcnFrameCount(Adapter), i;

    for (i = 0; i < 200; i++)
    {
        if (((Rdna2DcnFrameCount(Adapter) - Start) & 0xFFFFFF) >= Frames)
            return;
        Rdna2SleepMs(2);
    }
}

/* u3.19 of Num / Den, the way dc_fixpt_u3d19 truncates */
static
ULONG
Rdna2Fixed19(
    _In_ ULONG Num,
    _In_ ULONG Den)
{
    return (ULONG)(((ULONGLONG)Num << 19) / Den);
}

/* dpp1_dscl_find_lb_memory_config for 2 taps, 10 bpc in the line buffer */
static
ULONG
Rdna2DcnLbConfig(
    _In_ ULONG LineWidth)
{
    ULONG Line = (LineWidth * 10 + 71) / 72;

    if (816 / Line >= 2)
        return RDNA2_LB_MEMORY_CONFIG_1;
    if (1088 / Line >= 2)
        return RDNA2_LB_MEMORY_CONFIG_2;
    return RDNA2_LB_MEMORY_CONFIG_0;
}

static
VOID
Rdna2DcnRestoreNative(
    _In_ PRDNA2_ADAPTER Adapter)
{
    ULONG i;

    if (NT_SUCCESS(Rdna2DcnLock(Adapter, TRUE)))
    {
        for (i = 0; i < SavedCount; i++)
            Rdna2Write(Adapter, Rdna2SavedReg[i], Rdna2SavedValue[i]);
        Rdna2DcnLock(Adapter, FALSE);
    }
    else
    {
        for (i = 0; i < SavedCount; i++)
            Rdna2Write(Adapter, Rdna2SavedReg[i], Rdna2SavedValue[i]);
    }

    Rdna2DcnWaitFrames(Adapter, 2);
    Adapter->Display.Width = FGET(Rdna2SavedValue[SavedViewportDim], HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, PRI_VIEWPORT_WIDTH);
    Adapter->Display.Height = FGET(Rdna2SavedValue[SavedViewportDim], HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, PRI_VIEWPORT_HEIGHT);
}

static
NTSTATUS
Rdna2DcnProgramScaled(
    _In_ PRDNA2_ADAPTER Adapter,
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    PRDNA2_DISPLAY Display = &Adapter->Display;
    ULONG P = Display->Pipe;
    ULONG Nw = Display->HActive, Nh = Display->VActive;
    ULONG Rw, Rh, Rx, Ry, HRatio, VRatio, HInit, VInit, VBot, Tmp;
    NTSTATUS Status;

    /* Keep the aspect: the larger scale that fits both ways */
    if ((ULONGLONG)Nw * Height <= (ULONGLONG)Nh * Width)
    {
        Rw = Nw;
        Rh = (ULONG)(((ULONGLONG)Height * Nw + Width / 2) / Width);
    }
    else
    {
        Rh = Nh;
        Rw = (ULONG)(((ULONGLONG)Width * Nh + Height / 2) / Height);
    }
    Rw = min(Rw & ~1UL, Nw);
    Rh = min(Rh & ~1UL, Nh);
    Rx = (Nw - Rw) / 2;
    Ry = (Nh - Rh) / 2;

    HRatio = Rdna2Fixed19(Width, Rw);
    VRatio = Rdna2Fixed19(Height, Rh);
    /* inits = (ratio + taps + 1) / 2 */
    HInit = (HRatio + (3 << 19)) / 2;
    VInit = (VRatio + (3 << 19)) / 2;
    VBot = VInit + VRatio;

    Rdna2Log("rdna2: mode %lux%lu: recout %lux%lu at %lu,%lu, ratio h 0x%lx v 0x%lx\n",
             Width, Height, Rw, Rh, Rx, Ry, HRatio, VRatio);

    /* The scaler RAM must be powered */
    Tmp = RDCN(Adapter, regDSCL0_DSCL_MEM_PWR_CTRL, DSCL, P);
    if (FGET(Tmp, DSCL0_DSCL_MEM_PWR_CTRL, LUT_MEM_PWR_FORCE))
    {
        WDCN(Adapter, regDSCL0_DSCL_MEM_PWR_CTRL, DSCL, P, FSET(Tmp, DSCL0_DSCL_MEM_PWR_CTRL, LUT_MEM_PWR_FORCE, 0));
        Rdna2WaitReg(Adapter, DCN_REG(Adapter, regDSCL0_DSCL_MEM_PWR_STATUS, DSCL, P),
                     DSCL0_DSCL_MEM_PWR_STATUS__LUT_MEM_PWR_STATE_MASK, 0, 5000);
    }

    Status = Rdna2DcnLock(Adapter, TRUE);
    if (!NT_SUCCESS(Status))
        return Status;

    WDCN(Adapter, regHUBP0_DCSURF_PRI_VIEWPORT_START, HUBP, P, 0);
    WDCN(Adapter, regHUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, HUBP, P,
         FSET(FSET(0, HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, PRI_VIEWPORT_WIDTH, Width),
              HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, PRI_VIEWPORT_HEIGHT, Height));

    WDCN(Adapter, regDSCL0_DSCL_AUTOCAL, DSCL, P, 0);
    WDCN(Adapter, regDSCL0_DSCL_CONTROL, DSCL, P,
         FSET(RDCN(Adapter, regDSCL0_DSCL_CONTROL, DSCL, P), DSCL0_DSCL_CONTROL, SCL_BOUNDARY_MODE, 0));
    WDCN(Adapter, regDSCL0_RECOUT_START, DSCL, P,
         FSET(FSET(0, DSCL0_RECOUT_START, RECOUT_START_X, Rx), DSCL0_RECOUT_START, RECOUT_START_Y, Ry));
    WDCN(Adapter, regDSCL0_RECOUT_SIZE, DSCL, P,
         FSET(FSET(0, DSCL0_RECOUT_SIZE, RECOUT_WIDTH, Rw), DSCL0_RECOUT_SIZE, RECOUT_HEIGHT, Rh));
    WDCN(Adapter, regDSCL0_MPC_SIZE, DSCL, P,
         FSET(FSET(0, DSCL0_MPC_SIZE, MPC_WIDTH, Nw), DSCL0_MPC_SIZE, MPC_HEIGHT, Nh));

    WDCN(Adapter, regDSCL0_SCL_MODE, DSCL, P,
         FSET(RDCN(Adapter, regDSCL0_SCL_MODE, DSCL, P), DSCL0_SCL_MODE, DSCL_MODE, RDNA2_DSCL_MODE_RGB));

    Tmp = RDCN(Adapter, regDSCL0_LB_MEMORY_CTRL, DSCL, P);
    Tmp = FSET(Tmp, DSCL0_LB_MEMORY_CTRL, MEMORY_CONFIG, Rdna2DcnLbConfig(min(Width, Rw)));
    Tmp = FSET(Tmp, DSCL0_LB_MEMORY_CTRL, LB_MAX_PARTITIONS, RDNA2_LB_MAX_PARTITIONS);
    WDCN(Adapter, regDSCL0_LB_MEMORY_CTRL, DSCL, P, Tmp);

    /* Ratios in 3.24 with the low 5 bits zero, inits 0.24 + integer part */
    WDCN(Adapter, regDSCL0_SCL_HORZ_FILTER_SCALE_RATIO, DSCL, P, HRatio << 5);
    WDCN(Adapter, regDSCL0_SCL_HORZ_FILTER_SCALE_RATIO_C, DSCL, P, HRatio << 5);
    WDCN(Adapter, regDSCL0_SCL_VERT_FILTER_SCALE_RATIO, DSCL, P, VRatio << 5);
    WDCN(Adapter, regDSCL0_SCL_VERT_FILTER_SCALE_RATIO_C, DSCL, P, VRatio << 5);

    Tmp = FSET(FSET(0, DSCL0_SCL_HORZ_FILTER_INIT, SCL_H_INIT_FRAC, (HInit & 0x7FFFF) << 5),
               DSCL0_SCL_HORZ_FILTER_INIT, SCL_H_INIT_INT, HInit >> 19);
    WDCN(Adapter, regDSCL0_SCL_HORZ_FILTER_INIT, DSCL, P, Tmp);
    WDCN(Adapter, regDSCL0_SCL_HORZ_FILTER_INIT_C, DSCL, P, Tmp);

    Tmp = FSET(FSET(0, DSCL0_SCL_VERT_FILTER_INIT, SCL_V_INIT_FRAC, (VInit & 0x7FFFF) << 5),
               DSCL0_SCL_VERT_FILTER_INIT, SCL_V_INIT_INT, VInit >> 19);
    WDCN(Adapter, regDSCL0_SCL_VERT_FILTER_INIT, DSCL, P, Tmp);
    WDCN(Adapter, regDSCL0_SCL_VERT_FILTER_INIT_C, DSCL, P, Tmp);

    Tmp = FSET(FSET(0, DSCL0_SCL_VERT_FILTER_INIT_BOT, SCL_V_INIT_FRAC_BOT, (VBot & 0x7FFFF) << 5),
               DSCL0_SCL_VERT_FILTER_INIT_BOT, SCL_V_INIT_INT_BOT, VBot >> 19);
    WDCN(Adapter, regDSCL0_SCL_VERT_FILTER_INIT_BOT, DSCL, P, Tmp);
    WDCN(Adapter, regDSCL0_SCL_VERT_FILTER_INIT_BOT_C, DSCL, P, Tmp);

    /* 2 taps both ways, luma and chroma alike */
    Tmp = 0;
    Tmp = FSET(Tmp, DSCL0_SCL_TAP_CONTROL, SCL_V_NUM_TAPS, 1);
    Tmp = FSET(Tmp, DSCL0_SCL_TAP_CONTROL, SCL_H_NUM_TAPS, 1);
    Tmp = FSET(Tmp, DSCL0_SCL_TAP_CONTROL, SCL_V_NUM_TAPS_C, 1);
    Tmp = FSET(Tmp, DSCL0_SCL_TAP_CONTROL, SCL_H_NUM_TAPS_C, 1);
    WDCN(Adapter, regDSCL0_SCL_TAP_CONTROL, DSCL, P, Tmp);

    Tmp = 0;
    Tmp = FSET(Tmp, DSCL0_DSCL_2TAP_CONTROL, SCL_H_2TAP_HARDCODE_COEF_EN, 1);
    Tmp = FSET(Tmp, DSCL0_DSCL_2TAP_CONTROL, SCL_V_2TAP_HARDCODE_COEF_EN, 1);
    WDCN(Adapter, regDSCL0_DSCL_2TAP_CONTROL, DSCL, P, Tmp);

    Rdna2DcnLock(Adapter, FALSE);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
Rdna2QueryModes(
    _In_ PVOID Context,
    _Out_writes_(RXGK_MODE_MAX) PRXGK_MODE Modes,
    _Out_ PULONG Count)
{
    PRDNA2_ADAPTER Adapter = Context;
    PRDNA2_DISPLAY Display = &Adapter->Display;

    PAGED_CODE();

    *Count = 0;
    if (!Display->Found || !Adapter->HardwareUp)
        return STATUS_DEVICE_NOT_READY;

    ExAcquireFastMutex(&Display->Lock);
    RtlCopyMemory(Modes, Display->Modes, Display->ModeCount * sizeof(RXGK_MODE));
    *Count = Display->ModeCount;
    ExReleaseFastMutex(&Display->Lock);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
Rdna2SetMode(
    _In_ PVOID Context,
    _In_ ULONG Width,
    _In_ ULONG Height)
{
    PRDNA2_ADAPTER Adapter = Context;
    PRDNA2_DISPLAY Display = &Adapter->Display;
    NTSTATUS Status = STATUS_NOT_SUPPORTED;
    ULONG i;

    PAGED_CODE();

    if (!Display->Found || !Adapter->HardwareUp)
        return STATUS_DEVICE_NOT_READY;

    ExAcquireFastMutex(&Display->Lock);

    for (i = 0; i < Display->ModeCount; i++)
    {
        if (Display->Modes[i].Width == Width && Display->Modes[i].Height == Height)
            break;
    }
    if (i == Display->ModeCount)
        goto Exit;

    if (Width == Display->Width && Height == Display->Height)
    {
        Status = STATUS_SUCCESS;
        goto Exit;
    }

    if (Display->Modes[i].Flags & RXGK_MODE_NATIVE)
    {
        Rdna2DcnRestoreNative(Adapter);
        Rdna2Log("rdna2: back to the native %lux%lu\n", Width, Height);
        Status = STATUS_SUCCESS;
        goto Exit;
    }

    if (!Rdna2StageAllowed(Rdna2StageModeSet))
        goto Exit;

    Rdna2StageEnter(Rdna2StageModeSet);
    Rdna2DcnClearUnderflow(Adapter);

    /* From the native state every time: one known starting point */
    if (Display->Width != Display->HActive || Display->Height != Display->VActive)
        Rdna2DcnRestoreNative(Adapter);

    Status = Rdna2DcnProgramScaled(Adapter, Width, Height);
    if (NT_SUCCESS(Status))
    {
        Rdna2DcnWaitFrames(Adapter, RDNA2_SETTLE_FRAMES);
        if (Rdna2DcnUnderflow(Adapter))
        {
            Rdna2DcnRestoreNative(Adapter);
            Rdna2DcnClearUnderflow(Adapter);
            Status = STATUS_UNSUCCESSFUL;
        }
        else
        {
            Display->Width = Width;
            Display->Height = Height;
        }
    }
    else
    {
        Rdna2DcnRestoreNative(Adapter);
    }

    Rdna2StageLeave(Rdna2StageModeSet);
    Rdna2Log("rdna2: mode %lux%lu %s (0x%lx)\n", Width, Height, NT_SUCCESS(Status) ? "set" : "refused", Status);

Exit:
    ExReleaseFastMutex(&Display->Lock);
    return Status;
}

/* MODE DEVICE ****************************************************************/

NTSTATUS
Rdna2ModeDeviceCreate(
    _In_ PRDNA2_ADAPTER Adapter)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(RXGK_MODE_DEVICE_NAME);
    PRDNA2_MODE_EXTENSION Ext;
    PDEVICE_OBJECT Device;
    NTSTATUS Status;

    PAGED_CODE();

    if (Rdna2ModeDeviceObject)
        return STATUS_OBJECT_NAME_COLLISION;

    Status = IoCreateDevice(Adapter->Self->DriverObject, sizeof(RDNA2_MODE_EXTENSION), &Name,
                            FILE_DEVICE_VIDEO, FILE_DEVICE_SECURE_OPEN, FALSE, &Device);
    if (!NT_SUCCESS(Status))
        return Status;

    Ext = Device->DeviceExtension;
    Ext->Magic = RDNA2_MODE_MAGIC;
    Ext->Adapter = Adapter;
    Device->Flags &= ~DO_DEVICE_INITIALIZING;

    Adapter->ModeDevice = Device;
    Rdna2ModeDeviceObject = Device;
    return STATUS_SUCCESS;
}

VOID
Rdna2ModeDeviceDelete(
    _In_ PRDNA2_ADAPTER Adapter)
{
    if (!Adapter->ModeDevice)
        return;

    /* The miniport may hold the interface: native mode, then the device stays without an adapter */
    if (Adapter->Display.Found && Adapter->HardwareUp &&
        (Adapter->Display.Width != Adapter->Display.HActive || Adapter->Display.Height != Adapter->Display.VActive))
    {
        Rdna2DcnRestoreNative(Adapter);
    }

    ((PRDNA2_MODE_EXTENSION)Adapter->ModeDevice->DeviceExtension)->Adapter = NULL;
    IoDeleteDevice(Adapter->ModeDevice);
    Adapter->ModeDevice = NULL;
    Rdna2ModeDeviceObject = NULL;
}

BOOLEAN
Rdna2IsModeDevice(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    return DeviceObject && DeviceObject == Rdna2ModeDeviceObject;
}

NTSTATUS
Rdna2ModeDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PRDNA2_MODE_EXTENSION Ext = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_INVALID_DEVICE_REQUEST;

    switch (Stack->MajorFunction)
    {
        case IRP_MJ_CREATE:
        case IRP_MJ_CLOSE:
        case IRP_MJ_CLEANUP:
            Status = STATUS_SUCCESS;
            break;

        case IRP_MJ_INTERNAL_DEVICE_CONTROL:
            if (Stack->Parameters.DeviceIoControl.IoControlCode == IOCTL_RXGK_QUERY_MODE_INTERFACE &&
                Irp->RequestorMode == KernelMode)
            {
                PRXGK_MODE_INTERFACE Interface = Stack->Parameters.DeviceIoControl.Type3InputBuffer;
                PRDNA2_ADAPTER Adapter = Ext->Adapter;

                if (!Interface || Stack->Parameters.DeviceIoControl.InputBufferLength < sizeof(*Interface) ||
                    Interface->Size != sizeof(*Interface) || Interface->Version != RXGK_MODE_INTERFACE_VERSION)
                {
                    Status = STATUS_REVISION_MISMATCH;
                }
                else if (!Adapter || !Adapter->Display.Found ||
                         Adapter->Display.SurfaceMc < Adapter->FbStart || Adapter->Display.SurfaceMc > Adapter->FbEnd)
                {
                    /* A scan out outside the carve-out is nothing gopdevice could know as its own */
                    Status = STATUS_DEVICE_NOT_READY;
                }
                else
                {
                    ULONGLONG Offset = Adapter->Display.SurfaceMc - Adapter->FbStart;

                    Interface->Context = Adapter;
                    Interface->FrameBuffer = Offset < Adapter->VramBarSize ?
                        (ULONGLONG)Adapter->VramBar.QuadPart + Offset : 0;
                    Interface->FrameBufferAlt = Adapter->FbPhys ? Rdna2VramPhys(Adapter, Offset) : 0;
                    Interface->Pitch = Adapter->Display.PitchPixels * 4;
                    Interface->QueryModes = Rdna2QueryModes;
                    Interface->SetMode = Rdna2SetMode;
                    Status = STATUS_SUCCESS;
                }
            }
            break;

        default:
            break;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}
