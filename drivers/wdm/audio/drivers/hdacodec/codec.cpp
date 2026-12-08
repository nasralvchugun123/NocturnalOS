/*
 * PROJECT:     NocturnalOS HD Audio codec driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Codec graph parsing, output routing and jack sensing
 * FILE:        drivers/wdm/audio/drivers/hdacodec/codec.cpp
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hdacodec.h"

#include <debug.h>

static VOID
HdaSleep(ULONG Ms)
{
    LARGE_INTEGER Due;

    Due.QuadPart = -(LONGLONG)Ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Due);
}

CHdaCodec::~CHdaCodec()
{
    if (m_JackThread)
    {
        KeSetEvent(&m_StopJack, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(m_JackThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(m_JackThread);
    }

    if (m_HaveBus && m_Bus.InterfaceDereference)
        m_Bus.InterfaceDereference(m_Bus.Context);
}

STDMETHODIMP_(NTSTATUS)
CHdaCodec::NonDelegatingQueryInterface(REFIID Iid, PVOID *Object)
{
    if (IsEqualGUIDAligned(Iid, IID_IUnknown))
        *Object = PVOID(PUNKNOWN(PADAPTERPOWERMANAGEMENT(this)));
    else if (IsEqualGUIDAligned(Iid, IID_IAdapterPowerManagement))
        *Object = PVOID(PADAPTERPOWERMANAGEMENT(this));
    else if (IsEqualGUIDAligned(Iid, IID_IHdaCodec))
        *Object = PVOID(this);
    else
    {
        *Object = NULL;
        return STATUS_INVALID_PARAMETER;
    }

    AddRef();
    return STATUS_SUCCESS;
}

NTSTATUS
CHdaCodec::QueryBus(PDEVICE_OBJECT Pdo)
{
    KEVENT Event;
    IO_STATUS_BLOCK Iosb;
    PIO_STACK_LOCATION Stack;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Pdo, NULL, 0, NULL, &Event, &Iosb);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MinorFunction = IRP_MN_QUERY_INTERFACE;
    Stack->Parameters.QueryInterface.InterfaceType = &GUID_HDAUDIO_BUS_INTERFACE;
    Stack->Parameters.QueryInterface.Size = sizeof(m_Bus);
    Stack->Parameters.QueryInterface.Version = 0x0100;
    Stack->Parameters.QueryInterface.Interface = (PINTERFACE)&m_Bus;
    Stack->Parameters.QueryInterface.InterfaceSpecificData = NULL;

    Status = IoCallDriver(Pdo, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Iosb.Status;
    }
    return Status;
}

static ULONG
HdaTransfer(PHDAUDIO_BUS_INTERFACE Bus, ULONG Command)
{
    HDAUDIO_CODEC_TRANSFER T;
    LARGE_INTEGER Start, End;
    NTSTATUS Status;

    RtlZeroMemory(&T, sizeof(T));
    T.Output.Command = Command;
    KeQuerySystemTime(&Start);
    Status = Bus->TransferCodecVerbs(Bus->Context, 1, &T, NULL, NULL);
    KeQuerySystemTime(&End);
    if (!NT_SUCCESS(Status) || !T.Input.IsValid || End.QuadPart - Start.QuadPart > 500000)
        HDA_TRACE("verb %08lx: %lx valid %u, %I64d ms\n", Command, Status, T.Input.IsValid,
                  (End.QuadPart - Start.QuadPart) / 10000);
    if (!NT_SUCCESS(Status) || !T.Input.IsValid)
        return 0;
    return T.Input.Response;
}

ULONG
CHdaCodec::Verb(UCHAR Nid, ULONG V, UCHAR Payload)
{
    return HdaTransfer(&m_Bus, ((ULONG)m_Cad << 28) | ((ULONG)Nid << 20) | (V << 8) | Payload);
}

ULONG
CHdaCodec::Verb4(UCHAR Nid, ULONG V, USHORT Payload)
{
    return HdaTransfer(&m_Bus, ((ULONG)m_Cad << 28) | ((ULONG)Nid << 20) | (V << 16) | Payload);
}

ULONG
CHdaCodec::AmpCaps(UCHAR Nid, BOOLEAN Out)
{
    PHDA_WIDGET W = &m_W[Nid];

    if (W->Caps & HDA_WCAP_AMP_OVRD)
        return Out ? W->AmpOutCaps : W->AmpInCaps;
    return Out ? m_AfgAmpOut : m_AfgAmpIn;
}

VOID
CHdaCodec::SetAmp(UCHAR Nid, BOOLEAN Out, UCHAR Index, BOOLEAN Mute, UCHAR Gain)
{
    USHORT P = (Out ? 0x8000 : 0x4000) | 0x3000 | ((Index & 0xF) << 8);

    if (Mute)
        P |= 0x80;
    P |= Gain & 0x7F;
    Verb4(Nid, HDA_SET_AMP, P);
}

VOID
CHdaCodec::ScanWidgets()
{
    ULONG Sub, Nid, i, j, k;

    Sub = Param(m_Afg, HDA_PAR_SUBNODES);
    m_First = (UCHAR)((Sub >> 16) & 0xFF);
    m_Count = (UCHAR)(Sub & 0xFF);
    if ((ULONG)m_First + m_Count > HDA_MAX_NODES)
        m_Count = (UCHAR)(HDA_MAX_NODES - m_First);

    m_AfgAmpIn = Param(m_Afg, HDA_PAR_AMP_IN);
    m_AfgAmpOut = Param(m_Afg, HDA_PAR_AMP_OUT);
    m_AfgPcm = Param(m_Afg, HDA_PAR_PCM);

    for (Nid = m_First; Nid < (ULONG)m_First + m_Count; Nid++)
    {
        PHDA_WIDGET W = &m_W[Nid];

        W->Caps = Param((UCHAR)Nid, HDA_PAR_WCAPS);
        W->Type = (UCHAR)((W->Caps >> 20) & 0xF);
        if (W->Caps & HDA_WCAP_AMP_OVRD)
        {
            W->AmpInCaps = Param((UCHAR)Nid, HDA_PAR_AMP_IN);
            W->AmpOutCaps = Param((UCHAR)Nid, HDA_PAR_AMP_OUT);
        }
        if (W->Type == HDA_WT_PIN)
        {
            W->PinCaps = Param((UCHAR)Nid, HDA_PAR_PIN_CAPS);
            W->Config = Verb((UCHAR)Nid, HDA_GET_CONFIG, 0);
        }
        if (W->Caps & HDA_WCAP_CONN_LIST)
        {
            ULONG Len = Param((UCHAR)Nid, HDA_PAR_CONN_LEN);
            BOOLEAN Long = (Len & 0x80) != 0;
            ULONG Count = Len & 0x7F;
            ULONG PerVerb = Long ? 2 : 4;
            ULONG Bits = Long ? 16 : 8;
            ULONG Prev = 0;

            for (i = 0; i < Count; i += PerVerb)
            {
                ULONG R = Verb((UCHAR)Nid, HDA_GET_CONN_LIST, (UCHAR)i);

                for (j = 0; j < PerVerb && i + j < Count; j++)
                {
                    ULONG E = (R >> (j * Bits)) & ((1 << Bits) - 1);
                    BOOLEAN Range = (E >> (Bits - 1)) & 1;
                    ULONG V = E & 0x7F;

                    if (Range && Prev)
                    {
                        for (k = Prev + 1; k <= V && W->NumConns < HDA_MAX_CONNS; k++)
                            W->Conns[W->NumConns++] = (UCHAR)k;
                    }
                    else if (W->NumConns < HDA_MAX_CONNS)
                    {
                        W->Conns[W->NumConns++] = (UCHAR)V;
                    }
                    Prev = V;
                }
            }
        }
    }
}

BOOLEAN
CHdaCodec::FindPath(UCHAR Nid, PHDA_PATH Path, UCHAR Depth, UCHAR WantDac)
{
    PHDA_WIDGET W;
    ULONG i, j;

    if (Nid < m_First || Nid >= m_First + m_Count)
        return FALSE;

    W = &m_W[Nid];
    Path->Nodes[Depth] = Nid;

    if (W->Type == HDA_WT_DAC)
    {
        if (W->Caps & HDA_WCAP_DIGITAL)
            return FALSE;
        if (WantDac && Nid != WantDac)
            return FALSE;
        Path->Count = Depth + 1;
        return TRUE;
    }

    if (Depth > 0 && W->Type != HDA_WT_MIXER && W->Type != HDA_WT_SELECTOR)
        return FALSE;
    if (Depth + 1 >= HDA_MAX_PATH)
        return FALSE;

    for (i = 0; i < W->NumConns; i++)
    {
        UCHAR Next = W->Conns[i];

        for (j = 0; j <= Depth; j++)
        {
            if (Path->Nodes[j] == Next)
                break;
        }
        if (j <= Depth)
            continue;

        Path->Index[Depth] = (UCHAR)i;
        if (FindPath(Next, Path, Depth + 1, WantDac))
            return TRUE;
    }
    return FALSE;
}

static ULONG
OutputRank(ULONG Config)
{
    switch (HDA_CFG_DEVICE(Config))
    {
        case HDA_DEV_SPEAKER:  return 0;
        case HDA_DEV_HP_OUT:   return 1;
        default:               return 2;
    }
}

VOID
CHdaCodec::ScanOutputs()
{
    UCHAR Pins[HDA_MAX_NODES];
    ULONG NumPins = 0, i, j;

    for (i = m_First; i < (ULONG)m_First + m_Count; i++)
    {
        PHDA_WIDGET W = &m_W[i];

        if (W->Type != HDA_WT_PIN || !(W->PinCaps & HDA_PINCAP_OUT))
            continue;
        if (W->Caps & HDA_WCAP_DIGITAL)
            continue;
        if (HDA_CFG_PORT(W->Config) == HDA_PORT_NONE)
            continue;
        if (HDA_CFG_DEVICE(W->Config) > HDA_DEV_HP_OUT)
            continue;
        Pins[NumPins++] = (UCHAR)i;
    }

    /* speakers first, then headphones, then line outs, in association order */
    for (i = 1; i < NumPins; i++)
    {
        UCHAR P = Pins[i];
        ULONG Key = (OutputRank(m_W[P].Config) << 8) | (m_W[P].Config & 0xFF);

        for (j = i; j > 0; j--)
        {
            UCHAR Q = Pins[j - 1];
            ULONG QKey = (OutputRank(m_W[Q].Config) << 8) | (m_W[Q].Config & 0xFF);

            if (QKey <= Key)
                break;
            Pins[j] = Q;
        }
        Pins[j] = P;
    }

    for (i = 0; i < NumPins && m_NumOut < HDA_MAX_OUTPUTS; i++)
    {
        PHDA_OUTPUT Out = &m_Out[m_NumOut];
        PHDA_WIDGET W = &m_W[Pins[i]];
        UCHAR Dac;
        LONG k;

        RtlZeroMemory(Out, sizeof(*Out));
        if (!(m_NumDacs && FindPath(Pins[i], &Out->Path, 0, m_Dacs[0])) &&
            !FindPath(Pins[i], &Out->Path, 0, 0))
        {
            DPRINT1("hdacodec: pin %02x has no path to a DAC\n", Pins[i]);
            continue;
        }

        Out->Pin = Pins[i];
        Out->Device = (UCHAR)HDA_CFG_DEVICE(W->Config);
        Out->PinCtl = HDA_PINCTL_OUT;
        if (Out->Device == HDA_DEV_HP_OUT && (W->PinCaps & HDA_PINCAP_HP_DRIVE))
            Out->PinCtl |= HDA_PINCTL_HP;
        Out->Detect = (W->PinCaps & HDA_PINCAP_PRESENCE) &&
                      HDA_CFG_PORT(W->Config) == HDA_PORT_JACK &&
                      !(W->Config & HDA_CFG_NO_DETECT);

        Dac = Out->Path.Nodes[Out->Path.Count - 1];
        for (j = 0; j < m_NumDacs && m_Dacs[j] != Dac; j++);
        if (j == m_NumDacs)
            m_Dacs[m_NumDacs++] = Dac;

        /* the amp nearest to the DAC with real steps carries the volume */
        for (k = Out->Path.Count - 1; k >= 0; k--)
        {
            UCHAR Nid = Out->Path.Nodes[k];

            if ((m_W[Nid].Caps & HDA_WCAP_OUT_AMP) && HDA_AMP_STEPS(AmpCaps(Nid, TRUE)))
            {
                for (j = 0; j < m_NumVol && m_Vol[j].Node != Nid; j++);
                if (j == m_NumVol)
                {
                    m_Vol[m_NumVol].Node = Nid;
                    m_Vol[m_NumVol].Caps = AmpCaps(Nid, TRUE);
                    m_NumVol++;
                }
                break;
            }
        }
        m_NumOut++;
    }
}

