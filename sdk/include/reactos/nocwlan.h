/*
 * PROJECT:     NocturnalOS
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Private OIDs between NocturnalOS Wi-Fi drivers and the network UI
 * FILE:        sdk/include/reactos/nocwlan.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* Plain C types only, the driver side includes this next to Linux headers. */
#ifndef _NOCWLAN_H_
#define _NOCWLAN_H_

#define OID_NOCWLAN_SCAN        0xFF8822C1  /* set, no data: start a scan */
#define OID_NOCWLAN_BSS_LIST    0xFF8822C2  /* query: NOCWLAN_BSS_LIST */
#define OID_NOCWLAN_CONNECT     0xFF8822C3  /* set: NOCWLAN_CONNECT */
#define OID_NOCWLAN_DISCONNECT  0xFF8822C4  /* set, no data */
#define OID_NOCWLAN_STATUS      0xFF8822C5  /* query: NOCWLAN_STATUS */
#define OID_NOCWLAN_LOG         0xFF8822C6  /* query: driver log text */

#define NOCWLAN_AUTH_OPEN       0
#define NOCWLAN_AUTH_WPA2PSK    1

#define NOCWLAN_STATE_IDLE      0
#define NOCWLAN_STATE_SCANNING  1
#define NOCWLAN_STATE_JOINING   2
#define NOCWLAN_STATE_HANDSHAKE 3
#define NOCWLAN_STATE_CONNECTED 4
#define NOCWLAN_STATE_FAILED    5

#define NOCWLAN_MAX_BSS         48

typedef struct _NOCWLAN_BSS
{
    unsigned char Bssid[6];
    unsigned char SsidLen;
    unsigned char Ssid[32];
    unsigned char Channel;
    signed char Rssi;
    unsigned char Privacy;
    unsigned char Wpa2Psk;
    unsigned short BeaconInt;
    unsigned short Capability;
    unsigned char Rates[16];
    unsigned char NumRates;
    unsigned int AgeMs;
} NOCWLAN_BSS;

typedef struct _NOCWLAN_BSS_LIST
{
    unsigned int Count;
    NOCWLAN_BSS Bss[1];
} NOCWLAN_BSS_LIST;

typedef struct _NOCWLAN_CONNECT
{
    unsigned int SsidLen;
    unsigned char Ssid[32];
    unsigned char Bssid[6];         /* zero: any */
    unsigned int Auth;
    char Passphrase[65];            /* 8-63 characters, or 64 hex digits */
} NOCWLAN_CONNECT;

typedef struct _NOCWLAN_STATUS
{
    int State;
    unsigned char Bssid[6];
    unsigned char SsidLen;
    unsigned char Ssid[32];
    unsigned char Channel;
    signed char Rssi;
    char Reason[64];
} NOCWLAN_STATUS;

#endif
