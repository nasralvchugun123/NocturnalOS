/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ELAN1203 / precision touchpad driver: multitouch to wheel mouse
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hidi2c.h"

#define NDEBUG
#include <debug.h>

#define PAGE_GENERIC        0x01
#define PAGE_BUTTON         0x09
#define PAGE_DIGITIZER      0x0D

#define DIG_TOUCHPAD        0x05
#define DIG_FINGER          0x22
#define DIG_TIP_SWITCH      0x42
#define DIG_CONFIDENCE      0x47
#define DIG_CONTACT_ID      0x51
#define DIG_INPUT_MODE      0x52
#define DIG_CONTACT_COUNT   0x54
#define DIG_SURFACE_SWITCH  0x57
#define DIG_BUTTON_SWITCH   0x58

#define INPUT_MODE_PTP      3

#define TAP_TIME            (180 * 10000)   /* 100 ns units */

#define TP_ABS(v)   ((v) < 0 ? -(v) : (v))

#define BTN_LEFT    1
#define BTN_RIGHT   2
#define BTN_MIDDLE  4

/* buttons, X, Y, wheel; no report id */
const UCHAR TpMouseReportDescriptor[] =
{
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01,
    0x95, 0x03, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x05, 0x81, 0x03,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
    0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
    0xC0, 0xC0
};
const ULONG TpMouseReportDescriptorLength = sizeof(TpMouseReportDescriptor);

static
PRDESC_FIELD
TpFindNear(PRDESC_INFO Info, UCHAR Id, USHORT Page, USHORT Usage, USHORT Collection)
{
    ULONG i;

    for (i = 0; i < Info->FieldCount; i++)
    {
        PRDESC_FIELD F = &Info->Fields[i];

        if (F->Kind != RDESC_INPUT || F->ReportId != Id || F->UsagePage != Page || F->Usage != Usage)
            continue;
        /* X/Y sometimes sit in a physical collection inside the finger */
        if (F->Collection == Collection || Info->CollectionParent[F->Collection] == Collection)
            return F;
    }
    return NULL;
}

/* read-modify-write one feature report so the other fields keep their values */
static
VOID
TpSetFeature(PHIDI2C_DEVICE Dev, PRDESC_FIELD Field, LONG Value)
{
    UCHAR Buffer[64];
    ULONG Bytes, Got = 0;
    UCHAR Id = Field->ReportId;
    ULONG Offset = Dev->Rdesc.UsesReportIds ? 1 : 0;
    NTSTATUS Status;

    Bytes = (Dev->Rdesc.ReportBits[RDESC_FEATURE][Id] + 7) / 8 + Offset;
    if (Bytes > sizeof(Buffer))
        return;

    RtlZeroMemory(Buffer, sizeof(Buffer));
    Buffer[0] = Id;

    Status = HidI2cGetReport(Dev, I2C_HID_REPORT_FEATURE, Id, Buffer, Bytes, &Got);
    if (!NT_SUCCESS(Status) || Got < Bytes || (Offset && Buffer[0] != Id))
    {
        RtlZeroMemory(Buffer, sizeof(Buffer));
        Buffer[0] = Id;
    }

    RdescSet(Field, Buffer + Offset, Bytes - Offset, Value);

    Status = HidI2cSetReport(Dev, I2C_HID_REPORT_FEATURE, Id, Buffer, Bytes);
    DPRINT1("hidi2c: feature %02x usage %02x = %ld (%lx)\n", Id, Field->Usage, Value, Status);
}