USHORT
CHdaCodec::CoefRead(UCHAR Nid, USHORT Index)
{
    Verb4(Nid, HDA_SET_COEF_INDEX, Index);
    return (USHORT)Verb4(Nid, HDA_GET_COEF, 0);
}

VOID
CHdaCodec::CoefWrite(UCHAR Nid, USHORT Index, USHORT Value)
{
    Verb4(Nid, HDA_SET_COEF_INDEX, Index);
    Verb4(Nid, HDA_SET_COEF, Value);
}

VOID
CHdaCodec::CoefUpdate(UCHAR Nid, USHORT Index, USHORT Mask, USHORT Bits)
{
    CoefWrite(Nid, Index, (CoefRead(Nid, Index) & ~Mask) | Bits);
}

VOID
CHdaCodec::VendorFixups()
{
    ULONG i;

    /* Realtek keeps external amps behind EAPD, Linux turns it on for every pin that has it */
    for (i = m_First; i < (ULONG)m_First + m_Count; i++)
    {
        if (m_W[i].Type == HDA_WT_PIN && (m_W[i].PinCaps & HDA_PINCAP_EAPD))
            Verb((UCHAR)i, HDA_SET_EAPD, 0x02);
    }

    switch (m_VendorId)
    {
        /* ALC236/256/257: alc_fill_eapd_coef and alc256_init in Linux */
        case 0x10EC0236:
        case 0x10EC0256:
        case 0x10EC0257:
        {
            UCHAR Hp = 0x21;
            BOOLEAN HpIn;

            CoefUpdate(0x20, 0x10, 1 << 9, 0);
            HdaSleep(30);
            HpIn = (m_W[Hp].Type == HDA_WT_PIN) && (Verb(Hp, HDA_GET_PIN_SENSE, 0) & 0x80000000);
            if (HpIn)
            {
                HdaSleep(2);
                CoefUpdate(0x57, 0x04, 0x0007, 0x1);
                Verb(Hp, HDA_SET_PIN_CTL, HDA_PINCTL_OUT);
                HdaSleep(75);
                SetAmp(Hp, TRUE, 0, FALSE, 0);
                HdaSleep(75);
                CoefUpdate(0x57, 0x04, 0x0007, 0x4);
            }
            CoefUpdate(0x20, 0x46, 3 << 12, 0);
            CoefUpdate(0x53, 0x02, 0x8000, 1 << 15);
            CoefUpdate(0x53, 0x02, 0x8000, 0);
            CoefWrite(0x20, 0x36, 0x5757);
            break;
        }
    }
}

