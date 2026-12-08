/*
 * PROJECT:     NocturnalOS HD Audio codec driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Topology miniport with master volume and mute
 * FILE:        drivers/wdm/audio/drivers/hdacodec/topo.cpp
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "hdacodec.h"

#include <debug.h>

#ifndef SIZEOF_ARRAY
#define SIZEOF_ARRAY(a) (sizeof(a) / sizeof((a)[0]))
#endif

class CMiniportTopology : public IMiniportTopology, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CMiniportTopology);
    ~CMiniportTopology();

    IMP_IMiniportTopology;

    PHDACODEC m_Codec;
};

static NTSTATUS NTAPI TopoVolumeHandler(PPCPROPERTY_REQUEST Request);
static NTSTATUS NTAPI TopoMuteHandler(PPCPROPERTY_REQUEST Request);

static PCPROPERTY_ITEM VolumeProperties[] =
{
    {
        &KSPROPSETID_Audio, KSPROPERTY_AUDIO_VOLUMELEVEL,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT,
        TopoVolumeHandler
    }
};
DEFINE_PCAUTOMATION_TABLE_PROP(VolumeAutomation, VolumeProperties);

static PCPROPERTY_ITEM MuteProperties[] =
{
    {
        &KSPROPSETID_Audio, KSPROPERTY_AUDIO_MUTE,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT,
        TopoMuteHandler
    }
};
DEFINE_PCAUTOMATION_TABLE_PROP(MuteAutomation, MuteProperties);

static KSDATARANGE TopoRange =
{
    {
        sizeof(KSDATARANGE), 0, 0, 0,
        {STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO)},
        {STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG)},
        {STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)}
    }
};

static PKSDATARANGE TopoRanges[] = { &TopoRange };

static PCPIN_DESCRIPTOR TopoPins[] =
{
    /* TOPO_PIN_WAVE */
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(TopoRanges), TopoRanges,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, {0}
        }
    },
    /* TOPO_PIN_SPEAKER */
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            SIZEOF_ARRAY(TopoRanges), TopoRanges,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_SPEAKER, NULL, {0}
        }
    }
};

static PCNODE_DESCRIPTOR TopoNodes[] =
{
    { 0, &VolumeAutomation, &KSNODETYPE_VOLUME, &KSAUDFNAME_MASTER_VOLUME },
    { 0, &MuteAutomation, &KSNODETYPE_MUTE, &KSAUDFNAME_MASTER_MUTE }
};

static PCCONNECTION_DESCRIPTOR TopoConnections[] =
{
    { PCFILTER_NODE, TOPO_PIN_WAVE, TOPO_NODE_VOLUME, 1 },
    { TOPO_NODE_VOLUME, 0, TOPO_NODE_MUTE, 1 },
    { TOPO_NODE_MUTE, 0, PCFILTER_NODE, TOPO_PIN_SPEAKER }
};

static PCFILTER_DESCRIPTOR TopoFilter =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(TopoPins), TopoPins,
    sizeof(PCNODE_DESCRIPTOR), SIZEOF_ARRAY(TopoNodes), TopoNodes,
    SIZEOF_ARRAY(TopoConnections), TopoConnections,
    0, NULL
};

NTSTATUS NTAPI
CreateMiniportTopology(PUNKNOWN *Unknown, REFCLSID ClassId, PUNKNOWN Outer, POOL_TYPE Pool)
{
    STD_CREATE_BODY_(CMiniportTopology, Unknown, Outer, Pool, PMINIPORTTOPOLOGY);
}

CMiniportTopology::~CMiniportTopology()
{
    if (m_Codec)
        m_Codec->Release();
}