BOOLEAN
TpInitialize(_In_ PHIDI2C_DEVICE Dev)
{
    PRDESC_INFO Info = &Dev->Rdesc;
    PTOUCHPAD Tp = &Dev->Tp;
    PRDESC_FIELD Field;
    ULONG i;

    RtlZeroMemory(Tp, sizeof(*Tp));

    Field = RdescFind(Info, RDESC_INPUT, PAGE_DIGITIZER, DIG_CONTACT_COUNT, 0);
    if (!Field || !RdescInCollection(Info, Field, PAGE_DIGITIZER, DIG_TOUCHPAD))
        return FALSE;

    Tp->ContactCount = Field;
    Tp->InputReportId = Field->ReportId;

    for (i = 0; i < Info->FieldCount && Tp->FingerSlots < TP_MAX_CONTACTS; i++)
    {
        PRDESC_FIELD F = &Info->Fields[i];
        TP_FIELDS *Slot;

        if (F->Kind != RDESC_INPUT || F->ReportId != Tp->InputReportId ||
            F->UsagePage != PAGE_DIGITIZER || F->Usage != DIG_TIP_SWITCH ||
            !RdescInCollection(Info, F, PAGE_DIGITIZER, DIG_FINGER))
            continue;

        Slot = &Tp->Finger[Tp->FingerSlots];
        Slot->Tip = F;
        Slot->Confidence = TpFindNear(Info, Tp->InputReportId, PAGE_DIGITIZER, DIG_CONFIDENCE, F->Collection);
        Slot->Id = TpFindNear(Info, Tp->InputReportId, PAGE_DIGITIZER, DIG_CONTACT_ID, F->Collection);
        Slot->X = TpFindNear(Info, Tp->InputReportId, PAGE_GENERIC, 0x30, F->Collection);
        Slot->Y = TpFindNear(Info, Tp->InputReportId, PAGE_GENERIC, 0x31, F->Collection);

        if (Slot->X && Slot->Y)
            Tp->FingerSlots++;
    }

    if (!Tp->FingerSlots)
        return FALSE;

    Tp->Button = NULL;
    for (i = 0; i < Info->FieldCount; i++)
    {
        PRDESC_FIELD F = &Info->Fields[i];

        if (F->Kind == RDESC_INPUT && F->ReportId == Tp->InputReportId &&
            F->UsagePage == PAGE_BUTTON && F->Usage == 1)
        {
            Tp->Button = F;
            break;
        }
    }

    Tp->MaxX = max(Tp->Finger[0].X->LogicalMax, 1);
    Tp->MaxY = max(Tp->Finger[0].Y->LogicalMax, 1);

    /* switch from mouse emulation to raw contacts, then make sure both are reported */
    Field = RdescFind(Info, RDESC_FEATURE, PAGE_DIGITIZER, DIG_INPUT_MODE, 0);
    if (!Field)
    {
        DPRINT1("hidi2c: touchpad has no input mode feature\n");
        return FALSE;
    }
    TpSetFeature(Dev, Field, INPUT_MODE_PTP);

    Field = RdescFind(Info, RDESC_FEATURE, PAGE_DIGITIZER, DIG_SURFACE_SWITCH, 0);
    if (Field)
        TpSetFeature(Dev, Field, 1);
    Field = RdescFind(Info, RDESC_FEATURE, PAGE_DIGITIZER, DIG_BUTTON_SWITCH, 0);
    if (Field)
        TpSetFeature(Dev, Field, 1);

    DPRINT1("hidi2c: precision touchpad, report %02x, %lu contacts/report, %ldx%ld%s\n",
            Tp->InputReportId, Tp->FingerSlots, Tp->MaxX, Tp->MaxY, Tp->Button ? ", clickpad" : "");

    Tp->Active = TRUE;
    return TRUE;
}

static
VOID
TpEmit(PHIDI2C_DEVICE Dev, UCHAR Buttons, LONG Dx, LONG Dy, LONG Wheel)
{
    /* split big moves, the report is 8 bit signed */
    do
    {
        UCHAR Report[4];
        LONG X = max(-127, min(127, Dx));
        LONG Y = max(-127, min(127, Dy));
        LONG W = max(-127, min(127, Wheel));

        Report[0] = Buttons;
        Report[1] = (UCHAR)(CHAR)X;
        Report[2] = (UCHAR)(CHAR)Y;
        Report[3] = (UCHAR)(CHAR)W;
        HidI2cQueueReport(Dev, Report, sizeof(Report));

        Dx -= X;
        Dy -= Y;
        Wheel -= W;
    } while (Dx || Dy || Wheel);
}

/* counts per touchpad unit: the whole width is about 1600 mouse counts */
static
LONG
TpScale(PTOUCHPAD Tp, LONG Delta, LONG Max, PLONG Rem)
{
    LONG Gain = (Delta > 8 || Delta < -8) ? 3 : 2;  /* a little acceleration */
    LONG Value = Delta * 800 * Gain + *Rem;
    LONG Out = Value / Max;

    UNREFERENCED_PARAMETER(Tp);
    *Rem = Value - Out * Max;
    return Out;
}

static
TP_CONTACT *
TpFindLast(PTOUCHPAD Tp, UCHAR Id)
{
    ULONG i;

    for (i = 0; i < Tp->LastCount; i++)
    {
        if (Tp->Last[i].Id == Id)
            return &Tp->Last[i];
    }
    return NULL;
}