VOID
CHdaCodec::SetupPath(PHDA_OUTPUT Out)
{
    ULONG i, j;

    for (i = 0; i < Out->Path.Count; i++)
    {
        UCHAR Nid = Out->Path.Nodes[i];
        PHDA_WIDGET W = &m_W[Nid];

        if (W->Caps & HDA_WCAP_POWER)
            Verb(Nid, HDA_SET_POWER, 0);

        if (W->Caps & HDA_WCAP_OUT_AMP)
        {
            ULONG Caps = AmpCaps(Nid, TRUE);
            UCHAR Gain = (UCHAR)min(HDA_AMP_OFFSET(Caps), HDA_AMP_STEPS(Caps));

            SetAmp(Nid, TRUE, 0, FALSE, Gain);
        }

        if (i + 1 == Out->Path.Count)
            break;

        if (W->Type == HDA_WT_MIXER)
        {
            if (W->Caps & HDA_WCAP_IN_AMP)
            {
                ULONG Caps = AmpCaps(Nid, FALSE);
                UCHAR Gain = (UCHAR)min(HDA_AMP_OFFSET(Caps), HDA_AMP_STEPS(Caps));

                for (j = 0; j < W->NumConns && j < 16; j++)
                    SetAmp(Nid, FALSE, (UCHAR)j, j != Out->Path.Index[i], Gain);
            }
        }
        else
        {
            if (W->NumConns > 1)
                Verb(Nid, HDA_SET_CONN_SEL, Out->Path.Index[i]);
            /* a pin's input amp belongs to recording */
            if (i > 0 && (W->Caps & HDA_WCAP_IN_AMP))
            {
                ULONG Caps = AmpCaps(Nid, FALSE);

                SetAmp(Nid, FALSE, Out->Path.Index[i], FALSE,
                       (UCHAR)min(HDA_AMP_OFFSET(Caps), HDA_AMP_STEPS(Caps)));
            }
        }
    }

    Verb(Out->Pin, HDA_SET_PIN_CTL, Out->PinCtl);
}

