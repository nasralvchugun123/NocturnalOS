/*
 * PROJECT:     NocturnalOS HD Audio codec driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WaveCyclic miniport on an HD Audio DMA engine
 * FILE:        drivers/wdm/audio/drivers/hdacodec/wave.cpp
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hdacodec.h"

#include <debug.h>

#ifndef SIZEOF_ARRAY
#define SIZEOF_ARRAY(a) (sizeof(a) / sizeof((a)[0]))
#endif

/* the buffer belongs to the bus driver, this only hands it to portcls */
class CHdaDmaChannel : public IDmaChannel, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CHdaDmaChannel);
    ~CHdaDmaChannel() {}

    STDMETHODIMP_(NTSTATUS) AllocateBuffer(ULONG BufferSize, PPHYSICAL_ADDRESS Constraint) { return STATUS_NOT_SUPPORTED; }
    STDMETHODIMP_(void) FreeBuffer() {}
    STDMETHODIMP_(ULONG) TransferCount() { return m_Size; }
    STDMETHODIMP_(ULONG) MaximumBufferSize() { return m_Size; }
    STDMETHODIMP_(ULONG) AllocatedBufferSize() { return m_Size; }
    STDMETHODIMP_(ULONG) BufferSize() { return m_Used; }
    STDMETHODIMP_(void) SetBufferSize(ULONG Size) { if (Size && Size <= m_Size) m_Used = Size; }
    STDMETHODIMP_(PVOID) SystemAddress() { return m_Va; }
#if defined(_MSC_VER)
    STDMETHODIMP_(PHYSICAL_ADDRESS) PhysicalAddress() { return MmGetPhysicalAddress(m_Va); }
#else
    STDMETHODIMP_(PHYSICAL_ADDRESS *) PhysicalAddress(PHYSICAL_ADDRESS *Ret) { *Ret = MmGetPhysicalAddress(m_Va); return Ret; }
#endif
    STDMETHODIMP_(PADAPTER_OBJECT) GetAdapterObject() { return NULL; }
    STDMETHODIMP_(void) CopyTo(PVOID Dst, PVOID Src, ULONG Count) { RtlCopyMemory(Dst, Src, Count); }
    STDMETHODIMP_(void) CopyFrom(PVOID Dst, PVOID Src, ULONG Count) { RtlCopyMemory(Dst, Src, Count); }

    PVOID m_Va;
    ULONG m_Size;
    ULONG m_Used;
};

STDMETHODIMP_(NTSTATUS)
CHdaDmaChannel::NonDelegatingQueryInterface(REFIID Iid, PVOID *Object)
{
    if (IsEqualGUIDAligned(Iid, IID_IUnknown) || IsEqualGUIDAligned(Iid, IID_IDmaChannel))
    {
        *Object = PVOID(PDMACHANNEL(this));
        AddRef();
        return STATUS_SUCCESS;
    }
    *Object = NULL;
    return STATUS_INVALID_PARAMETER;
}

class CMiniportWave : public IMiniportWaveCyclic, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CMiniportWave);
    ~CMiniportWave();

    IMP_IMiniportWaveCyclic;

    PHDACODEC m_Codec;
    PPORTWAVECYCLIC m_Port;
    BOOLEAN m_Busy;
};

class CMiniportWaveStream : public IMiniportWaveCyclicStream, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CMiniportWaveStream);
    ~CMiniportWaveStream();

    IMP_IMiniportWaveCyclicStream;

    NTSTATUS Init(CMiniportWave *Miniport, PKSDATAFORMAT Format);
    static VOID NTAPI ServiceDpc(PKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2);

    CMiniportWave *m_Miniport;
    PHDACODEC m_Codec;
    HANDLE m_Engine;
    PMDL m_Mdl;
    PVOID m_Va;
    SIZE_T m_Size;
    UCHAR m_StreamId;
    USHORT m_Conv;
    PULONG m_LinkPos;
    CHdaDmaChannel *m_Dma;
    PSERVICEGROUP m_ServiceGroup;
    KTIMER m_Timer;
    KDPC m_Dpc;
    KSSTATE m_State;
    ULONG m_Rate;
    ULONG m_BlockAlign;
    ULONG m_Interval;
};

