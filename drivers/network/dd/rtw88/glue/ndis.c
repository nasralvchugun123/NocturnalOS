/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     NDIS 5.1 miniport: Ethernet frames up, 802.11 OIDs in
 * FILE:        drivers/network/dd/rtw88/glue/ndis.c
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include <ndis.h>
#include "rtwos.h"

NTSTATUS rtwc_start(void);
void rtwc_stop(void);

#define RTW_TAG         '28tR'
#define RTW_MAX_FRAME   1514
#define RTW_POLL_MS     10
#define RTW_LINK_SPEED  1440000     /* 144 Mbps in 100 bps units, HT20 2x2 */

typedef struct _RTW_ADAPTER
{
    NDIS_HANDLE Handle;
    NDIS_MINIPORT_INTERRUPT Interrupt;
    BOOLEAN InterruptRegistered;
    ULONG InterruptVector;
    ULONG InterruptLevel;
    BOOLEAN InterruptShared;
    USHORT InterruptFlags;
    NDIS_PHYSICAL_ADDRESS MmioPa;
    ULONG MmioLen;
    PVOID Mmio;
    USHORT LinkCtrl;
    PVOID Drv;
    BOOLEAN Started;
    UCHAR Mac[6];
    ULONG PacketFilter;
    ULONG Lookahead;
    volatile BOOLEAN Connected;
    volatile LONG DpcBusy;
    NDIS_MINIPORT_TIMER PollTimer;
    BOOLEAN TimerSet;
    ULONG64 TxOk, RxOk, TxErr;

    /* what OID_802_11_SSID should connect with */
    ULONG AuthMode;
    ULONG Encryption;
    UCHAR WantBssid[6];
    CHAR Passphrase[65];
    NDIS_802_11_SSID Ssid;
} RTW_ADAPTER, *PRTW_ADAPTER;

static const NDIS_OID SupportedOids[] =
{
    OID_GEN_SUPPORTED_LIST, OID_GEN_HARDWARE_STATUS, OID_GEN_MEDIA_SUPPORTED, OID_GEN_MEDIA_IN_USE,
    OID_GEN_PHYSICAL_MEDIUM, OID_GEN_MAXIMUM_LOOKAHEAD, OID_GEN_MAXIMUM_FRAME_SIZE, OID_GEN_LINK_SPEED,
    OID_GEN_TRANSMIT_BUFFER_SPACE, OID_GEN_RECEIVE_BUFFER_SPACE, OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE, OID_GEN_VENDOR_ID, OID_GEN_VENDOR_DESCRIPTION, OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_CURRENT_PACKET_FILTER, OID_GEN_CURRENT_LOOKAHEAD, OID_GEN_DRIVER_VERSION, OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_MAC_OPTIONS, OID_GEN_MEDIA_CONNECT_STATUS, OID_GEN_MAXIMUM_SEND_PACKETS, OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK, OID_GEN_XMIT_ERROR, OID_GEN_RCV_ERROR, OID_GEN_RCV_NO_BUFFER,
    OID_802_3_PERMANENT_ADDRESS, OID_802_3_CURRENT_ADDRESS, OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE, OID_802_3_RCV_ERROR_ALIGNMENT, OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS,
    OID_802_11_BSSID, OID_802_11_SSID, OID_802_11_INFRASTRUCTURE_MODE, OID_802_11_BSSID_LIST_SCAN,
    OID_802_11_BSSID_LIST, OID_802_11_AUTHENTICATION_MODE, OID_802_11_ENCRYPTION_STATUS,
    OID_802_11_DISASSOCIATE, OID_802_11_RSSI, OID_802_11_NETWORK_TYPE_IN_USE, OID_802_11_SUPPORTED_RATES,
    OID_802_11_CONFIGURATION,
    OID_NOCWLAN_SCAN, OID_NOCWLAN_BSS_LIST, OID_NOCWLAN_CONNECT, OID_NOCWLAN_DISCONNECT,
    OID_NOCWLAN_STATUS, OID_NOCWLAN_LOG,
};