VOID
CHdaCodec::ApplyVolume()
{
    ULONG i;

    for (i = 0; i < m_NumVol; i++)
    {
        ULONG Caps = m_Vol[i].Caps;
        LONG Step = (LONG)(HDA_AMP_STEPSIZE(Caps) + 1) * 16384;
        LONG Steps = HDA_AMP_STEPS(Caps);
        LONG Offset = HDA_AMP_OFFSET(Caps);
        ULONG Side;

        for (Side = 0; Side < 2; Side++)
        {
            LONG Gain = Offset + (m_Volume[Side] + (m_Volume[Side] < 0 ? -Step / 2 : Step / 2)) / Step;
            BOOLEAN Mute = m_Mute;
            USHORT P;

            if (Gain < 0)
                Gain = 0;
            if (Gain > Steps)
                Gain = Steps;
            if (Mute && !(Caps & HDA_AMP_MUTE_CAP))
            {
                Gain = 0;
                Mute = FALSE;
            }

            P = 0x8000 | (Side ? 0x1000 : 0x2000) | (Mute ? 0x80 : 0) | (USHORT)Gain;
            Verb4(m_Vol[i].Node, HDA_SET_AMP, P);
        }
    }
}

VOID
CHdaCodec::RouteOutputs()
{
    BOOLEAN Hp = FALSE;
    ULONG i;

    for (i = 0; i < m_NumOut; i++)
    {
        PHDA_OUTPUT Out = &m_Out[i];

        if (!Out->Detect)
            continue;
        if (m_W[Out->Pin].PinCaps & HDA_PINCAP_TRIGGER)
        {
            Verb(Out->Pin, HDA_EXEC_PIN_SENSE, 0);
            HdaSleep(1);
        }
        Out->Present = (Verb(Out->Pin, HDA_GET_PIN_SENSE, 0) & 0x80000000) != 0;
        if (Out->Present && Out->Device == HDA_DEV_HP_OUT)
            Hp = TRUE;
    }

    if (Hp == m_HpPresent && m_HpPresent != 2)
        return;

    for (i = 0; i < m_NumOut; i++)
    {
        PHDA_OUTPUT Out = &m_Out[i];
        UCHAR Ctl = Out->PinCtl;

        if (Hp && Out->Device == HDA_DEV_SPEAKER)
            Ctl = 0;
        Verb(Out->Pin, HDA_SET_PIN_CTL, Ctl);
    }

    if (m_HpPresent != 2 && Hp != m_HpPresent)
        DPRINT1("hdacodec: headphones %s\n", Hp ? "in, speakers off" : "out, speakers on");
    m_HpPresent = Hp;
}