static KSDATARANGE_AUDIO WaveRange =
{
    {
        {
            sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
            {STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO)},
            {STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM)},
            {STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)}
        }
    },
    2, 16, 16, 44100, 48000
};

static PKSDATARANGE WaveRanges[] = { PKSDATARANGE(&WaveRange) };

static KSDATARANGE BridgeRange =
{
    {
        sizeof(KSDATARANGE), 0, 0, 0,
        {STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO)},
        {STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG)},
        {STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)}
    }
};

static PKSDATARANGE BridgeRanges[] = { &BridgeRange };

static PCPIN_DESCRIPTOR WavePins[] =
{
    /* WAVE_PIN_RENDER */
    {
        1, 1, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(WaveRanges), WaveRanges,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO, NULL, {0}
        }
    },
    /* WAVE_PIN_BRIDGE */
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(BridgeRanges), BridgeRanges,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, {0}
        }
    }
};

static PCNODE_DESCRIPTOR WaveNodes[] =
{
    { 0, NULL, &KSNODETYPE_DAC, NULL }
};

static PCCONNECTION_DESCRIPTOR WaveConnections[] =
{
    { PCFILTER_NODE, WAVE_PIN_RENDER, 0, 1 },
    { 0, 0, PCFILTER_NODE, WAVE_PIN_BRIDGE }
};

static PCFILTER_DESCRIPTOR WaveFilter =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(WavePins), WavePins,
    sizeof(PCNODE_DESCRIPTOR), SIZEOF_ARRAY(WaveNodes), WaveNodes,
    SIZEOF_ARRAY(WaveConnections), WaveConnections,
    0, NULL
};

NTSTATUS NTAPI
CreateMiniportWave(PUNKNOWN *Unknown, REFCLSID ClassId, PUNKNOWN Outer, POOL_TYPE Pool)
{
    STD_CREATE_BODY_(CMiniportWave, Unknown, Outer, Pool, PMINIPORTWAVECYCLIC);
}

CMiniportWave::~CMiniportWave()
{
    if (m_Port)
        m_Port->Release();
    if (m_Codec)
        m_Codec->Release();
}

