/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Glue declarations on the rtw88 side
 * FILE:        drivers/network/dd/rtw88/glue/rtwglue.h
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#ifndef _RTWGLUE_H_
#define _RTWGLUE_H_

#include "rtwos.h"

struct rtwp_tx_data { u8 sn; };

struct rtwp_tx_ring {
    RTWOS_DMA desc;
    RTWOS_DMA *bufs;
    struct sk_buff **skbs;
    u32 len, wp, rp;
    u8 desc_size;
};

struct rtwp_rx_ring {
    RTWOS_DMA desc;
    RTWOS_DMA bufs[64];
    u32 wp, rp;
    u8 desc_size;
};

struct rtwg;

/* lives in rtw_dev->priv */
struct rtwp {
    void *os;
    u8 *mmio;
    struct rtwg *g;
    spinlock_t irq_lock;
    u32 irq_mask[4];
    bool irq_enabled;
    bool running;
    u16 rx_tag;
    DECLARE_BITMAP(tx_queued, RTK_MAX_TX_QUEUE_NUM);
    struct rtwp_tx_ring tx[RTK_MAX_TX_QUEUE_NUM];
    struct rtwp_rx_ring rx;
};

static inline struct rtwp *rtwp(struct rtw_dev *rtwdev) { return (struct rtwp *)rtwdev->priv; }

const struct rtw_hci_ops *rtwp_hci_ops(void);
int rtwp_init(struct rtw_dev *rtwdev);
void rtwp_deinit(struct rtw_dev *rtwdev);
int rtwp_isr(struct rtw_dev *rtwdev);
void rtwp_dpc(struct rtw_dev *rtwdev);
void rtwp_phy_cfg(struct rtw_dev *rtwdev);

/* wpa.c */
struct rtwg_wpa;
void wpa_pmk_from_passphrase(const char *pass, const u8 *ssid, size_t ssid_len, u8 *pmk);

#endif