VOID
CHdaCodec::SetupCodec()
{
    ULONG i;

    Verb(m_Afg, HDA_SET_POWER, 0);
    HdaSleep(10);

    for (i = m_First; i < (ULONG)m_First + m_Count; i++)
    {
        if (m_W[i].Caps & HDA_WCAP_POWER)
            Verb((UCHAR)i, HDA_SET_POWER, 0);
    }

    VendorFixups();
    for (i = 0; i < m_NumOut; i++)
        SetupPath(&m_Out[i]);
    ApplyVolume();

    m_HpPresent = 2;
    RouteOutputs();

    if (m_StreamId)
    {
        for (i = 0; i < m_NumDacs; i++)
        {
            Verb4(m_Dacs[i], HDA_SET_FORMAT, m_ConvFormat);
            Verb(m_Dacs[i], HDA_SET_STREAM_CH, (UCHAR)(m_StreamId << 4));
        }
    }
}

VOID NTAPI
CHdaCodec::JackThread(PVOID Context)
{
    CHdaCodec *This = (CHdaCodec *)Context;
    LARGE_INTEGER Period;

    Period.QuadPart = -500 * 10000;
    while (KeWaitForSingleObject(&This->m_StopJack, Executive, KernelMode, FALSE, &Period) == STATUS_TIMEOUT)
    {
        if (This->m_Power != PowerDeviceD0)
            continue;
        KeWaitForSingleObject(&This->m_Lock, Executive, KernelMode, FALSE, NULL);
        This->RouteOutputs();
        KeReleaseMutex(&This->m_Lock, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* written to Services\HdaCodec so a codec on real hardware can be read from regedit */
static VOID
HdaReport(PCWSTR Name, PCHAR Text)
{
    WCHAR Wide[1024];
    ULONG i;

    for (i = 0; Text[i] && i < ARRAYSIZE(Wide) - 1; i++)
        Wide[i] = (WCHAR)(UCHAR)Text[i];
    Wide[i] = 0;
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"HdaCodec", Name, REG_SZ, Wide, (i + 1) * sizeof(WCHAR));
}

NTSTATUS
CHdaCodec::Init(PDEVICE_OBJECT Fdo, PDEVICE_OBJECT Pdo)
{
    NTSTATUS Status;
    CHAR Text[1024];
    WCHAR Name[32];
    size_t Left;
    PCHAR P;
    ULONG i, j;

    KeInitializeMutex(&m_Lock, 0);
    KeInitializeEvent(&m_StopJack, NotificationEvent, FALSE);
    m_Fdo = Fdo;
    m_Power = PowerDeviceD0;

    Status = QueryBus(Pdo);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("hdacodec: no HD Audio bus interface (%lx)\n", Status);
        return Status;
    }
    m_HaveBus = TRUE;

    m_Bus.GetResourceInformation(m_Bus.Context, &m_Cad, &m_Afg);
    m_VendorId = Param(0, HDA_PAR_VENDOR);
    if ((Param(m_Afg, HDA_PAR_FG_TYPE) & 0xFF) != 1)
    {
        DPRINT1("hdacodec: codec %08lx node %u is not an audio function\n", m_VendorId, m_Afg);
        return STATUS_NOT_SUPPORTED;
    }
    m_SubsysId = Verb(m_Afg, HDA_GET_SUBSYS, 0);

    Verb(m_Afg, HDA_SET_POWER, 0);
    HdaSleep(10);
    ScanWidgets();
    ScanOutputs();

    P = Text;
    Left = sizeof(Text);
    RtlStringCbPrintfExA(P, Left, &P, &Left, 0, "codec %08lx subsys %08lx cad %u afg %u nodes %u-%u; ",
                         m_VendorId, m_SubsysId, m_Cad, m_Afg, m_First, m_First + m_Count - 1);
    for (i = m_First; i < (ULONG)m_First + m_Count; i++)
    {
        if (m_W[i].Type == HDA_WT_PIN)
            RtlStringCbPrintfExA(P, Left, &P, &Left, 0, "pin %02lx cfg %08lx cap %08lx; ",
                                 i, m_W[i].Config, m_W[i].PinCaps);
    }
    for (i = 0; i < m_NumOut; i++)
    {
        RtlStringCbPrintfExA(P, Left, &P, &Left, 0, "out%lu dev %u det %u path", i, m_Out[i].Device, m_Out[i].Detect);
        for (j = 0; j < m_Out[i].Path.Count; j++)
            RtlStringCbPrintfExA(P, Left, &P, &Left, 0, " %02x", m_Out[i].Path.Nodes[j]);
        RtlStringCbPrintfExA(P, Left, &P, &Left, 0, "; ");
    }
    DPRINT1("hdacodec: %s\n", Text);
    RtlStringCbPrintfW(Name, sizeof(Name), L"Codec%08lX", m_VendorId);
    HdaReport(Name, Text);

    if (!m_NumOut)
        return STATUS_NOT_SUPPORTED;

    m_Volume[0] = m_Volume[1] = 0;
    if (m_NumVol)
    {
        LONG Min, Max, Step;

        GetVolumeRange(&Min, &Max, &Step);
        if (Max < 0)
            m_Volume[0] = m_Volume[1] = Max;
    }

    SetupCodec();

    for (i = 0; i < m_NumOut; i++)
    {
        if (m_Out[i].Detect)
        {
            HANDLE Thread;

            if (NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, JackThread, this)))
            {
                ObReferenceObjectByHandle(Thread, THREAD_ALL_ACCESS, NULL, KernelMode, (PVOID *)&m_JackThread, NULL);
                ZwClose(Thread);
            }
            break;
        }
    }
    return STATUS_SUCCESS;
}