STDMETHODIMP_(NTSTATUS)
CMiniportWave::NonDelegatingQueryInterface(REFIID Iid, PVOID *Object)
{
    if (IsEqualGUIDAligned(Iid, IID_IUnknown))
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVECYCLIC(this)));
    else if (IsEqualGUIDAligned(Iid, IID_IMiniport))
        *Object = PVOID(PMINIPORT(this));
    else if (IsEqualGUIDAligned(Iid, IID_IMiniportWaveCyclic))
        *Object = PVOID(PMINIPORTWAVECYCLIC(this));
    else
    {
        *Object = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    PUNKNOWN(*Object)->AddRef();
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWave::Init(PUNKNOWN UnknownAdapter, PRESOURCELIST ResourceList, PPORTWAVECYCLIC Port)
{
    NTSTATUS Status;

    Status = UnknownAdapter->QueryInterface(IID_IHdaCodec, (PVOID *)&m_Codec);
    if (!NT_SUCCESS(Status))
        return Status;

    m_Port = Port;
    m_Port->AddRef();

    if (!m_Codec->SupportsRate(44100))
        WaveRange.MinimumSampleFrequency = 48000;
    if (!m_Codec->SupportsRate(48000))
        WaveRange.MaximumSampleFrequency = 44100;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWave::GetDescription(PPCFILTER_DESCRIPTOR *Description)
{
    HDA_TRACE("wave description\n");
    *Description = &WaveFilter;
    return STATUS_SUCCESS;
}

static BOOLEAN
WaveRateOk(ULONG Rate)
{
    return (Rate == 44100 || Rate == 48000) &&
           Rate >= WaveRange.MinimumSampleFrequency &&
           Rate <= WaveRange.MaximumSampleFrequency;
}

static BOOLEAN
WaveFormatOk(PKSDATAFORMAT Format)
{
    PWAVEFORMATEX Wfx;

    if (Format->FormatSize < sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX))
        return FALSE;
    if (!IsEqualGUIDAligned(Format->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(Format->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
        return FALSE;

    Wfx = &((PKSDATAFORMAT_WAVEFORMATEX)Format)->WaveFormatEx;
    if (Wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        if (!IsEqualGUIDAligned(((PWAVEFORMATEXTENSIBLE)Wfx)->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
            return FALSE;
    }
    else if (Wfx->wFormatTag != WAVE_FORMAT_PCM)
    {
        return FALSE;
    }
    return Wfx->nChannels == 2 && Wfx->wBitsPerSample == 16 && WaveRateOk(Wfx->nSamplesPerSec);
}

STDMETHODIMP_(NTSTATUS)
CMiniportWave::DataRangeIntersection(ULONG PinId, PKSDATARANGE ClientRange, PKSDATARANGE MyRange,
                                     ULONG OutputBufferLength, PVOID ResultantFormat, PULONG ResultantFormatLength)
{
    PKSDATAFORMAT_WAVEFORMATEX Result;
    PWAVEFORMATEX Wfx;
    ULONG Rate = 0;

    HDA_TRACE("intersection pin %lu size %lu out %lu\n", PinId, ClientRange->FormatSize, OutputBufferLength);
    if (PinId != WAVE_PIN_RENDER)
        return STATUS_NO_MATCH;
    if (!IsEqualGUIDAligned(ClientRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) &&
        !IsEqualGUIDAligned(ClientRange->MajorFormat, KSDATAFORMAT_TYPE_WILDCARD))
        return STATUS_NO_MATCH;
    if (!IsEqualGUIDAligned(ClientRange->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) &&
        !IsEqualGUIDAligned(ClientRange->SubFormat, KSDATAFORMAT_SUBTYPE_WILDCARD))
        return STATUS_NO_MATCH;
    if (!IsEqualGUIDAligned(ClientRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) &&
        !IsEqualGUIDAligned(ClientRange->Specifier, KSDATAFORMAT_SPECIFIER_WILDCARD))
        return STATUS_NO_MATCH;

    Wfx = &((PKSDATAFORMAT_WAVEFORMATEX)ClientRange)->WaveFormatEx;
    if (ClientRange->FormatSize >= sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX) &&
        Wfx->wFormatTag == WAVE_FORMAT_PCM && Wfx->nChannels >= 1 && Wfx->nChannels <= 8 &&
        Wfx->nSamplesPerSec >= 8000 && Wfx->nSamplesPerSec <= 192000)
    {
        /* sysaudio asks with the client's format, not with a range */
        if (!WaveRateOk(Wfx->nSamplesPerSec))
            return STATUS_NO_MATCH;
        Rate = Wfx->nSamplesPerSec;
    }
    else if (ClientRange->FormatSize >= sizeof(KSDATARANGE_AUDIO))
    {
        PKSDATARANGE_AUDIO A = (PKSDATARANGE_AUDIO)ClientRange;

        if (A->MaximumChannels < 2 || A->MinimumBitsPerSample > 16 || A->MaximumBitsPerSample < 16)
            return STATUS_NO_MATCH;
        if (WaveRateOk(48000) && A->MinimumSampleFrequency <= 48000 && A->MaximumSampleFrequency >= 48000)
            Rate = 48000;
        else if (WaveRateOk(44100) && A->MinimumSampleFrequency <= 44100 && A->MaximumSampleFrequency >= 44100)
            Rate = 44100;
        else
            return STATUS_NO_MATCH;
    }
    else
    {
        Rate = WaveRange.MaximumSampleFrequency;
    }

    *ResultantFormatLength = sizeof(KSDATAFORMAT_WAVEFORMATEX);
    if (!OutputBufferLength)
        return STATUS_BUFFER_OVERFLOW;
    if (OutputBufferLength < sizeof(KSDATAFORMAT_WAVEFORMATEX))
        return STATUS_BUFFER_TOO_SMALL;

    Result = (PKSDATAFORMAT_WAVEFORMATEX)ResultantFormat;
    Result->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEX);
    Result->DataFormat.Flags = 0;
    Result->DataFormat.SampleSize = 4;
    Result->DataFormat.Reserved = 0;
    Result->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    Result->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    Result->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    Result->WaveFormatEx.wFormatTag = WAVE_FORMAT_PCM;
    Result->WaveFormatEx.nChannels = 2;
    Result->WaveFormatEx.nSamplesPerSec = Rate;
    Result->WaveFormatEx.wBitsPerSample = 16;
    Result->WaveFormatEx.nBlockAlign = 4;
    Result->WaveFormatEx.nAvgBytesPerSec = Rate * 4;
    Result->WaveFormatEx.cbSize = 0;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWave::NewStream(PMINIPORTWAVECYCLICSTREAM *Stream, PUNKNOWN OuterUnknown, POOL_TYPE PoolType,
                         ULONG Pin, BOOLEAN Capture, PKSDATAFORMAT DataFormat,
                         PDMACHANNEL *DmaChannel, PSERVICEGROUP *ServiceGroup)
{
    CMiniportWaveStream *S;
    NTSTATUS Status;

    HDA_TRACE("new stream pin %lu capture %u busy %u\n", Pin, Capture, m_Busy);
    if (Capture || Pin != WAVE_PIN_RENDER)
        return STATUS_INVALID_PARAMETER;
    if (m_Busy)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!WaveFormatOk(DataFormat))
        return STATUS_NO_MATCH;

    S = new(NonPagedPool, HDA_TAG) CMiniportWaveStream(OuterUnknown);
    if (!S)
        return STATUS_INSUFFICIENT_RESOURCES;
    S->AddRef();

    Status = S->Init(this, DataFormat);
    if (!NT_SUCCESS(Status))
    {
        S->Release();
        return Status;
    }

    m_Busy = TRUE;
    *Stream = PMINIPORTWAVECYCLICSTREAM(S);
    *DmaChannel = PDMACHANNEL(S->m_Dma);
    S->m_Dma->AddRef();
    *ServiceGroup = S->m_ServiceGroup;
    S->m_ServiceGroup->AddRef();
    return STATUS_SUCCESS;
}

NTSTATUS
CMiniportWaveStream::Init(CMiniportWave *Miniport, PKSDATAFORMAT Format)
{
    PWAVEFORMATEX Wfx = &((PKSDATAFORMAT_WAVEFORMATEX)Format)->WaveFormatEx;
    HDAUDIO_STREAM_FORMAT F;
    NTSTATUS Status;

    m_Miniport = Miniport;
    m_Miniport->AddRef();
    m_Codec = Miniport->m_Codec;
    m_State = KSSTATE_STOP;
    m_Interval = 10;
    KeInitializeTimerEx(&m_Timer, NotificationTimer);
    KeInitializeDpc(&m_Dpc, ServiceDpc, this);

    Status = PcNewServiceGroup(&m_ServiceGroup, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    m_Rate = Wfx->nSamplesPerSec;
    m_BlockAlign = Wfx->nBlockAlign;

    F.SampleRate = m_Rate;
    F.ValidBitsPerSample = 16;
    F.ContainerSize = 16;
    F.NumberOfChannels = 2;
    Status = m_Codec->AllocRender(&F, &m_Engine, &m_Conv);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("hdacodec: no render DMA engine (%lx)\n", Status);
        m_Engine = NULL;
        return Status;
    }

    Status = m_Codec->AllocBuffer(m_Engine, HDA_DMA_BUFFER, &m_Mdl, &m_Size, &m_StreamId);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("hdacodec: no DMA buffer (%lx)\n", Status);
        m_Mdl = NULL;
        return Status;
    }

    m_Va = MmMapLockedPagesSpecifyCache(m_Mdl, KernelMode, MmNonCached, NULL, FALSE, NormalPagePriority);
    if (!m_Va)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(m_Va, m_Size);

    m_Dma = new(NonPagedPool, HDA_TAG) CHdaDmaChannel(NULL);
    if (!m_Dma)
        return STATUS_INSUFFICIENT_RESOURCES;
    m_Dma->AddRef();
    m_Dma->m_Va = m_Va;
    m_Dma->m_Size = m_Dma->m_Used = (ULONG)m_Size;

    m_LinkPos = m_Codec->LinkPosition(m_Engine);
    m_Codec->ConnectDacs(m_StreamId, m_Conv);
    DPRINT1("hdacodec: stream %u, %lu Hz, format %04x, %Iu byte buffer\n", m_StreamId, m_Rate, m_Conv, m_Size);
    return STATUS_SUCCESS;
}

CMiniportWaveStream::~CMiniportWaveStream()
{
    KeCancelTimer(&m_Timer);
    KeFlushQueuedDpcs();

    if (m_Engine)
    {
        m_Codec->SetDmaState(m_Engine, StopState);
        if (m_StreamId)
            m_Codec->DisconnectDacs();
        if (m_Va)
            MmUnmapLockedPages(m_Va, m_Mdl);
        if (m_Mdl)
            m_Codec->FreeBuffer(m_Engine);
        m_Codec->FreeRender(m_Engine);
    }
    if (m_Dma)
        m_Dma->Release();
    if (m_ServiceGroup)
        m_ServiceGroup->Release();
    if (m_Miniport)
    {
        m_Miniport->m_Busy = FALSE;
        m_Miniport->Release();
    }
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveStream::NonDelegatingQueryInterface(REFIID Iid, PVOID *Object)
{
    if (IsEqualGUIDAligned(Iid, IID_IUnknown))
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVECYCLICSTREAM(this)));
    else if (IsEqualGUIDAligned(Iid, IID_IMiniportWaveCyclicStream))
        *Object = PVOID(PMINIPORTWAVECYCLICSTREAM(this));
    else
    {
        *Object = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    PUNKNOWN(*Object)->AddRef();
    return STATUS_SUCCESS;
}

VOID NTAPI
CMiniportWaveStream::ServiceDpc(PKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2)
{
    CMiniportWaveStream *This = (CMiniportWaveStream *)Context;

    This->m_Miniport->m_Port->Notify(This->m_ServiceGroup);
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveStream::SetFormat(PKSDATAFORMAT Format)
{
    HDAUDIO_STREAM_FORMAT F;
    NTSTATUS Status;
    USHORT Conv;

    if (m_State == KSSTATE_RUN)
        return STATUS_INVALID_DEVICE_STATE;
    if (!WaveFormatOk(Format))
        return STATUS_NO_MATCH;

    F.SampleRate = ((PKSDATAFORMAT_WAVEFORMATEX)Format)->WaveFormatEx.nSamplesPerSec;
    F.ValidBitsPerSample = 16;
    F.ContainerSize = 16;
    F.NumberOfChannels = 2;
    Status = m_Codec->ChangeFormat(m_Engine, &F, &Conv);
    if (!NT_SUCCESS(Status))
        return Status;

    m_Rate = F.SampleRate;
    m_Conv = Conv;
    m_Codec->ConnectDacs(m_StreamId, m_Conv);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(ULONG)
CMiniportWaveStream::SetNotificationFreq(ULONG Interval, PULONG FrameSize)
{
    if (!Interval)
        Interval = 10;
    m_Interval = Interval;
    *FrameSize = (m_Rate * Interval / 1000) * m_BlockAlign;
    return Interval;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveStream::SetState(KSSTATE State)
{
    LARGE_INTEGER Due;
    NTSTATUS Status = STATUS_SUCCESS;

    HDA_TRACE("stream state %u -> %u\n", m_State, State);
    if (State == m_State)
        return STATUS_SUCCESS;

    if (State == KSSTATE_RUN)
    {
        Status = m_Codec->SetDmaState(m_Engine, RunState);
        if (!NT_SUCCESS(Status))
            return Status;
        Due.QuadPart = -(LONGLONG)m_Interval * 10000;
        KeSetTimerEx(&m_Timer, Due, m_Interval, &m_Dpc);
    }
    else if (m_State == KSSTATE_RUN)
    {
        KeCancelTimer(&m_Timer);
        Status = m_Codec->SetDmaState(m_Engine, PauseState);
    }

    m_State = State;
    return Status;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveStream::GetPosition(PULONG Position)
{
    ULONG P = 0;

    if (m_LinkPos)
        P = READ_REGISTER_ULONG(m_LinkPos);
    if (P >= m_Size)
        P %= (ULONG)m_Size;
    *Position = P - (P % m_BlockAlign);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportWaveStream::NormalizePhysicalPosition(PLONGLONG PhysicalPosition)
{
    *PhysicalPosition = (*PhysicalPosition * 10000000) / ((LONGLONG)m_Rate * m_BlockAlign);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(void)
CMiniportWaveStream::Silence(PVOID Buffer, ULONG ByteCount)
{
    RtlZeroMemory(Buffer, ByteCount);
}