static
VOID
TpProcessFrame(PHIDI2C_DEVICE Dev, TP_CONTACT *Cur, ULONG Count, BOOLEAN Button)
{
    PTOUCHPAD Tp = &Dev->Tp;
    LONGLONG Now = KeQueryInterruptTime();
    LONG Dx = 0, Dy = 0, Wheel = 0;
    UCHAR Buttons = Tp->Buttons;
    ULONG i;

    if (!Tp->LastCount && Count)
    {
        Tp->TouchStart = Now;
        Tp->Travel = 0;
        Tp->MaxFingers = 0;
        Tp->RemX = Tp->RemY = Tp->RemWheel = 0;
    }
    Tp->MaxFingers = max(Tp->MaxFingers, Count);

    if (Count == 1 && Tp->LastCount == 1 && Tp->Last[0].Id == Cur[0].Id)
    {
        LONG Mx = Cur[0].X - Tp->Last[0].X;
        LONG My = Cur[0].Y - Tp->Last[0].Y;

        Tp->Travel += TP_ABS(Mx) + TP_ABS(My);
        Dx = TpScale(Tp, Mx, Tp->MaxX, &Tp->RemX);
        Dy = TpScale(Tp, My, Tp->MaxX, &Tp->RemY);  /* same units per mm on both axes */
    }
    else if (Count == 2 && Tp->LastCount == 2)
    {
        TP_CONTACT *A = TpFindLast(Tp, Cur[0].Id);
        TP_CONTACT *B = TpFindLast(Tp, Cur[1].Id);

        if (A && B)
        {
            LONG My = ((Cur[0].Y - A->Y) + (Cur[1].Y - B->Y)) / 2;
            LONG Step = max(Tp->MaxY / 40, 1);

            Tp->Travel += TP_ABS(My) + TP_ABS(((Cur[0].X - A->X) + (Cur[1].X - B->X)) / 2);

            /* natural scrolling: content follows the fingers */
            Tp->RemWheel += My;
            Wheel = Tp->RemWheel / Step;
            Tp->RemWheel -= Wheel * Step;
        }
    }

    /* the pad itself is a button: two fingers on it while pressing is a right click */
    if (Button && !Tp->LastButton)
        Buttons = (Count >= 2 || Tp->MaxFingers >= 2) ? BTN_RIGHT : BTN_LEFT;
    else if (!Button && Tp->LastButton)
        Buttons = 0;

    if (Dx || Dy || Wheel || Buttons != Tp->Buttons)
    {
        Tp->Buttons = Buttons;
        TpEmit(Dev, Buttons, Dx, Dy, Wheel);
    }

    /* everything lifted: a short touch that barely moved is a tap */
    if (!Count && Tp->LastCount && !Button && !Tp->LastButton && !Tp->Buttons &&
        Now - Tp->TouchStart < TAP_TIME && Tp->Travel < Tp->MaxX / 40)
    {
        UCHAR Click = (Tp->MaxFingers >= 3) ? BTN_MIDDLE : (Tp->MaxFingers == 2) ? BTN_RIGHT : BTN_LEFT;

        TpEmit(Dev, Click, 0, 0, 0);
        TpEmit(Dev, 0, 0, 0, 0);
    }

    for (i = 0; i < Count; i++)
        Tp->Last[i] = Cur[i];
    Tp->LastCount = Count;
    Tp->LastButton = Button;
}

VOID
TpProcessReport(
    _In_ PHIDI2C_DEVICE Dev,
    _In_reads_bytes_(Length) const UCHAR *Report,
    _In_ ULONG Length)
{
    PTOUCHPAD Tp = &Dev->Tp;
    ULONG Offset = Dev->Rdesc.UsesReportIds ? 1 : 0;
    const UCHAR *Data = Report + Offset;
    ULONG DataLength;
    LONG Count;
    ULONG s;

    if (Length <= Offset || (Offset && Report[0] != Tp->InputReportId))
        return;
    DataLength = Length - Offset;

    Count = RdescGet(Tp->ContactCount, Data, DataLength);

    /* hybrid mode: the first report carries the total, the rest carry 0 */
    if (Count > 0)
    {
        Tp->FrameExpected = min((ULONG)Count, TP_MAX_CONTACTS);
        Tp->FrameHave = 0;
        Tp->FrameButton = FALSE;
    }
    else if (!Tp->FrameExpected)
    {
        TpProcessFrame(Dev, Tp->Frame, 0, Tp->Button ? (RdescGet(Tp->Button, Data, DataLength) != 0) : FALSE);
        return;
    }

    if (Tp->Button && RdescGet(Tp->Button, Data, DataLength))
        Tp->FrameButton = TRUE;

    for (s = 0; s < Tp->FingerSlots && Tp->FrameHave < Tp->FrameExpected; s++)
    {
        TP_FIELDS *F = &Tp->Finger[s];
        TP_CONTACT *C = &Tp->Frame[Tp->FrameHave++];

        C->Down = RdescGet(F->Tip, Data, DataLength) != 0;
        if (F->Confidence && !RdescGet(F->Confidence, Data, DataLength))
            C->Down = FALSE;    /* palm */
        C->Id = F->Id ? (UCHAR)RdescGet(F->Id, Data, DataLength) : (UCHAR)s;
        C->X = RdescGet(F->X, Data, DataLength);
        C->Y = RdescGet(F->Y, Data, DataLength);
    }

    if (Tp->FrameHave >= Tp->FrameExpected)
    {
        TP_CONTACT Down[TP_MAX_CONTACTS];
        ULONG n = 0, i;

        for (i = 0; i < Tp->FrameHave; i++)
        {
            if (Tp->Frame[i].Down)
                Down[n++] = Tp->Frame[i];
        }

        Tp->FrameExpected = 0;
        TpProcessFrame(Dev, Down, n, Tp->FrameButton);
    }
}