BOOLEAN
CHdaCodec::SupportsRate(ULONG Rate)
{
    ULONG Pcm = m_AfgPcm;

    if (m_NumDacs && (m_W[m_Dacs[0]].Caps & 0x10))
        Pcm = Param(m_Dacs[0], HDA_PAR_PCM);
    if (!(Pcm & 0xFFF))
        return Rate == 48000 || Rate == 44100;
    if (Rate == 44100)
        return (Pcm & (1 << 5)) != 0;
    if (Rate == 48000)
        return (Pcm & (1 << 6)) != 0;
    return FALSE;
}

VOID
CHdaCodec::GetVolumeRange(PLONG Min, PLONG Max, PLONG Step)
{
    if (!m_NumVol)
    {
        *Min = -96 * 65536;
        *Max = 0;
        *Step = 32768;
        return;
    }

    ULONG Caps = m_Vol[0].Caps;
    LONG S = (LONG)(HDA_AMP_STEPSIZE(Caps) + 1) * 16384;

    *Step = S;
    *Min = -(LONG)HDA_AMP_OFFSET(Caps) * S;
    *Max = ((LONG)HDA_AMP_STEPS(Caps) - (LONG)HDA_AMP_OFFSET(Caps)) * S;
}

VOID
CHdaCodec::SetVolume(LONG Channel, LONG Level)
{
    KeWaitForSingleObject(&m_Lock, Executive, KernelMode, FALSE, NULL);
    m_Volume[Channel ? 1 : 0] = Level;
    if (m_Power == PowerDeviceD0)
        ApplyVolume();
    KeReleaseMutex(&m_Lock, FALSE);
}