STDMETHODIMP_(NTSTATUS)
CMiniportTopology::NonDelegatingQueryInterface(REFIID Iid, PVOID *Object)
{
    if (IsEqualGUIDAligned(Iid, IID_IUnknown))
        *Object = PVOID(PUNKNOWN(PMINIPORTTOPOLOGY(this)));
    else if (IsEqualGUIDAligned(Iid, IID_IMiniport))
        *Object = PVOID(PMINIPORT(this));
    else if (IsEqualGUIDAligned(Iid, IID_IMiniportTopology))
        *Object = PVOID(PMINIPORTTOPOLOGY(this));
    else
    {
        *Object = NULL;
        return STATUS_INVALID_PARAMETER;
    }
    PUNKNOWN(*Object)->AddRef();
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportTopology::Init(PUNKNOWN UnknownAdapter, PRESOURCELIST ResourceList, PPORTTOPOLOGY Port)
{
    return UnknownAdapter->QueryInterface(IID_IHdaCodec, (PVOID *)&m_Codec);
}

STDMETHODIMP_(NTSTATUS)
CMiniportTopology::GetDescription(PPCFILTER_DESCRIPTOR *Description)
{
    HDA_TRACE("topology description\n");
    *Description = &TopoFilter;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS)
CMiniportTopology::DataRangeIntersection(ULONG PinId, PKSDATARANGE DataRange, PKSDATARANGE MatchingDataRange,
                                         ULONG OutputBufferLength, PVOID ResultantFormat, PULONG ResultantFormatLength)
{
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS
TopoBasicSupport(PPCPROPERTY_REQUEST Request, BOOLEAN Ranged, LONG Min, LONG Max, LONG Step)
{
    ULONG Full = sizeof(KSPROPERTY_DESCRIPTION) + sizeof(KSPROPERTY_MEMBERSHEADER) + sizeof(KSPROPERTY_STEPPING_LONG);
    PKSPROPERTY_DESCRIPTION Desc;

    if (Request->ValueSize >= sizeof(KSPROPERTY_DESCRIPTION))
    {
        Desc = (PKSPROPERTY_DESCRIPTION)Request->Value;
        Desc->AccessFlags = KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET;
        Desc->DescriptionSize = Ranged ? Full : sizeof(KSPROPERTY_DESCRIPTION);
        Desc->PropTypeSet.Set = KSPROPTYPESETID_General;
        Desc->PropTypeSet.Id = Ranged ? VT_I4 : VT_BOOL;
        Desc->PropTypeSet.Flags = 0;
        Desc->MembersListCount = Ranged ? 1 : 0;
        Desc->Reserved = 0;

        if (Ranged && Request->ValueSize >= Full)
        {
            PKSPROPERTY_MEMBERSHEADER Members = (PKSPROPERTY_MEMBERSHEADER)(Desc + 1);
            PKSPROPERTY_STEPPING_LONG Range = (PKSPROPERTY_STEPPING_LONG)(Members + 1);

            Members->MembersFlags = KSPROPERTY_MEMBER_STEPPEDRANGES;
            Members->MembersSize = sizeof(KSPROPERTY_STEPPING_LONG);
            Members->MembersCount = 1;
            Members->Flags = 0;
            Range->Bounds.SignedMinimum = Min;
            Range->Bounds.SignedMaximum = Max;
            Range->SteppingDelta = Step;
            Range->Reserved = 0;
            Request->ValueSize = Full;
        }
        else
        {
            Request->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
        }
        return STATUS_SUCCESS;
    }

    if (Request->ValueSize >= sizeof(ULONG))
    {
        *(PULONG)Request->Value = KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET;
        Request->ValueSize = sizeof(ULONG);
        return STATUS_SUCCESS;
    }
    return STATUS_BUFFER_TOO_SMALL;
}

static NTSTATUS NTAPI
TopoVolumeHandler(PPCPROPERTY_REQUEST Request)
{
    CMiniportTopology *That = (CMiniportTopology *)(PMINIPORTTOPOLOGY)Request->MajorTarget;
    LONG Min, Max, Step, Channel;

    if (Request->Node != TOPO_NODE_VOLUME)
        return STATUS_INVALID_PARAMETER;

    That->m_Codec->GetVolumeRange(&Min, &Max, &Step);
    if (Request->Verb & KSPROPERTY_TYPE_BASICSUPPORT)
        return TopoBasicSupport(Request, TRUE, Min, Max, Step);

    if (Request->InstanceSize < sizeof(LONG) || Request->ValueSize < sizeof(LONG))
        return STATUS_BUFFER_TOO_SMALL;
    Channel = *(PLONG)Request->Instance;

    /* mmixer counts channels by asking until one fails */
    if (Channel != 0 && Channel != 1 && !(Channel == -1 && (Request->Verb & KSPROPERTY_TYPE_SET)))
        return STATUS_INVALID_PARAMETER;

    if (Request->Verb & KSPROPERTY_TYPE_GET)
    {
        *(PLONG)Request->Value = That->m_Codec->GetVolume(Channel == 1);
        Request->ValueSize = sizeof(LONG);
        return STATUS_SUCCESS;
    }

    if (Request->Verb & KSPROPERTY_TYPE_SET)
    {
        LONG Level = *(PLONG)Request->Value;

        if (Level < Min)
            Level = Min;
        if (Level > Max)
            Level = Max;
        if (Channel == -1)
        {
            That->m_Codec->SetVolume(0, Level);
            That->m_Codec->SetVolume(1, Level);
        }
        else
        {
            That->m_Codec->SetVolume(Channel == 1, Level);
        }
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS NTAPI
TopoMuteHandler(PPCPROPERTY_REQUEST Request)
{
    CMiniportTopology *That = (CMiniportTopology *)(PMINIPORTTOPOLOGY)Request->MajorTarget;

    if (Request->Node != TOPO_NODE_MUTE)
        return STATUS_INVALID_PARAMETER;

    if (Request->Verb & KSPROPERTY_TYPE_BASICSUPPORT)
        return TopoBasicSupport(Request, FALSE, 0, 0, 0);

    if (Request->ValueSize < sizeof(BOOL))
        return STATUS_BUFFER_TOO_SMALL;

    if (Request->Verb & KSPROPERTY_TYPE_GET)
    {
        *(PBOOL)Request->Value = That->m_Codec->GetMute();
        Request->ValueSize = sizeof(BOOL);
        return STATUS_SUCCESS;
    }

    if (Request->Verb & KSPROPERTY_TYPE_SET)
    {
        That->m_Codec->SetMute(*(PBOOL)Request->Value != FALSE);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}