/* ---------------------------------------------------------------- services for the rtw88 side */

int rtwos_dma_alloc(void *os, unsigned int size, RTWOS_DMA *dma)
{
    PRTW_ADAPTER a = os;
    NDIS_PHYSICAL_ADDRESS pa;
    PVOID va = NULL;

    NdisMAllocateSharedMemory(a->Handle, size, FALSE, &va, &pa);
    if (!va)
        return -1;
    if (pa.QuadPart + size > 0x100000000ULL) {
        /* the chip takes 32-bit addresses only */
        NdisMFreeSharedMemory(a->Handle, size, FALSE, va, pa);
        return -1;
    }
    NdisZeroMemory(va, size);
    dma->Va = va;
    dma->Pa = pa.QuadPart;
    dma->Size = size;
    return 0;
}

void rtwos_dma_free(void *os, RTWOS_DMA *dma)
{
    PRTW_ADAPTER a = os;
    NDIS_PHYSICAL_ADDRESS pa;

    if (!dma->Va)
        return;
    pa.QuadPart = dma->Pa;
    NdisMFreeSharedMemory(a->Handle, dma->Size, FALSE, dma->Va, pa);
    dma->Va = NULL;
}

void rtwos_indicate_rx(void *os, const unsigned char *frame, unsigned int len)
{
    PRTW_ADAPTER a = os;

    if (len < 14 || len > RTW_MAX_FRAME)
        return;
    a->RxOk++;
    NdisMEthIndicateReceive(a->Handle, (NDIS_HANDLE)a, (PVOID)frame, 14, (PVOID)(frame + 14), len - 14, len - 14);
    NdisMEthIndicateReceiveComplete(a->Handle);
}

void rtwos_link_state(void *os, int connected)
{
    PRTW_ADAPTER a = os;

    if (a->Connected == !!connected)
        return;
    a->Connected = !!connected;
    NdisMIndicateStatus(a->Handle, connected ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT, NULL, 0);
    NdisMIndicateStatusComplete(a->Handle);
}

void rtwos_send_resources(void *os)
{
    NdisMSendResourcesAvailable(((PRTW_ADAPTER)os)->Handle);
}

unsigned short rtwos_pci_link_ctrl(void *os)
{
    return ((PRTW_ADAPTER)os)->LinkCtrl;
}

/* ---------------------------------------------------------------- interrupt and poll */

static VOID NTAPI MiniportISR(PBOOLEAN Recognized, PBOOLEAN QueueDpc, NDIS_HANDLE Context)
{
    PRTW_ADAPTER a = Context;

    *Recognized = a->Started && rtwdrv_isr(a->Drv);
    *QueueDpc = *Recognized;
}

static void RunDpc(PRTW_ADAPTER a)
{
    /* the poll timer and the interrupt DPC must not run the rings at once */
    if (InterlockedCompareExchange(&a->DpcBusy, 1, 0))
        return;
    rtwdrv_dpc(a->Drv);
    InterlockedExchange(&a->DpcBusy, 0);
}

static VOID NTAPI MiniportHandleInterrupt(NDIS_HANDLE Context)
{
    PRTW_ADAPTER a = Context;

    if (a->Started)
        RunDpc(a);
}

/* catches what a lost or misrouted interrupt would leave in the rings */
static VOID NTAPI PollTimer(PVOID S1, PVOID Context, PVOID S2, PVOID S3)
{
    PRTW_ADAPTER a = Context;

    if (a->Started)
        RunDpc(a);
}

/* ---------------------------------------------------------------- send */

