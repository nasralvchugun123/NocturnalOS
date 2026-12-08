/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boundary between the Linux-side core and the NDIS side
 * FILE:        drivers/network/dd/rtw88/glue/rtwos.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* Plain C only: included by both the rtw88 side and the NDIS side. */
#ifndef _RTWOS_H_
#define _RTWOS_H_

typedef struct _RTWOS_DMA
{
    void *Va;
    unsigned long long Pa;
    unsigned int Size;
} RTWOS_DMA;

#include <nocwlan.h>

#define RTWDRV_MAX_BSS          NOCWLAN_MAX_BSS
#define RTWDRV_AUTH_OPEN        NOCWLAN_AUTH_OPEN
#define RTWDRV_AUTH_WPA2PSK     NOCWLAN_AUTH_WPA2PSK
#define RTWDRV_STATE_IDLE       NOCWLAN_STATE_IDLE
#define RTWDRV_STATE_SCANNING   NOCWLAN_STATE_SCANNING
#define RTWDRV_STATE_JOINING    NOCWLAN_STATE_JOINING
#define RTWDRV_STATE_HANDSHAKE  NOCWLAN_STATE_HANDSHAKE
#define RTWDRV_STATE_CONNECTED  NOCWLAN_STATE_CONNECTED
#define RTWDRV_STATE_FAILED     NOCWLAN_STATE_FAILED

typedef NOCWLAN_BSS RTWDRV_BSS;
typedef NOCWLAN_STATUS RTWDRV_STATUS;

/* provided by the NDIS side */
int rtwos_dma_alloc(void *Os, unsigned int Size, RTWOS_DMA *Dma);
void rtwos_dma_free(void *Os, RTWOS_DMA *Dma);
void rtwos_indicate_rx(void *Os, const unsigned char *Frame, unsigned int Len);
void rtwos_link_state(void *Os, int Connected);
void rtwos_send_resources(void *Os);
unsigned short rtwos_pci_link_ctrl(void *Os);

/* provided by the rtw88 side */
void *rtwdrv_create(void *Os, void *Mmio);
int rtwdrv_start(void *Drv);
void rtwdrv_stop(void *Drv);
void rtwdrv_destroy(void *Drv);
int rtwdrv_isr(void *Drv);
void rtwdrv_dpc(void *Drv);
int rtwdrv_send(void *Drv, const unsigned char *Frame, unsigned int Len);
void rtwdrv_get_mac(void *Drv, unsigned char *Mac);
int rtwdrv_scan(void *Drv);
int rtwdrv_bss_list(void *Drv, RTWDRV_BSS *Out, int Max);
int rtwdrv_connect(void *Drv, const unsigned char *Ssid, unsigned int SsidLen, const unsigned char *Bssid,
                   int Auth, const char *Passphrase);
void rtwdrv_disconnect(void *Drv);
void rtwdrv_status(void *Drv, RTWDRV_STATUS *Status);

/* driver log ring, shared by both sides */
void rtwc_log(int Level, const char *Fmt, ...);
unsigned int rtwc_log_read(char *Buf, unsigned int Size);

#endif