VOID
CHdaCodec::SetMute(BOOLEAN Mute)
{
    KeWaitForSingleObject(&m_Lock, Executive, KernelMode, FALSE, NULL);
    m_Mute = Mute;
    if (m_Power == PowerDeviceD0)
        ApplyVolume();
    KeReleaseMutex(&m_Lock, FALSE);
}

NTSTATUS
CHdaCodec::AllocRender(PHDAUDIO_STREAM_FORMAT Format, PHANDLE Handle, PUSHORT ConvFormat)
{
    HDAUDIO_CONVERTER_FORMAT Conv;
    NTSTATUS Status;

    Conv.ConverterFormat = 0;
    Status = m_Bus.AllocateRenderDmaEngine(m_Bus.Context, Format, FALSE, Handle, &Conv);
    if (NT_SUCCESS(Status))
        *ConvFormat = Conv.ConverterFormat;
    return Status;
}

NTSTATUS
CHdaCodec::ChangeFormat(HANDLE Handle, PHDAUDIO_STREAM_FORMAT Format, PUSHORT ConvFormat)
{
    HDAUDIO_CONVERTER_FORMAT Conv;
    NTSTATUS Status;

    Conv.ConverterFormat = 0;
    Status = m_Bus.ChangeBandwidthAllocation(m_Bus.Context, Handle, Format, &Conv);
    if (NT_SUCCESS(Status))
        *ConvFormat = Conv.ConverterFormat;
    return Status;
}

