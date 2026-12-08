/*
 * PROJECT:     NocturnalOS HD Audio codec driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Shared declarations
 * FILE:        drivers/wdm/audio/drivers/hdacodec/hdacodec.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#pragma once

#include <ntddk.h>
#include <portcls.h>
#include <stdunk.h>
#include <ksmedia.h>
#include <hdaudio.h>
#include <ntstrsafe.h>

/* defined in stdunk, the build turns the inline copies off */
PVOID __cdecl operator new(size_t Size, POOL_TYPE PoolType);
PVOID __cdecl operator new(size_t Size, POOL_TYPE PoolType, ULONG Tag);

#define HDA_TAG             'cadH'

#define HDA_TRACE(...)      DbgPrint("hdacodec: " __VA_ARGS__)

#define HDA_MAX_NODES       128
#define HDA_MAX_CONNS       32
#define HDA_MAX_PATH        6
#define HDA_MAX_OUTPUTS     8

/* 12-bit verbs */
#define HDA_GET_PARAM       0xF00
#define HDA_SET_CONN_SEL    0x701
#define HDA_GET_CONN_LIST   0xF02
#define HDA_SET_POWER       0x705
#define HDA_SET_STREAM_CH   0x706
#define HDA_SET_PIN_CTL     0x707
#define HDA_GET_PIN_SENSE   0xF09
#define HDA_EXEC_PIN_SENSE  0x709
#define HDA_SET_EAPD        0x70C
#define HDA_SET_GPIO_DATA   0x715
#define HDA_SET_GPIO_MASK   0x716
#define HDA_SET_GPIO_DIR    0x717
#define HDA_GET_SUBSYS      0xF20
#define HDA_GET_CONFIG      0xF1C
#define HDA_FUNC_RESET      0x7FF

/* 4-bit verbs, 16-bit payload */
#define HDA_SET_FORMAT      0x2
#define HDA_SET_AMP         0x3
#define HDA_SET_COEF        0x4
#define HDA_SET_COEF_INDEX  0x5
#define HDA_GET_COEF        0xC

/* parameters */
#define HDA_PAR_VENDOR      0x00
#define HDA_PAR_REVISION    0x02
#define HDA_PAR_SUBNODES    0x04
#define HDA_PAR_FG_TYPE     0x05
#define HDA_PAR_WCAPS       0x09
#define HDA_PAR_PCM         0x0A
#define HDA_PAR_PIN_CAPS    0x0C
#define HDA_PAR_AMP_IN      0x0D
#define HDA_PAR_CONN_LEN    0x0E
#define HDA_PAR_GPIO_CAPS   0x11
#define HDA_PAR_AMP_OUT     0x12

/* widget types */
#define HDA_WT_DAC          0
#define HDA_WT_ADC          1
#define HDA_WT_MIXER        2
#define HDA_WT_SELECTOR     3
#define HDA_WT_PIN          4

#define HDA_WCAP_STEREO     0x001
#define HDA_WCAP_IN_AMP     0x002
#define HDA_WCAP_OUT_AMP    0x004
#define HDA_WCAP_AMP_OVRD   0x008
#define HDA_WCAP_CONN_LIST  0x100
#define HDA_WCAP_DIGITAL    0x200
#define HDA_WCAP_POWER      0x400

#define HDA_PINCAP_TRIGGER  0x00000002
#define HDA_PINCAP_PRESENCE 0x00000004
#define HDA_PINCAP_HP_DRIVE 0x00000008
#define HDA_PINCAP_OUT      0x00000010
#define HDA_PINCAP_EAPD     0x00010000

#define HDA_PINCTL_HP       0x80
#define HDA_PINCTL_OUT      0x40

/* default configuration */
#define HDA_CFG_PORT(c)     (((c) >> 30) & 3)
#define HDA_CFG_DEVICE(c)   (((c) >> 20) & 0xF)
#define HDA_CFG_NO_DETECT   0x100
#define HDA_PORT_JACK       0
#define HDA_PORT_NONE       1
#define HDA_DEV_LINE_OUT    0
#define HDA_DEV_SPEAKER     1
#define HDA_DEV_HP_OUT      2

#define HDA_AMP_OFFSET(c)   ((c) & 0x7F)
#define HDA_AMP_STEPS(c)    (((c) >> 8) & 0x7F)
#define HDA_AMP_STEPSIZE(c) (((c) >> 16) & 0x7F)
#define HDA_AMP_MUTE_CAP    0x80000000

typedef struct _HDA_WIDGET
{
    ULONG Caps;
    ULONG PinCaps;
    ULONG Config;
    ULONG AmpInCaps;
    ULONG AmpOutCaps;
    UCHAR Type;
    UCHAR NumConns;
    UCHAR Conns[HDA_MAX_CONNS];
} HDA_WIDGET, *PHDA_WIDGET;

/* Nodes[0] is the pin, Nodes[Count - 1] the DAC, Index[i] picks Nodes[i + 1] */
typedef struct _HDA_PATH
{
    UCHAR Count;
    UCHAR Nodes[HDA_MAX_PATH];
    UCHAR Index[HDA_MAX_PATH];
} HDA_PATH, *PHDA_PATH;

typedef struct _HDA_OUTPUT
{
    UCHAR Pin;
    UCHAR Device;
    UCHAR PinCtl;
    BOOLEAN Detect;
    BOOLEAN Present;
    HDA_PATH Path;
} HDA_OUTPUT, *PHDA_OUTPUT;