static NDIS_STATUS NTAPI MiniportSend(NDIS_HANDLE Context, PNDIS_PACKET Packet, UINT Flags)
{
    PRTW_ADAPTER a = Context;
    UCHAR frame[RTW_MAX_FRAME];
    PNDIS_BUFFER buffer;
    UINT total, copied = 0;
    int ret;

    NdisQueryPacket(Packet, NULL, NULL, &buffer, &total);
    if (total > sizeof(frame) || total < 14) {
        a->TxErr++;
        return NDIS_STATUS_FAILURE;
    }
    while (buffer) {
        PVOID va;
        UINT len;

        NdisQueryBufferSafe(buffer, &va, &len, NormalPagePriority);
        if (!va || copied + len > sizeof(frame)) {
            a->TxErr++;
            return NDIS_STATUS_FAILURE;
        }
        NdisMoveMemory(frame + copied, va, len);
        copied += len;
        NdisGetNextBuffer(buffer, &buffer);
    }

    if (!a->Connected)
        return NDIS_STATUS_SUCCESS;
    ret = rtwdrv_send(a->Drv, frame, copied);
    if (ret == -28)
        return NDIS_STATUS_RESOURCES;
    if (ret) {
        a->TxErr++;
        return NDIS_STATUS_FAILURE;
    }
    a->TxOk++;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI MiniportTransferData(PNDIS_PACKET Packet, PUINT BytesTransferred, NDIS_HANDLE Context,
                                              NDIS_HANDLE ReceiveContext, UINT ByteOffset, UINT BytesToTransfer)
{
    /* every indication carries the whole frame as look-ahead */
    *BytesTransferred = 0;
    return NDIS_STATUS_FAILURE;
}

/* ---------------------------------------------------------------- OIDs */

static void ConnectFromOids(PRTW_ADAPTER a)
{
    int auth = (a->AuthMode == Ndis802_11AuthModeWPA2PSK) ? RTWDRV_AUTH_WPA2PSK : RTWDRV_AUTH_OPEN;

    if (!a->Ssid.SsidLength) {
        rtwdrv_disconnect(a->Drv);
        return;
    }
    rtwdrv_connect(a->Drv, a->Ssid.Ssid, a->Ssid.SsidLength, a->WantBssid, auth, a->Passphrase);
}

static ULONG FillBssidList(PRTW_ADAPTER a, PUCHAR out, ULONG len, PULONG needed)
{
    RTWDRV_BSS bss[RTWDRV_MAX_BSS];
    PNDIS_802_11_BSSID_LIST list = (PNDIS_802_11_BSSID_LIST)out;
    ULONG entry = sizeof(NDIS_WLAN_BSSID);
    int n = rtwdrv_bss_list(a->Drv, bss, RTWDRV_MAX_BSS), i, j;

    *needed = FIELD_OFFSET(NDIS_802_11_BSSID_LIST, Bssid) + n * entry;
    if (len < *needed)
        return 0;

    NdisZeroMemory(out, *needed);
    list->NumberOfItems = n;
    for (i = 0; i < n; i++) {
        PNDIS_WLAN_BSSID e = (PNDIS_WLAN_BSSID)((PUCHAR)list->Bssid + i * entry);

        e->Length = entry;
        NdisMoveMemory(e->MacAddress, bss[i].Bssid, 6);
        e->Ssid.SsidLength = bss[i].SsidLen;
        NdisMoveMemory(e->Ssid.Ssid, bss[i].Ssid, bss[i].SsidLen);
        e->Privacy = bss[i].Privacy;
        e->Rssi = bss[i].Rssi;
        e->NetworkTypeInUse = bss[i].Channel > 14 ? Ndis802_11OFDM5 : Ndis802_11OFDM24;
        e->Configuration.Length = sizeof(e->Configuration);
        e->Configuration.BeaconPeriod = bss[i].BeaconInt;
        e->Configuration.DSConfig = bss[i].Channel > 14 ? (5000 + bss[i].Channel * 5) * 1000 :
                                    (bss[i].Channel == 14 ? 2484000 : (2407 + bss[i].Channel * 5) * 1000);
        e->InfrastructureMode = Ndis802_11Infrastructure;
        for (j = 0; j < bss[i].NumRates && j < NDIS_802_11_LENGTH_RATES; j++)
            e->SupportedRates[j] = bss[i].Rates[j];
    }
    return *needed;
}

static NDIS_STATUS NTAPI MiniportQueryInformation(NDIS_HANDLE Context, NDIS_OID Oid, PVOID Buffer, ULONG Length,
                                                  PULONG Written, PULONG Needed)
{
    PRTW_ADAPTER a = Context;
    union { ULONG u; USHORT s; ULONG64 q; NDIS_802_11_SSID ssid; UCHAR mac[6]; NDIS_802_11_CONFIGURATION cfg; } v;
    PVOID src = &v;
    ULONG size = sizeof(ULONG);
    RTWDRV_STATUS st;
    static const char desc[] = "Realtek RTL8822CE Wireless LAN";

    NdisZeroMemory(&v, sizeof(v));
    switch (Oid)
    {
        case OID_GEN_SUPPORTED_LIST: src = (PVOID)SupportedOids; size = sizeof(SupportedOids); break;
        case OID_GEN_HARDWARE_STATUS: v.u = NdisHardwareStatusReady; break;
        case OID_GEN_MEDIA_SUPPORTED:
        case OID_GEN_MEDIA_IN_USE: v.u = NdisMedium802_3; break;
        case OID_GEN_PHYSICAL_MEDIUM: v.u = NdisPhysicalMediumWirelessLan; break;
        case OID_GEN_MAXIMUM_LOOKAHEAD:
        case OID_GEN_CURRENT_LOOKAHEAD: v.u = RTW_MAX_FRAME - 14; break;
        case OID_GEN_MAXIMUM_FRAME_SIZE: v.u = RTW_MAX_FRAME - 14; break;
        case OID_GEN_MAXIMUM_TOTAL_SIZE:
        case OID_GEN_TRANSMIT_BLOCK_SIZE:
        case OID_GEN_RECEIVE_BLOCK_SIZE: v.u = RTW_MAX_FRAME; break;
        case OID_GEN_LINK_SPEED: v.u = RTW_LINK_SPEED; break;
        case OID_GEN_TRANSMIT_BUFFER_SPACE:
        case OID_GEN_RECEIVE_BUFFER_SPACE: v.u = 64 * RTW_MAX_FRAME; break;
        case OID_GEN_VENDOR_ID: v.u = 0x00e04c; break;
        case OID_GEN_VENDOR_DESCRIPTION: src = (PVOID)desc; size = sizeof(desc); break;
        case OID_GEN_VENDOR_DRIVER_VERSION: v.u = 0x00010000; break;
        case OID_GEN_DRIVER_VERSION: v.s = 0x0501; size = sizeof(USHORT); break;
        case OID_GEN_CURRENT_PACKET_FILTER: v.u = a->PacketFilter; break;
        case OID_GEN_MAC_OPTIONS:
            v.u = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | NDIS_MAC_OPTION_NO_LOOPBACK;
            break;
        case OID_GEN_MEDIA_CONNECT_STATUS: v.u = a->Connected ? NdisMediaStateConnected : NdisMediaStateDisconnected; break;
        case OID_GEN_MAXIMUM_SEND_PACKETS: v.u = 1; break;
        case OID_GEN_XMIT_OK: v.u = (ULONG)a->TxOk; break;
        case OID_GEN_RCV_OK: v.u = (ULONG)a->RxOk; break;
        case OID_GEN_XMIT_ERROR: v.u = (ULONG)a->TxErr; break;
        case OID_GEN_RCV_ERROR:
        case OID_GEN_RCV_NO_BUFFER:
        case OID_802_3_RCV_ERROR_ALIGNMENT:
        case OID_802_3_XMIT_ONE_COLLISION:
        case OID_802_3_XMIT_MORE_COLLISIONS: v.u = 0; break;
        case OID_802_3_PERMANENT_ADDRESS:
        case OID_802_3_CURRENT_ADDRESS: NdisMoveMemory(v.mac, a->Mac, 6); size = 6; break;
        case OID_802_3_MAXIMUM_LIST_SIZE: v.u = 32; break;

        case OID_802_11_BSSID:
            rtwdrv_status(a->Drv, &st);
            if (st.State != RTWDRV_STATE_CONNECTED)
                return NDIS_STATUS_ADAPTER_NOT_READY;
            NdisMoveMemory(v.mac, st.Bssid, 6);
            size = 6;
            break;
        case OID_802_11_SSID:
            rtwdrv_status(a->Drv, &st);
            v.ssid.SsidLength = st.SsidLen;
            NdisMoveMemory(v.ssid.Ssid, st.Ssid, st.SsidLen);
            size = sizeof(NDIS_802_11_SSID);
            break;
        case OID_802_11_INFRASTRUCTURE_MODE: v.u = Ndis802_11Infrastructure; break;
        case OID_802_11_AUTHENTICATION_MODE: v.u = a->AuthMode; break;
        case OID_802_11_ENCRYPTION_STATUS: v.u = a->Encryption; break;
        case OID_802_11_NETWORK_TYPE_IN_USE:
            rtwdrv_status(a->Drv, &st);
            v.u = st.Channel > 14 ? Ndis802_11OFDM5 : Ndis802_11OFDM24;
            break;
        case OID_802_11_RSSI:
            rtwdrv_status(a->Drv, &st);
            v.u = (ULONG)(LONG)st.Rssi;
            break;
        case OID_802_11_CONFIGURATION:
            rtwdrv_status(a->Drv, &st);
            v.cfg.Length = sizeof(v.cfg);
            v.cfg.DSConfig = st.Channel > 14 ? (5000 + st.Channel * 5) * 1000 : (2407 + st.Channel * 5) * 1000;
            size = sizeof(v.cfg);
            break;
        case OID_802_11_SUPPORTED_RATES:
        {
            static const UCHAR rates[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };

            src = (PVOID)rates;
            size = sizeof(rates);
            break;
        }
        case OID_802_11_BSSID_LIST:
            if (!FillBssidList(a, Buffer, Length, Needed)) {
                *Written = 0;
                return NDIS_STATUS_INVALID_LENGTH;
            }
            *Written = *Needed;
            return NDIS_STATUS_SUCCESS;

        case OID_NOCWLAN_BSS_LIST:
        {
            NOCWLAN_BSS_LIST *list = Buffer;
            ULONG max;

            *Needed = FIELD_OFFSET(NOCWLAN_BSS_LIST, Bss) + NOCWLAN_MAX_BSS * sizeof(NOCWLAN_BSS);
            if (Length < FIELD_OFFSET(NOCWLAN_BSS_LIST, Bss))
                return NDIS_STATUS_INVALID_LENGTH;
            max = (Length - FIELD_OFFSET(NOCWLAN_BSS_LIST, Bss)) / sizeof(NOCWLAN_BSS);
            list->Count = rtwdrv_bss_list(a->Drv, list->Bss, (int)min(max, NOCWLAN_MAX_BSS));
            *Written = FIELD_OFFSET(NOCWLAN_BSS_LIST, Bss) + list->Count * sizeof(NOCWLAN_BSS);
            return NDIS_STATUS_SUCCESS;
        }
        case OID_NOCWLAN_STATUS:
            *Needed = sizeof(NOCWLAN_STATUS);
            if (Length < sizeof(NOCWLAN_STATUS))
                return NDIS_STATUS_INVALID_LENGTH;
            rtwdrv_status(a->Drv, Buffer);
            *Written = sizeof(NOCWLAN_STATUS);
            return NDIS_STATUS_SUCCESS;
        case OID_NOCWLAN_LOG:
            *Written = rtwc_log_read(Buffer, Length);
            *Needed = 16384;
            return NDIS_STATUS_SUCCESS;

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    *Needed = size;
    if (Length < size) {
        *Written = 0;
        return NDIS_STATUS_INVALID_LENGTH;
    }
    NdisMoveMemory(Buffer, src, size);
    *Written = size;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS NTAPI MiniportSetInformation(NDIS_HANDLE Context, NDIS_OID Oid, PVOID Buffer, ULONG Length,
                                                PULONG Read, PULONG Needed)
{
    PRTW_ADAPTER a = Context;

    *Read = Length;
    *Needed = 0;
    switch (Oid)
    {
        case OID_GEN_CURRENT_PACKET_FILTER:
            if (Length < sizeof(ULONG))
                return NDIS_STATUS_INVALID_LENGTH;
            a->PacketFilter = *(PULONG)Buffer;
            return NDIS_STATUS_SUCCESS;
        case OID_GEN_CURRENT_LOOKAHEAD:
            if (Length < sizeof(ULONG))
                return NDIS_STATUS_INVALID_LENGTH;
            a->Lookahead = *(PULONG)Buffer;
            return NDIS_STATUS_SUCCESS;
        case OID_802_3_MULTICAST_LIST:
            return NDIS_STATUS_SUCCESS;

        case OID_802_11_BSSID_LIST_SCAN:
        case OID_NOCWLAN_SCAN:
            return rtwdrv_scan(a->Drv) ? NDIS_STATUS_ADAPTER_NOT_READY : NDIS_STATUS_SUCCESS;
        case OID_802_11_INFRASTRUCTURE_MODE:
            if (Length < sizeof(ULONG))
                return NDIS_STATUS_INVALID_LENGTH;
            return *(PULONG)Buffer == Ndis802_11Infrastructure ? NDIS_STATUS_SUCCESS : NDIS_STATUS_NOT_SUPPORTED;
        case OID_802_11_AUTHENTICATION_MODE:
            if (Length < sizeof(ULONG))
                return NDIS_STATUS_INVALID_LENGTH;
            if (*(PULONG)Buffer != Ndis802_11AuthModeOpen && *(PULONG)Buffer != Ndis802_11AuthModeWPA2PSK)
                return NDIS_STATUS_NOT_SUPPORTED;
            a->AuthMode = *(PULONG)Buffer;
            return NDIS_STATUS_SUCCESS;
        case OID_802_11_ENCRYPTION_STATUS:
            if (Length < sizeof(ULONG))
                return NDIS_STATUS_INVALID_LENGTH;
            a->Encryption = *(PULONG)Buffer;
            return NDIS_STATUS_SUCCESS;
        case OID_802_11_BSSID:
            if (Length < 6)
                return NDIS_STATUS_INVALID_LENGTH;
            NdisMoveMemory(a->WantBssid, Buffer, 6);
            return NDIS_STATUS_SUCCESS;
        case OID_802_11_SSID:
            if (Length < sizeof(NDIS_802_11_SSID) - NDIS_802_11_LENGTH_SSID)
                return NDIS_STATUS_INVALID_LENGTH;
            NdisMoveMemory(&a->Ssid, Buffer, min(Length, sizeof(a->Ssid)));
            if (a->Ssid.SsidLength > NDIS_802_11_LENGTH_SSID)
                return NDIS_STATUS_INVALID_DATA;
            ConnectFromOids(a);
            return NDIS_STATUS_SUCCESS;
        case OID_802_11_DISASSOCIATE:
        case OID_NOCWLAN_DISCONNECT:
            rtwdrv_disconnect(a->Drv);
            return NDIS_STATUS_SUCCESS;

        case OID_NOCWLAN_CONNECT:
        {
            NOCWLAN_CONNECT *c = Buffer;

            if (Length < sizeof(NOCWLAN_CONNECT))
                return NDIS_STATUS_INVALID_LENGTH;
            c->Passphrase[64] = 0;
            return rtwdrv_connect(a->Drv, c->Ssid, c->SsidLen, c->Bssid, (int)c->Auth, c->Passphrase) ?
                   NDIS_STATUS_INVALID_DATA : NDIS_STATUS_SUCCESS;
        }

        default:
            *Read = 0;
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

/* ---------------------------------------------------------------- init / halt */

static USHORT ReadLinkCtrl(PRTW_ADAPTER a)
{
    UCHAR cap = 0, id = 0, next = 0;
    USHORT ctrl = 0;
    int guard = 48;

    NdisReadPciSlotInformation(a->Handle, 0, 0x34, &cap, 1);
    while (cap && guard--) {
        NdisReadPciSlotInformation(a->Handle, 0, cap, &id, 1);
        NdisReadPciSlotInformation(a->Handle, 0, cap + 1, &next, 1);
        if (id == 0x10) {
            NdisReadPciSlotInformation(a->Handle, 0, cap + 0x10, &ctrl, 2);
            return ctrl;
        }
        cap = next;
    }
    return 0;
}

static VOID NTAPI MiniportHalt(NDIS_HANDLE Context)
{
    PRTW_ADAPTER a = Context;
    BOOLEAN cancelled;

    if (a->TimerSet)
        NdisMCancelTimer(&a->PollTimer, &cancelled);
    if (a->Drv && a->Started) {
        a->Started = FALSE;
        rtwdrv_stop(a->Drv);
    }
    if (a->InterruptRegistered)
        NdisMDeregisterInterrupt(&a->Interrupt);
    if (a->Drv)
        rtwdrv_destroy(a->Drv);
    if (a->Mmio)
        NdisMUnmapIoSpace(a->Handle, a->Mmio, a->MmioLen);
    NdisFreeMemory(a, sizeof(*a), 0);
}

static NDIS_STATUS NTAPI MiniportInitialize(PNDIS_STATUS OpenErrorStatus, PUINT SelectedMediumIndex,
                                            PNDIS_MEDIUM MediumArray, UINT MediumArraySize,
                                            NDIS_HANDLE Handle, NDIS_HANDLE WrapperConfigurationContext)
{
    PNDIS_RESOURCE_LIST res = NULL;
    PRTW_ADAPTER a = NULL;
    NDIS_STATUS status;
    UINT res_size = 0, i;
    USHORT cmd;

    for (i = 0; i < MediumArraySize && MediumArray[i] != NdisMedium802_3; i++);
    if (i == MediumArraySize)
        return NDIS_STATUS_UNSUPPORTED_MEDIA;
    *SelectedMediumIndex = i;

    if (!NT_SUCCESS(rtwc_start()))
        return NDIS_STATUS_RESOURCES;

    status = NdisAllocateMemoryWithTag((PVOID *)&a, sizeof(*a), RTW_TAG);
    if (status != NDIS_STATUS_SUCCESS)
        return NDIS_STATUS_RESOURCES;
    NdisZeroMemory(a, sizeof(*a));
    a->Handle = Handle;
    a->AuthMode = Ndis802_11AuthModeOpen;
    a->Encryption = Ndis802_11EncryptionDisabled;

    NdisMSetAttributesEx(Handle, a, 0, NDIS_ATTRIBUTE_BUS_MASTER, NdisInterfacePci);

    NdisMQueryAdapterResources(&status, WrapperConfigurationContext, NULL, &res_size);
    status = NdisAllocateMemoryWithTag((PVOID *)&res, res_size, RTW_TAG);
    if (status != NDIS_STATUS_SUCCESS)
        goto fail;
    NdisMQueryAdapterResources(&status, WrapperConfigurationContext, res, &res_size);
    if (status != NDIS_STATUS_SUCCESS)
        goto fail;

    for (i = 0; i < res->Count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &res->PartialDescriptors[i];

        if (d->Type == CmResourceTypeMemory && d->u.Memory.Length > a->MmioLen) {
            a->MmioPa = d->u.Memory.Start;
            a->MmioLen = d->u.Memory.Length;
        } else if (d->Type == CmResourceTypeInterrupt) {
            a->InterruptVector = d->u.Interrupt.Vector;
            a->InterruptLevel = d->u.Interrupt.Level;
            a->InterruptShared = d->ShareDisposition == CmResourceShareShared;
            a->InterruptFlags = d->Flags;
        }
    }
    NdisFreeMemory(res, res_size, 0);
    res = NULL;
    if (!a->MmioLen) {
        rtwc_log(0, "rtw88: no register BAR\n");
        status = NDIS_STATUS_RESOURCES;
        goto fail;
    }
    rtwc_log(0, "rtw88: BAR %I64x len %lx\n", a->MmioPa.QuadPart, a->MmioLen);
    /* the register window is 64 KB; some PCI resource lists report less */
    if (a->MmioLen < 0x10000)
        a->MmioLen = 0x10000;

    /* firmware may leave bus mastering off */
    NdisReadPciSlotInformation(Handle, 0, 4, &cmd, 2);
    cmd |= 0x6;
    NdisWritePciSlotInformation(Handle, 0, 4, &cmd, 2);
    a->LinkCtrl = ReadLinkCtrl(a);

    status = NdisMInitializeScatterGatherDma(Handle, FALSE, 16384);
    if (status != NDIS_STATUS_SUCCESS)
        goto fail;
    status = NdisMMapIoSpace(&a->Mmio, Handle, a->MmioPa, a->MmioLen);
    if (status != NDIS_STATUS_SUCCESS)
        goto fail;

    a->Drv = rtwdrv_create(a, a->Mmio);
    if (!a->Drv) {
        status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto fail;
    }
    rtwdrv_get_mac(a->Drv, a->Mac);

    if (a->InterruptVector || a->InterruptLevel) {
        status = NdisMRegisterInterrupt(&a->Interrupt, Handle, a->InterruptVector, a->InterruptLevel, TRUE,
                                        a->InterruptShared,
                                        (a->InterruptFlags & CM_RESOURCE_INTERRUPT_LATCHED) ?
                                        NdisInterruptLatched : NdisInterruptLevelSensitive);
        if (status == NDIS_STATUS_SUCCESS)
            a->InterruptRegistered = TRUE;
        else
            rtwc_log(1, "rtw88: no interrupt (%lx), running on the poll timer\n", status);
    }

    if (rtwdrv_start(a->Drv)) {
        status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto fail;
    }
    a->Started = TRUE;

    NdisMInitializeTimer(&a->PollTimer, Handle, PollTimer, a);
    NdisMSetPeriodicTimer(&a->PollTimer, RTW_POLL_MS);
    a->TimerSet = TRUE;
    return NDIS_STATUS_SUCCESS;

fail:
    if (res)
        NdisFreeMemory(res, res_size, 0);
    MiniportHalt(a);
    return status;
}

static NDIS_STATUS NTAPI MiniportReset(PBOOLEAN AddressingReset, NDIS_HANDLE Context)
{
    *AddressingReset = FALSE;
    return NDIS_STATUS_SUCCESS;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_CHARACTERISTICS ch;
    NDIS_HANDLE wrapper;
    NDIS_STATUS status;

    NdisZeroMemory(&ch, sizeof(ch));
    ch.MajorNdisVersion = NDIS_MINIPORT_MAJOR_VERSION;
    ch.MinorNdisVersion = NDIS_MINIPORT_MINOR_VERSION;
    ch.HaltHandler = MiniportHalt;
    ch.HandleInterruptHandler = MiniportHandleInterrupt;
    ch.InitializeHandler = MiniportInitialize;
    ch.ISRHandler = MiniportISR;
    ch.QueryInformationHandler = MiniportQueryInformation;
    ch.ResetHandler = MiniportReset;
    ch.SendHandler = MiniportSend;
    ch.SetInformationHandler = MiniportSetInformation;
    ch.TransferDataHandler = MiniportTransferData;

    NdisMInitializeWrapper(&wrapper, DriverObject, RegistryPath, NULL);
    if (!wrapper)
        return NDIS_STATUS_FAILURE;
    status = NdisMRegisterMiniport(wrapper, &ch, sizeof(ch));
    if (status != NDIS_STATUS_SUCCESS) {
        NdisTerminateWrapper(wrapper, NULL);
        return NDIS_STATUS_FAILURE;
    }
    return NDIS_STATUS_SUCCESS;
}