VOID
CHdaCodec::FreeRender(HANDLE Handle)
{
    NTSTATUS Status = m_Bus.FreeDmaEngine(m_Bus.Context, Handle);

    if (!NT_SUCCESS(Status))
        DPRINT1("hdacodec: FreeDmaEngine failed %lx\n", Status);
}

NTSTATUS
CHdaCodec::AllocBuffer(HANDLE Handle, SIZE_T Size, PMDL *Mdl, PSIZE_T Allocated, PUCHAR StreamId)
{
    ULONG Fifo;

    return m_Bus.AllocateDmaBuffer(m_Bus.Context, Handle, Size, Mdl, Allocated, StreamId, &Fifo);
}

VOID
CHdaCodec::FreeBuffer(HANDLE Handle)
{
    NTSTATUS Status = m_Bus.FreeDmaBuffer(m_Bus.Context, Handle);

    if (!NT_SUCCESS(Status))
        DPRINT1("hdacodec: FreeDmaBuffer failed %lx\n", Status);
}

NTSTATUS
CHdaCodec::SetDmaState(HANDLE Handle, HDAUDIO_STREAM_STATE State)
{
    return m_Bus.SetDmaEngineState(m_Bus.Context, State, 1, &Handle);
}

PULONG
CHdaCodec::LinkPosition(HANDLE Handle)
{
    PULONG Reg = NULL;

    if (!NT_SUCCESS(m_Bus.GetLinkPositionRegister(m_Bus.Context, Handle, &Reg)))
        return NULL;
    return Reg;
}

VOID
CHdaCodec::ConnectDacs(UCHAR StreamId, USHORT ConvFormat)
{
    ULONG i;

    KeWaitForSingleObject(&m_Lock, Executive, KernelMode, FALSE, NULL);
    m_StreamId = StreamId;
    m_ConvFormat = ConvFormat;
    for (i = 0; i < m_NumDacs; i++)
    {
        Verb4(m_Dacs[i], HDA_SET_FORMAT, ConvFormat);
        Verb(m_Dacs[i], HDA_SET_STREAM_CH, (UCHAR)(StreamId << 4));
    }
    KeReleaseMutex(&m_Lock, FALSE);
}

VOID
CHdaCodec::DisconnectDacs()
{
    ULONG i;

    KeWaitForSingleObject(&m_Lock, Executive, KernelMode, FALSE, NULL);
    for (i = 0; i < m_NumDacs; i++)
        Verb(m_Dacs[i], HDA_SET_STREAM_CH, 0);
    m_StreamId = 0;
    KeReleaseMutex(&m_Lock, FALSE);
}

STDMETHODIMP_(void)
CHdaCodec::PowerChangeState(POWER_STATE NewState)
{
    HDA_TRACE("power D%u -> D%u\n", m_Power - 1, NewState.DeviceState - 1);
    if (NewState.DeviceState == m_Power)
        return;

    if (NewState.DeviceState == PowerDeviceD0)
    {
        KeWaitForSingleObject(&m_Lock, Executive, KernelMode, FALSE, NULL);
        m_Power = PowerDeviceD0;
        SetupCodec();
        KeReleaseMutex(&m_Lock, FALSE);
    }
    else
    {
        m_Power = NewState.DeviceState;
    }
}

STDMETHODIMP_(NTSTATUS)
CHdaCodec::QueryPowerChangeState(POWER_STATE NewStateQuery)
{
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CHdaCodec::QueryDeviceCapabilities(PDEVICE_CAPABILITIES PowerDeviceCaps)
{
    return STATUS_SUCCESS;
}