/* amp that carries the volume of one output path */
typedef struct _HDA_VOLUME
{
    UCHAR Node;
    ULONG Caps;
} HDA_VOLUME, *PHDA_VOLUME;

DEFINE_GUID(IID_IHdaCodec, 0x5f7a4c21, 0x2b1e, 0x4d8e, 0x9c, 0x6a, 0x41, 0x0e, 0x7d, 0x2a, 0x93, 0x5b);

class CHdaCodec : public IAdapterPowerManagement, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CHdaCodec);
    ~CHdaCodec();

    IMP_IAdapterPowerManagement;

    NTSTATUS Init(PDEVICE_OBJECT Fdo, PDEVICE_OBJECT Pdo);

    /* verbs */
    ULONG Verb(UCHAR Nid, ULONG Verb, UCHAR Payload);
    ULONG Verb4(UCHAR Nid, ULONG Verb, USHORT Payload);
    ULONG Param(UCHAR Nid, UCHAR Id) { return Verb(Nid, HDA_GET_PARAM, Id); }

    /* stream */
    NTSTATUS AllocRender(PHDAUDIO_STREAM_FORMAT Format, PHANDLE Handle, PUSHORT ConvFormat);
    NTSTATUS ChangeFormat(HANDLE Handle, PHDAUDIO_STREAM_FORMAT Format, PUSHORT ConvFormat);
    VOID FreeRender(HANDLE Handle);
    NTSTATUS AllocBuffer(HANDLE Handle, SIZE_T Size, PMDL *Mdl, PSIZE_T Allocated, PUCHAR StreamId);
    VOID FreeBuffer(HANDLE Handle);
    NTSTATUS SetDmaState(HANDLE Handle, HDAUDIO_STREAM_STATE State);
    PULONG LinkPosition(HANDLE Handle);
    VOID ConnectDacs(UCHAR StreamId, USHORT ConvFormat);
    VOID DisconnectDacs();

    /* mixer */
    VOID GetVolumeRange(PLONG Min, PLONG Max, PLONG Step);
    VOID SetVolume(LONG Channel, LONG Level);
    LONG GetVolume(LONG Channel) { return m_Volume[Channel ? 1 : 0]; }
    VOID SetMute(BOOLEAN Mute);
    BOOLEAN GetMute() { return m_Mute; }

    BOOLEAN SupportsRate(ULONG Rate);

private:
    HDAUDIO_BUS_INTERFACE m_Bus;
    BOOLEAN m_HaveBus;
    PDEVICE_OBJECT m_Fdo;
    UCHAR m_Cad;
    UCHAR m_Afg;
    UCHAR m_First;
    UCHAR m_Count;
    ULONG m_VendorId;
    ULONG m_SubsysId;
    ULONG m_AfgAmpIn;
    ULONG m_AfgAmpOut;
    ULONG m_AfgPcm;
    HDA_WIDGET m_W[HDA_MAX_NODES];

    HDA_OUTPUT m_Out[HDA_MAX_OUTPUTS];
    ULONG m_NumOut;
    HDA_VOLUME m_Vol[HDA_MAX_OUTPUTS];
    ULONG m_NumVol;
    UCHAR m_Dacs[HDA_MAX_OUTPUTS];
    ULONG m_NumDacs;
    UCHAR m_StreamId;
    USHORT m_ConvFormat;
    LONG m_Volume[2];
    BOOLEAN m_Mute;
    UCHAR m_HpPresent;

    KMUTEX m_Lock;
    PKTHREAD m_JackThread;
    KEVENT m_StopJack;
    DEVICE_POWER_STATE m_Power;

    NTSTATUS QueryBus(PDEVICE_OBJECT Pdo);
    USHORT CoefRead(UCHAR Nid, USHORT Index);
    VOID CoefWrite(UCHAR Nid, USHORT Index, USHORT Value);
    VOID CoefUpdate(UCHAR Nid, USHORT Index, USHORT Mask, USHORT Bits);
    ULONG AmpCaps(UCHAR Nid, BOOLEAN Out);
    VOID SetAmp(UCHAR Nid, BOOLEAN Out, UCHAR Index, BOOLEAN Mute, UCHAR Gain);
    VOID ScanWidgets();
    BOOLEAN FindPath(UCHAR Nid, PHDA_PATH Path, UCHAR Depth, UCHAR WantDac);
    VOID ScanOutputs();
    VOID SetupPath(PHDA_OUTPUT Out);
    VOID SetupCodec();
    VOID ApplyVolume();
    VOID RouteOutputs();
    VOID VendorFixups();
    static VOID NTAPI JackThread(PVOID Context);
};

typedef CHdaCodec *PHDACODEC;

NTSTATUS NTAPI CreateMiniportWave(PUNKNOWN *Unknown, REFCLSID ClassId, PUNKNOWN Outer, POOL_TYPE Pool);
NTSTATUS NTAPI CreateMiniportTopology(PUNKNOWN *Unknown, REFCLSID ClassId, PUNKNOWN Outer, POOL_TYPE Pool);

/* wave filter pins */
#define WAVE_PIN_RENDER     0
#define WAVE_PIN_BRIDGE     1

/* topology filter pins and nodes */
#define TOPO_PIN_WAVE       0
#define TOPO_PIN_SPEAKER    1
#define TOPO_NODE_VOLUME    0
#define TOPO_NODE_MUTE      1

#define HDA_DMA_BUFFER      0x4000
