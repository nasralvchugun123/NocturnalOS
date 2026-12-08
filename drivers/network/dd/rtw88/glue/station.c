/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Station mode in place of mac80211: scan, join, WPA2-PSK, data path
 * FILE:        drivers/network/dd/rtw88/glue/station.c
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

#include "main.h"
#include "reg.h"
#include "fw.h"
#include "tx.h"
#include "mac.h"
#include "sec.h"
#include "ps.h"
#include "debug.h"
#include "rtwglue.h"
#include "crypto.h"

extern const struct ieee80211_ops rtw_ops;
extern const struct rtw_chip_info rtw8822c_hw_spec;
void rtwc_random(void *buf, size_t len);

#define WLAN_EID_SSID           0
#define WLAN_EID_SUPP_RATES     1
#define WLAN_EID_DS_PARAMS      3
#define WLAN_EID_TIM            5
#define WLAN_EID_HT_CAP         45
#define WLAN_EID_RSN            48
#define WLAN_EID_EXT_SUPP_RATES 50
#define WLAN_EID_HT_OPERATION   61
#define WLAN_EID_VENDOR         221
#define WLAN_CAPABILITY_ESS     BIT(0)
#define WLAN_CAPABILITY_PRIVACY BIT(4)
#define WLAN_CAPABILITY_SHORT_PREAMBLE BIT(5)
#define WLAN_CAPABILITY_SHORT_SLOT BIT(10)

#define G_SCAN_DWELL_2G     60
#define G_SCAN_DWELL_5G     70
#define G_SCAN_DWELL_PASSIVE 110
#define G_BSS_EXPIRE_MS     60000
#define G_BEACON_LOSS_MS    8000

enum g_cmd { G_CMD_NONE, G_CMD_SCAN, G_CMD_CONNECT, G_CMD_DISCONNECT };

struct g_bss {
    RTWDRV_BSS pub;
    unsigned long seen;
    bool wmm;
    bool ht;
    u8 dtim;
    u8 ht_cap[26];
    u8 rsn_group;           /* group cipher suite type, 4 = CCMP */
};

struct rtwg {
    struct ieee80211_hw hw;
    struct wiphy wiphy;
    struct device dev;
    struct rtw_dev *rtwdev;
    void *os;

    struct ieee80211_vif *vif;
    struct ieee80211_sta *sta;
    spinlock_t lock;

    struct g_bss bss[RTWDRV_MAX_BSS];
    int nbss;
    struct g_bss cur;

    struct work_struct work;
    struct delayed_work monitor;
    struct sk_buff_head mlme_q;
    volatile int cmd;
    volatile int state;
    volatile bool port_open;
    volatile bool queue_stopped;
    char reason[64];

    u8 ssid[32];
    u8 ssid_len;
    u8 want_bssid[ETH_ALEN];
    bool have_want_bssid;
    int auth;
    u8 pmk[32];
    bool reconnect;
    int retries;

    u16 seq;
    unsigned long last_beacon;
    unsigned long assoc_time;
    struct ieee80211_channel *op_chan;

    struct ieee80211_key_conf ptk, gtk;
    bool ptk_set, gtk_set;
    u64 tx_pn;
    spinlock_t tx_lock;

    u8 anonce[32], snonce[32];
    u8 kck[16], kek[16], tk[16];
    u64 replay;
    bool replay_valid;
    int msg1_count;
    u8 rsn_ie[22];
    u8 rsn_ie_len;
};

static struct rtwg *hw_to_g(struct ieee80211_hw *hw) { return container_of(hw, struct rtwg, hw); }

static void g_reason(struct rtwg *g, const char *r)
{
    size_t n = strlen(r);

    if (n >= sizeof(g->reason))
        n = sizeof(g->reason) - 1;
    memcpy(g->reason, r, n);
    g->reason[n] = 0;
    rtwc_log(1, "rtw88: %s\n", r);
}

/* ---------------------------------------------------------------- mac80211 callbacks */

void ieee80211_iterate_active_interfaces_atomic(struct ieee80211_hw *hw, u32 flags,
        void (*iterator)(void *data, u8 *mac, struct ieee80211_vif *vif), void *data)
{
    struct rtwg *g = hw_to_g(hw);

    if (g->vif)
        iterator(data, g->vif->addr, g->vif);
}

void ieee80211_iterate_stations_atomic(struct ieee80211_hw *hw,
        void (*iterator)(void *data, struct ieee80211_sta *sta), void *data)
{
    struct rtwg *g = hw_to_g(hw);

    if (g->sta)
        iterator(data, g->sta);
}

struct ieee80211_sta *ieee80211_find_sta(struct ieee80211_vif *vif, const u8 *addr)
{
    struct rtw_dev *rtwdev;
    struct rtwg *g;

    if (!vif)
        return NULL;
    /* the vif is ours, so is the device behind it */
    rtwdev = *(struct rtw_dev **)((u8 *)vif - sizeof(void *));
    g = rtwp(rtwdev)->g;
    if (g->sta && ether_addr_equal(g->sta->addr, addr))
        return g->sta;
    return NULL;
}

struct ieee80211_sta *ieee80211_find_sta_by_ifaddr(struct ieee80211_hw *hw, const u8 *addr, const u8 *localaddr)
{
    struct rtwg *g = hw_to_g(hw);

    if (g->sta && ether_addr_equal(g->sta->addr, addr))
        return g->sta;
    return NULL;
}

void ieee80211_iter_keys(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
        void (*iter)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta,
                     struct ieee80211_key_conf *key, void *data), void *data)
{
    struct rtwg *g = hw_to_g(hw);

    if (g->ptk_set)
        iter(hw, g->vif, g->sta, &g->ptk, data);
    if (g->gtk_set)
        iter(hw, g->vif, NULL, &g->gtk, data);
}

void ieee80211_tx_status_irqsafe(struct ieee80211_hw *hw, struct sk_buff *skb)
{
    struct rtwg *g = hw_to_g(hw);

    dev_kfree_skb_any(skb);
    if (g->queue_stopped) {
        g->queue_stopped = false;
        rtwos_send_resources(g->os);
    }
}

void ieee80211_free_txskb(struct ieee80211_hw *hw, struct sk_buff *skb) { dev_kfree_skb_any(skb); }
void ieee80211_stop_queues(struct ieee80211_hw *hw) { hw_to_g(hw)->queue_stopped = true; }
void ieee80211_wake_queues(struct ieee80211_hw *hw) { rtwos_send_resources(hw_to_g(hw)->os); }
void ieee80211_stop_queue(struct ieee80211_hw *hw, int queue) { hw_to_g(hw)->queue_stopped = true; }
void ieee80211_wake_queue(struct ieee80211_hw *hw, int queue) { rtwos_send_resources(hw_to_g(hw)->os); }
void ieee80211_queue_work(struct ieee80211_hw *hw, struct work_struct *work) { rtwc_queue_work(work); }
void ieee80211_queue_delayed_work(struct ieee80211_hw *hw, struct delayed_work *dwork, unsigned long delay)
{ rtwc_queue_delayed_work(dwork, delay); }
struct sk_buff *ieee80211_tx_dequeue(struct ieee80211_hw *hw, struct ieee80211_txq *txq) { return NULL; }
void ieee80211_txq_get_depth(struct ieee80211_txq *txq, unsigned long *frame_cnt, unsigned long *byte_cnt)
{ if (frame_cnt) *frame_cnt = 0; if (byte_cnt) *byte_cnt = 0; }
int ieee80211_start_tx_ba_session(struct ieee80211_sta *sta, u16 tid, u16 timeout) { return -EOPNOTSUPP; }
void ieee80211_stop_tx_ba_cb_irqsafe(struct ieee80211_vif *vif, const u8 *ra, u16 tid) {}
void ieee80211_restart_hw(struct ieee80211_hw *hw) { rtwc_log(0, "rtw88: firmware asked for a restart\n"); }
void ieee80211_scan_completed(struct ieee80211_hw *hw, struct cfg80211_scan_info *info) {}
void ieee80211_cqm_rssi_notify(struct ieee80211_vif *vif, enum nl80211_cqm_rssi_threshold_event e, s32 rssi, gfp_t gfp) {}
struct sk_buff *ieee80211_proberesp_get(struct ieee80211_hw *hw, struct ieee80211_vif *vif) { return NULL; }
struct sk_buff *ieee80211_beacon_get_tim(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
        u16 *tim_offset, u16 *tim_length, unsigned int link_id) { return NULL; }

const u8 *cfg80211_find_ie(u8 eid, const u8 *ies, int len)
{
    while (len >= 2 && len >= 2 + ies[1]) {
        if (ies[0] == eid)
            return ies;
        len -= 2 + ies[1];
        ies += 2 + ies[1];
    }
    return NULL;
}

void ieee80211_request_smps(struct ieee80211_vif *vif, unsigned int link_id, enum ieee80211_smps_mode mode) {}

struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *wiphy)
{
    return &container_of(wiphy, struct rtwg, wiphy)->hw;
}

/* only the A-MSDU length estimate in fw.c uses this, in 100 kbps */
u32 cfg80211_calculate_bitrate(struct rate_info *rate)
{
    static const u16 ht20[8] = { 65, 130, 195, 260, 390, 520, 585, 650 };

    if (rate->flags & (RATE_INFO_FLAGS_MCS | RATE_INFO_FLAGS_VHT_MCS))
        return ht20[rate->mcs & 7] * (rate->nss ? rate->nss : 1) * (rate->bw >= 3 ? 2 : 1);
    return rate->legacy;
}

int cfg80211_get_ies_channel_number(const u8 *ie, size_t ielen, enum nl80211_band band)
{
    const u8 *ds = cfg80211_find_ie(WLAN_EID_DS_PARAMS, ie, (int)ielen);

    return ds && ds[1] >= 1 ? ds[2] : -1;
}

/* ---------------------------------------------------------------- frame builders */

static struct sk_buff *g_alloc_frame(struct rtwg *g, unsigned int len)
{
    struct sk_buff *skb = dev_alloc_skb(len + g->hw.extra_tx_headroom + 64);

    if (skb)
        skb_reserve(skb, g->hw.extra_tx_headroom + 32);
    return skb;
}

static void g_fill_hdr(struct ieee80211_hdr *h, u16 fc, const u8 *a1, const u8 *a2, const u8 *a3)
{
    memset(h, 0, 24);
    h->frame_control = fc;
    memcpy(h->addr1, a1, ETH_ALEN);
    memcpy(h->addr2, a2, ETH_ALEN);
    memcpy(h->addr3, a3, ETH_ALEN);
}

static u8 *g_put_ie(struct sk_buff *skb, u8 eid, const void *data, u8 len)
{
    u8 *p = skb_put(skb, 2 + len);

    p[0] = eid;
    p[1] = len;
    if (len)
        memcpy(p + 2, data, len);
    return p;
}

static void g_put_rates(struct sk_buff *skb, const u8 *rates, int n)
{
    g_put_ie(skb, WLAN_EID_SUPP_RATES, rates, (u8)min(n, 8));
    if (n > 8)
        g_put_ie(skb, WLAN_EID_EXT_SUPP_RATES, rates + 8, (u8)(n - 8));
}

static const u8 g_rates_2g[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6c };
static const u8 g_rates_5g[] = { 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };

struct sk_buff *ieee80211_probereq_get(struct ieee80211_hw *hw, const u8 *src_addr, const u8 *ssid,
        size_t ssid_len, size_t tailroom)
{
    struct rtwg *g = hw_to_g(hw);
    static const u8 bcast[ETH_ALEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    struct sk_buff *skb = g_alloc_frame(g, 24 + 2 + IEEE80211_MAX_SSID_LEN + tailroom);

    if (!skb)
        return NULL;
    g_fill_hdr(skb_put(skb, 24), IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ, bcast, src_addr, bcast);
    g_put_ie(skb, WLAN_EID_SSID, ssid, (u8)ssid_len);
    return skb;
}

struct sk_buff *ieee80211_nullfunc_get(struct ieee80211_hw *hw, struct ieee80211_vif *vif, int link_id, bool qos_ok)
{
    struct rtwg *g = hw_to_g(hw);
    struct sk_buff *skb = g_alloc_frame(g, 26);
    bool qos = qos_ok && g->sta && g->sta->wme;

    if (!skb)
        return NULL;
    g_fill_hdr(skb_put(skb, 24), IEEE80211_FTYPE_DATA | IEEE80211_FCTL_TODS |
               (qos ? IEEE80211_STYPE_QOS_NULLFUNC : IEEE80211_STYPE_NULLFUNC),
               vif->bss_conf.bssid, vif->addr, vif->bss_conf.bssid);
    if (qos)
        memset(skb_put(skb, 2), 0, 2);
    return skb;
}

struct sk_buff *ieee80211_pspoll_get(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
    struct rtwg *g = hw_to_g(hw);
    struct sk_buff *skb = g_alloc_frame(g, 16);
    u8 *p;

    if (!skb)
        return NULL;
    p = skb_put(skb, 16);
    put_unaligned_le16(IEEE80211_FTYPE_CTL | IEEE80211_STYPE_PSPOLL, p);
    put_unaligned_le16(vif->cfg.aid | 0xc000, p + 2);
    memcpy(p + 4, vif->bss_conf.bssid, ETH_ALEN);
    memcpy(p + 10, vif->addr, ETH_ALEN);
    return skb;
}

/* ---------------------------------------------------------------- tx */

static int g_tx(struct rtwg *g, struct sk_buff *skb, struct ieee80211_sta *sta,
                struct ieee80211_key_conf *key, u8 ac)
{
    struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
    struct ieee80211_tx_control control = { sta };

    memset(info, 0, sizeof(*info));
    info->band = g->rtwdev->hal.current_band_type == RTW_BAND_5G ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
    info->control.vif = g->vif;
    info->control.hw_key = key;
    skb->priority = 0;
    skb_set_queue_mapping(skb, ac);
    rtw_ops.tx(&g->hw, &control, skb);
    return 0;
}

static void g_tx_mgmt(struct rtwg *g, struct sk_buff *skb)
{
    g_tx(g, skb, NULL, NULL, IEEE80211_AC_VO);
}

static bool g_tx_room(struct rtwg *g)
{
    struct rtwp_tx_ring *r = &rtwp(g->rtwdev)->tx[RTW_TX_QUEUE_BE];
    u32 used = r->wp >= r->rp ? r->wp - r->rp : r->len - (r->rp - r->wp);

    return r->len - used > 2;
}

/* 802.3 payload to an 802.11 data frame to the AP; EAPOL can go before the port opens */
static int g_tx_data(struct rtwg *g, const u8 *da, const u8 *sa, u16 ethertype, const u8 *payload, u32 len)
{
    struct ieee80211_sta *sta = g->sta;
    struct ieee80211_key_conf *key = NULL;
    bool qos = sta && sta->wme;
    struct sk_buff *skb;
    u16 fc, seq;
    u8 *p;

    if (!sta)
        return -ENOTSUPP;
    if (!g_tx_room(g)) {
        g->queue_stopped = true;
        return -ENOSPC;
    }

    skb = g_alloc_frame(g, 26 + 8 + 8 + len);
    if (!skb)
        return -ENOMEM;

    fc = IEEE80211_FTYPE_DATA | IEEE80211_FCTL_TODS | (qos ? IEEE80211_STYPE_QOS_DATA : IEEE80211_STYPE_DATA);
    spin_lock(&g->tx_lock);
    if (g->ptk_set) {
        key = &g->ptk;
        fc |= IEEE80211_FCTL_PROTECTED;
    }
    seq = g->seq++;
    g_fill_hdr(skb_put(skb, 24), fc, g->cur.pub.Bssid, sa, da);
    ((struct ieee80211_hdr *)skb->data)->seq_ctrl = (u16)((seq & 0xfff) << 4);
    if (qos)
        memset(skb_put(skb, 2), 0, 2);
    if (key) {
        u64 pn = ++g->tx_pn;

        p = skb_put(skb, 8);
        p[0] = (u8)pn;
        p[1] = (u8)(pn >> 8);
        p[2] = 0;
        p[3] = 0x20 | (key->keyidx << 6);
        p[4] = (u8)(pn >> 16);
        p[5] = (u8)(pn >> 24);
        p[6] = (u8)(pn >> 32);
        p[7] = (u8)(pn >> 40);
    }
    spin_unlock(&g->tx_lock);

    p = skb_put(skb, 8);
    p[0] = 0xaa; p[1] = 0xaa; p[2] = 0x03; p[3] = 0; p[4] = 0; p[5] = 0;
    p[6] = (u8)(ethertype >> 8);
    p[7] = (u8)ethertype;
    skb_put_data(skb, payload, len);

    return g_tx(g, skb, sta, key, IEEE80211_AC_BE);
}

int rtwdrv_send(void *drv, const unsigned char *frame, unsigned int len)
{
    struct rtwg *g = drv;

    if (len < ETH_HLEN || !g->port_open)
        return -ENOTSUPP;
    return g_tx_data(g, frame, frame + 6, (u16)(frame[12] << 8 | frame[13]), frame + ETH_HLEN, len - ETH_HLEN);
}

/* ---------------------------------------------------------------- rx */

static void g_parse_ies(struct g_bss *b, const u8 *ies, int len)
{
    const u8 *e;

    b->pub.SsidLen = 0;
    b->pub.NumRates = 0;
    b->pub.Wpa2Psk = 0;
    b->wmm = false;
    b->ht = false;
    b->dtim = 1;

    while (len >= 2 && len >= 2 + ies[1]) {
        u8 id = ies[0], l = ies[1];
        const u8 *d = ies + 2;

        switch (id) {
        case WLAN_EID_SSID:
            b->pub.SsidLen = min_t(u8, l, 32);
            memcpy(b->pub.Ssid, d, b->pub.SsidLen);
            break;
        case WLAN_EID_SUPP_RATES:
        case WLAN_EID_EXT_SUPP_RATES:
            while (l-- && b->pub.NumRates < sizeof(b->pub.Rates))
                b->pub.Rates[b->pub.NumRates++] = *d++;
            break;
        case WLAN_EID_DS_PARAMS:
            if (l >= 1)
                b->pub.Channel = d[0];
            break;
        case WLAN_EID_TIM:
            if (l >= 2)
                b->dtim = d[1] ? d[1] : 1;
            break;
        case WLAN_EID_HT_CAP:
            if (l >= 26) {
                memcpy(b->ht_cap, d, 26);
                b->ht = true;
            }
            break;
        case WLAN_EID_HT_OPERATION:
            if (l >= 1)
                b->pub.Channel = d[0];
            break;
        case WLAN_EID_RSN:
            /* version 1, then the group suite, pairwise and AKM lists */
            if (l >= 8 && d[0] == 1) {
                int pc, ac, i;
                bool ccmp = false, psk = false;
                const u8 *q = d + 2;

                b->rsn_group = q[3];
                q += 4;
                if (q + 2 > d + l)
                    break;
                pc = q[0] | q[1] << 8;
                q += 2;
                for (i = 0; i < pc && q + 4 <= d + l; i++, q += 4)
                    if (q[0] == 0x00 && q[1] == 0x0f && q[2] == 0xac && q[3] == 4)
                        ccmp = true;
                if (q + 2 > d + l)
                    break;
                ac = q[0] | q[1] << 8;
                q += 2;
                for (i = 0; i < ac && q + 4 <= d + l; i++, q += 4)
                    if (q[0] == 0x00 && q[1] == 0x0f && q[2] == 0xac && q[3] == 2)
                        psk = true;
                b->pub.Wpa2Psk = ccmp && psk && b->rsn_group == 4;
            }
            break;
        case WLAN_EID_VENDOR:
            if (l >= 5 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xf2 && d[3] == 2)
                b->wmm = true;
            break;
        }
        len -= 2 + ies[1];
        ies += 2 + ies[1];
    }
}

static void g_bss_update(struct rtwg *g, struct sk_buff *skb, struct ieee80211_rx_status *st)
{
    struct ieee80211_mgmt *m = (void *)skb->data;
    unsigned long now = jiffies;
    struct g_bss *b = NULL;
    int i, oldest = 0;

    if (skb->len < offsetof(struct ieee80211_mgmt, u.beacon.variable))
        return;

    spin_lock(&g->lock);
    for (i = 0; i < g->nbss; i++) {
        if (ether_addr_equal(g->bss[i].pub.Bssid, m->bssid)) {
            b = &g->bss[i];
            break;
        }
        if (time_before(g->bss[i].seen, g->bss[oldest].seen))
            oldest = i;
    }
    if (!b) {
        b = g->nbss < RTWDRV_MAX_BSS ? &g->bss[g->nbss++] : &g->bss[oldest];
        memset(b, 0, sizeof(*b));
        memcpy(b->pub.Bssid, m->bssid, ETH_ALEN);
    }
    b->seen = now;
    b->pub.Rssi = st->signal;
    b->pub.Channel = (u8)ieee80211_frequency_to_channel(st->freq);
    b->pub.BeaconInt = m->u.beacon.beacon_int;
    b->pub.Capability = m->u.beacon.capab_info;
    b->pub.Privacy = (m->u.beacon.capab_info & WLAN_CAPABILITY_PRIVACY) != 0;
    g_parse_ies(b, m->u.beacon.variable, (int)(skb->len - offsetof(struct ieee80211_mgmt, u.beacon.variable)));
    spin_unlock(&g->lock);
}

static void g_rx_data(struct rtwg *g, struct sk_buff *skb, struct ieee80211_rx_status *st)
{
    struct ieee80211_hdr *h = (void *)skb->data;
    u16 fc = h->frame_control;
    u32 hdrlen = 24;
    u8 *p, eth[1600];
    u16 type;

    if (!g->sta || !ieee80211_has_fromds(fc) || ieee80211_has_tods(fc) ||
        !ether_addr_equal(h->addr2, g->cur.pub.Bssid))
        return;
    if (ieee80211_is_any_nullfunc(fc))
        return;
    if (ieee80211_is_data_qos(fc)) {
        /* A-MSDU is not taken apart */
        if (skb->data[24] & 0x80)
            return;
        hdrlen += 2;
        if (fc & IEEE80211_FCTL_ORDER)
            hdrlen += 4;
    }

    if (ieee80211_has_protected(fc)) {
        if (!(st->flag & RX_FLAG_DECRYPTED) || skb->len < hdrlen + 8 + 8)
            return;
        memmove(skb->data + 8, skb->data, hdrlen);
        skb_pull(skb, 8);
        skb_trim(skb, skb->len - 8);
        h = (void *)skb->data;
    }

    if (skb->len < hdrlen + 8)
        return;
    p = skb->data + hdrlen;
    if (!(p[0] == 0xaa && p[1] == 0xaa && p[2] == 0x03 && p[3] == 0 && p[4] == 0 && (p[5] == 0 || p[5] == 0xf8)))
        return;
    type = (u16)(p[6] << 8 | p[7]);
    p += 8;

    if (skb->len - hdrlen - 8 + ETH_HLEN > sizeof(eth))
        return;
    memcpy(eth, h->addr1, ETH_ALEN);
    memcpy(eth + 6, h->addr3, ETH_ALEN);
    eth[12] = (u8)(type >> 8);
    eth[13] = (u8)type;
    memcpy(eth + ETH_HLEN, p, skb->len - hdrlen - 8);

    if (type == ETH_P_PAE) {
        struct sk_buff *copy = dev_alloc_skb(skb->len);

        if (copy) {
            skb_put_data(copy, p, skb->len - hdrlen - 8);
            copy->protocol = ETH_P_PAE;
            skb_queue_tail(&g->mlme_q, copy);
            rtwc_queue_work(&g->work);
        }
        return;
    }

    if (g->port_open)
        rtwos_indicate_rx(g->os, eth, skb->len - hdrlen - 8 + ETH_HLEN);
}

void ieee80211_rx_irqsafe(struct ieee80211_hw *hw, struct sk_buff *skb)
{
    struct rtwg *g = hw_to_g(hw);
    struct ieee80211_rx_status st;
    struct ieee80211_hdr *h = (void *)skb->data;
    u16 fc, stype;

    memcpy(&st, skb->cb, sizeof(st));
    if ((st.flag & RX_FLAG_FAILED_FCS_CRC) || skb->len < 24 + FCS_LEN)
        goto drop;
    skb_trim(skb, skb->len - FCS_LEN);
    fc = h->frame_control;
    stype = fc & IEEE80211_FCTL_STYPE;

    if (ieee80211_is_mgmt(fc)) {
        if (stype == IEEE80211_STYPE_BEACON || stype == IEEE80211_STYPE_PROBE_RESP) {
            g_bss_update(g, skb, &st);
            if (g->sta && ether_addr_equal(h->addr3, g->cur.pub.Bssid)) {
                g->last_beacon = jiffies;
                g->cur.pub.Rssi = st.signal;
            }
            goto drop;
        }
        if (g->vif && ether_addr_equal(h->addr1, g->vif->addr) &&
            (stype == IEEE80211_STYPE_AUTH || stype == IEEE80211_STYPE_ASSOC_RESP ||
             stype == IEEE80211_STYPE_REASSOC_RESP || stype == IEEE80211_STYPE_DEAUTH ||
             stype == IEEE80211_STYPE_DISASSOC)) {
            skb->protocol = 0;
            skb_queue_tail(&g->mlme_q, skb);
            rtwc_queue_work(&g->work);
            return;
        }
        goto drop;
    }

    if (ieee80211_is_data(fc))
        g_rx_data(g, skb, &st);
drop:
    dev_kfree_skb_any(skb);
}

/* ---------------------------------------------------------------- channel and BSS helpers */

static struct ieee80211_channel *g_find_chan(struct rtwg *g, u8 ch)
{
    int b, i;

    for (b = 0; b < NUM_NL80211_BANDS; b++) {
        struct ieee80211_supported_band *sb = g->wiphy.bands[b];

        if (!sb)
            continue;
        for (i = 0; i < sb->n_channels; i++)
            if (sb->channels[i].hw_value == ch)
                return &sb->channels[i];
    }
    return NULL;
}

static void g_set_chan(struct rtwg *g, struct ieee80211_channel *c)
{
    g->hw.conf.chandef.chan = c;
    g->hw.conf.chandef.width = NL80211_CHAN_WIDTH_20;
    g->hw.conf.chandef.center_freq1 = c->center_freq;
    g->hw.conf.chandef.center_freq2 = 0;
    rtw_ops.config(&g->hw, 0, IEEE80211_CONF_CHANGE_CHANNEL);
}

static bool g_passive(struct ieee80211_channel *c)
{
    u8 ch = (u8)c->hw_value;

    return (c->flags & (IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR)) || (ch >= 52 && ch <= 144) || ch == 14;
}

static struct sk_buff *g_mlme_wait(struct rtwg *g, u16 stype, unsigned int ms)
{
    unsigned long end = jiffies + msecs_to_jiffies(ms);
    struct sk_buff *skb;

    do {
        while ((skb = skb_dequeue(&g->mlme_q))) {
            struct ieee80211_hdr *h = (void *)skb->data;

            if (skb->protocol == 0 && (h->frame_control & IEEE80211_FCTL_STYPE) == stype &&
                ether_addr_equal(h->addr2, g->cur.pub.Bssid))
                return skb;
            if (skb->protocol == 0 && ((h->frame_control & IEEE80211_FCTL_STYPE) == IEEE80211_STYPE_DEAUTH ||
                (h->frame_control & IEEE80211_FCTL_STYPE) == IEEE80211_STYPE_DISASSOC))
                return skb;
            dev_kfree_skb_any(skb);
        }
        msleep(5);
    } while (time_before(jiffies, end) && g->cmd != G_CMD_DISCONNECT);
    return NULL;
}

/* ---------------------------------------------------------------- scan */

static void g_scan(struct rtwg *g)
{
    unsigned int flags = FIF_BCN_PRBRESP_PROMISC;
    int b, i;

    g->state = RTWDRV_STATE_SCANNING;
    rtw_ops.sw_scan_start(&g->hw, g->vif, g->vif->addr);
    rtw_ops.configure_filter(&g->hw, FIF_BCN_PRBRESP_PROMISC, &flags, 0);

    for (b = 0; b < NUM_NL80211_BANDS; b++) {
        struct ieee80211_supported_band *sb = g->wiphy.bands[b];

        if (!sb)
            continue;
        for (i = 0; i < sb->n_channels; i++) {
            struct ieee80211_channel *c = &sb->channels[i];

            if (c->flags & IEEE80211_CHAN_DISABLED)
                continue;
            g_set_chan(g, c);
            if (!g_passive(c)) {
                struct sk_buff *skb = ieee80211_probereq_get(&g->hw, g->vif->addr, NULL, 0, 32);

                if (skb) {
                    g_put_rates(skb, b == NL80211_BAND_2GHZ ? g_rates_2g : g_rates_5g,
                                b == NL80211_BAND_2GHZ ? ARRAY_SIZE(g_rates_2g) : ARRAY_SIZE(g_rates_5g));
                    g_tx_mgmt(g, skb);
                }
                /* hidden networks answer only to their name */
                if (g->ssid_len && g->cmd == G_CMD_CONNECT) {
                    skb = ieee80211_probereq_get(&g->hw, g->vif->addr, g->ssid, g->ssid_len, 32);
                    if (skb) {
                        g_put_rates(skb, b == NL80211_BAND_2GHZ ? g_rates_2g : g_rates_5g,
                                    b == NL80211_BAND_2GHZ ? ARRAY_SIZE(g_rates_2g) : ARRAY_SIZE(g_rates_5g));
                        g_tx_mgmt(g, skb);
                    }
                }
                msleep(b == NL80211_BAND_2GHZ ? G_SCAN_DWELL_2G : G_SCAN_DWELL_5G);
            } else {
                msleep(G_SCAN_DWELL_PASSIVE);
            }
            if (g->cmd == G_CMD_DISCONNECT)
                break;
        }
    }

    rtw_ops.sw_scan_complete(&g->hw, g->vif);
    flags = 0;
    rtw_ops.configure_filter(&g->hw, FIF_BCN_PRBRESP_PROMISC, &flags, 0);
    if (g->sta && g->op_chan)
        g_set_chan(g, g->op_chan);

    /* drop entries nobody heard for a minute */
    spin_lock(&g->lock);
    for (i = 0; i < g->nbss;) {
        if (time_after(jiffies, g->bss[i].seen + msecs_to_jiffies(G_BSS_EXPIRE_MS)))
            g->bss[i] = g->bss[--g->nbss];
        else
            i++;
    }
    spin_unlock(&g->lock);
    rtwc_log(2, "rtw88: scan done, %d networks\n", g->nbss);
}

/* ---------------------------------------------------------------- WPA2 */

#define EAPOL_KEY_INFO_TYPE_HMAC_SHA1_AES 2
#define EAPOL_KEY_INFO_PAIRWISE BIT(3)
#define EAPOL_KEY_INFO_INSTALL  BIT(6)
#define EAPOL_KEY_INFO_ACK      BIT(7)
#define EAPOL_KEY_INFO_MIC      BIT(8)
#define EAPOL_KEY_INFO_SECURE   BIT(9)
#define EAPOL_KEY_INFO_ENC_DATA BIT(12)

/* 802.1X header + EAPOL-Key body offsets */
#define EK_INFO     5
#define EK_KEYLEN   7
#define EK_REPLAY   9
#define EK_NONCE    17
#define EK_MIC      81
#define EK_DATALEN  97
#define EK_DATA     99

static void g_build_rsn_ie(struct rtwg *g)
{
    static const u8 ie[] = {
        WLAN_EID_RSN, 20, 1, 0,
        0x00, 0x0f, 0xac, 4,        /* group CCMP */
        1, 0, 0x00, 0x0f, 0xac, 4,  /* pairwise CCMP */
        1, 0, 0x00, 0x0f, 0xac, 2,  /* AKM PSK */
        0, 0                        /* capabilities */
    };

    memcpy(g->rsn_ie, ie, sizeof(ie));
    g->rsn_ie_len = sizeof(ie);
}

static void g_eapol_send(struct rtwg *g, u16 info, const u8 *replay, const u8 *nonce,
                         const u8 *data, u16 data_len)
{
    u8 f[EK_DATA + 64];
    u8 mic[20];
    u16 body = 95 + data_len;

    memset(f, 0, sizeof(f));
    f[0] = 2;                       /* 802.1X-2004 */
    f[1] = 3;                       /* EAPOL-Key */
    f[2] = (u8)(body >> 8);
    f[3] = (u8)body;
    f[4] = 2;                       /* RSN descriptor */
    f[EK_INFO] = (u8)(info >> 8);
    f[EK_INFO + 1] = (u8)info;
    memcpy(f + EK_REPLAY, replay, 8);
    if (nonce)
        memcpy(f + EK_NONCE, nonce, 32);
    f[EK_DATALEN] = (u8)(data_len >> 8);
    f[EK_DATALEN + 1] = (u8)data_len;
    if (data_len)
        memcpy(f + EK_DATA, data, data_len);

    hmac_sha1(g->kck, 16, f, EK_DATA + data_len, mic);
    memcpy(f + EK_MIC, mic, 16);

    g_tx_data(g, g->cur.pub.Bssid, g->vif->addr, ETH_P_PAE, f, EK_DATA + data_len);
}

static bool g_eapol_mic_ok(struct rtwg *g, u8 *f, u32 len)
{
    u8 saved[16], mic[20];

    memcpy(saved, f + EK_MIC, 16);
    memset(f + EK_MIC, 0, 16);
    hmac_sha1(g->kck, 16, f, len, mic);
    memcpy(f + EK_MIC, saved, 16);
    return !memcmp(mic, saved, 16);
}

static void g_derive_ptk(struct rtwg *g)
{
    const u8 *aa = g->cur.pub.Bssid, *spa = g->vif->addr;
    u8 data[76], ptk[48];

    if (memcmp(aa, spa, ETH_ALEN) < 0) {
        memcpy(data, aa, 6);
        memcpy(data + 6, spa, 6);
    } else {
        memcpy(data, spa, 6);
        memcpy(data + 6, aa, 6);
    }
    if (memcmp(g->anonce, g->snonce, 32) < 0) {
        memcpy(data + 12, g->anonce, 32);
        memcpy(data + 44, g->snonce, 32);
    } else {
        memcpy(data + 12, g->snonce, 32);
        memcpy(data + 44, g->anonce, 32);
    }
    prf_sha1(g->pmk, 32, "Pairwise key expansion", data, sizeof(data), ptk, sizeof(ptk));
    memcpy(g->kck, ptk, 16);
    memcpy(g->kek, ptk + 16, 16);
    memcpy(g->tk, ptk + 32, 16);
}

static bool g_find_gtk(const u8 *kd, u32 len, u8 *gtk, u8 *keyid)
{
    while (len >= 2) {
        u8 l = kd[1];

        if (kd[0] == 0xdd && l >= 6 + 16 && kd[2] == 0x00 && kd[3] == 0x0f && kd[4] == 0xac && kd[5] == 1) {
            *keyid = kd[6] & 3;
            memcpy(gtk, kd + 8, 16);
            return true;
        }
        if (kd[0] == 0xdd && l == 0)
            break;
        if (len < 2u + l)
            break;
        len -= 2 + l;
        kd += 2 + l;
    }
    return false;
}

static void g_install_key(struct rtwg *g, struct ieee80211_key_conf *k, bool *set, bool pairwise, u8 idx, const u8 *key)
{
    if (*set) {
        rtw_ops.set_key(&g->hw, DISABLE_KEY, g->vif, pairwise ? g->sta : NULL, k);
        *set = false;
    }
    memset(k, 0, sizeof(*k));
    k->cipher = WLAN_CIPHER_SUITE_CCMP;
    k->keyidx = idx;
    k->keylen = 16;
    k->flags = pairwise ? IEEE80211_KEY_FLAG_PAIRWISE : 0;
    memcpy(k->key, key, 16);
    if (!rtw_ops.set_key(&g->hw, SET_KEY, g->vif, pairwise ? g->sta : NULL, k))
        *set = true;
    else
        rtwc_log(0, "rtw88: key %u not accepted\n", idx);
}

static void g_open_port(struct rtwg *g)
{
    g->state = RTWDRV_STATE_CONNECTED;
    g->retries = 0;
    g->port_open = true;
    g_reason(g, "connected");
    rtwos_link_state(g->os, 1);
}

static void g_eapol(struct rtwg *g, struct sk_buff *skb)
{
    u8 *f = skb->data;
    u32 len = skb->len;
    u16 info, data_len;
    u64 replay;
    int i;

    if (len < EK_DATA || f[1] != 3 || (f[4] != 2 && f[4] != 254))
        return;
    info = (u16)(f[EK_INFO] << 8 | f[EK_INFO + 1]);
    data_len = (u16)(f[EK_DATALEN] << 8 | f[EK_DATALEN + 1]);
    if (EK_DATA + data_len > len)
        return;
    for (i = 0, replay = 0; i < 8; i++)
        replay = replay << 8 | f[EK_REPLAY + i];
    if (g->replay_valid && replay <= g->replay && (info & EAPOL_KEY_INFO_MIC))
        return;

    if ((info & EAPOL_KEY_INFO_PAIRWISE) && (info & EAPOL_KEY_INFO_ACK) && !(info & EAPOL_KEY_INFO_MIC)) {
        /* message 1 */
        if (++g->msg1_count > 3) {
            g_reason(g, "wrong password (the network repeats handshake step 1)");
            g->state = RTWDRV_STATE_FAILED;
            g->cmd = G_CMD_DISCONNECT;
            return;
        }
        memcpy(g->anonce, f + EK_NONCE, 32);
        rtwc_random(g->snonce, 32);
        g_derive_ptk(g);
        g_eapol_send(g, EAPOL_KEY_INFO_TYPE_HMAC_SHA1_AES | EAPOL_KEY_INFO_PAIRWISE | EAPOL_KEY_INFO_MIC,
                     f + EK_REPLAY, g->snonce, g->rsn_ie, g->rsn_ie_len);
        g->state = RTWDRV_STATE_HANDSHAKE;
        return;
    }

    if (!(info & EAPOL_KEY_INFO_MIC) || !g_eapol_mic_ok(g, f, EK_DATA + data_len)) {
        rtwc_log(1, "rtw88: EAPOL frame with a bad MIC dropped\n");
        return;
    }
    g->replay = replay;
    g->replay_valid = true;

    if (info & EAPOL_KEY_INFO_PAIRWISE) {
        /* message 3 */
        u8 plain[256], gtk[16], keyid = 1;

        if (memcmp(g->anonce, f + EK_NONCE, 32))
            return;
        if (!(info & EAPOL_KEY_INFO_ENC_DATA) || data_len < 24 || data_len > sizeof(plain) + 8 ||
            aes_unwrap(g->kek, data_len / 8 - 1, f + EK_DATA, plain) ||
            !g_find_gtk(plain, data_len - 8, gtk, &keyid)) {
            g_reason(g, "handshake step 3 has no usable group key");
            return;
        }
        g_eapol_send(g, EAPOL_KEY_INFO_TYPE_HMAC_SHA1_AES | EAPOL_KEY_INFO_PAIRWISE |
                     EAPOL_KEY_INFO_MIC | EAPOL_KEY_INFO_SECURE, f + EK_REPLAY, NULL, NULL, 0);
        /* message 4 is already in the ring without a key, it leaves in the clear */
        g_install_key(g, &g->ptk, &g->ptk_set, true, 0, g->tk);
        g_install_key(g, &g->gtk, &g->gtk_set, false, keyid, gtk);
        g->tx_pn = 0;
        g_open_port(g);
        return;
    }

    /* group key handshake */
    if ((info & EAPOL_KEY_INFO_ENC_DATA) && data_len >= 24 && data_len <= 264) {
        u8 plain[256], gtk[16], keyid = 1;

        if (aes_unwrap(g->kek, data_len / 8 - 1, f + EK_DATA, plain) || !g_find_gtk(plain, data_len - 8, gtk, &keyid))
            return;
        g_eapol_send(g, EAPOL_KEY_INFO_TYPE_HMAC_SHA1_AES | EAPOL_KEY_INFO_MIC | EAPOL_KEY_INFO_SECURE,
                     f + EK_REPLAY, NULL, NULL, 0);
        g_install_key(g, &g->gtk, &g->gtk_set, false, keyid, gtk);
        rtwc_log(2, "rtw88: group key %u renewed\n", keyid);
    }
}

/* ---------------------------------------------------------------- join and leave */

static void g_teardown(struct rtwg *g, bool send_deauth)
{
    struct ieee80211_sta *sta = g->sta;

    g->port_open = false;
    if (!sta)
        return;

    if (send_deauth) {
        struct sk_buff *skb = g_alloc_frame(g, 26);

        if (skb) {
            g_fill_hdr(skb_put(skb, 24), IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_DEAUTH,
                       g->cur.pub.Bssid, g->vif->addr, g->cur.pub.Bssid);
            put_unaligned_le16(3, skb_put(skb, 2));
            g_tx_mgmt(g, skb);
            msleep(20);
        }
    }

    if (g->ptk_set)
        rtw_ops.set_key(&g->hw, DISABLE_KEY, g->vif, sta, &g->ptk);
    if (g->gtk_set)
        rtw_ops.set_key(&g->hw, DISABLE_KEY, g->vif, NULL, &g->gtk);
    g->ptk_set = g->gtk_set = false;

    g->vif->cfg.assoc = false;
    g->vif->cfg.aid = 0;
    rtw_ops.bss_info_changed(&g->hw, g->vif, &g->vif->bss_conf, BSS_CHANGED_ASSOC);
    rtw_ops.sta_remove(&g->hw, g->vif, sta);
    g->sta = NULL;
    eth_zero_addr(g->vif->bss_conf.bssid);
    rtw_ops.bss_info_changed(&g->hw, g->vif, &g->vif->bss_conf, BSS_CHANGED_BSSID);
    rtwos_link_state(g->os, 0);

    for (int i = 0; i <= IEEE80211_NUM_TIDS; i++)
        kfree(sta->txq[i]);
    kfree(sta);
}

static bool g_pick(struct rtwg *g)
{
    int i, best = -1;

    spin_lock(&g->lock);
    for (i = 0; i < g->nbss; i++) {
        struct g_bss *b = &g->bss[i];

        if (b->pub.SsidLen != g->ssid_len || memcmp(b->pub.Ssid, g->ssid, g->ssid_len))
            continue;
        if (g->have_want_bssid && !ether_addr_equal(b->pub.Bssid, g->want_bssid))
            continue;
        if (g->auth == RTWDRV_AUTH_WPA2PSK ? !b->pub.Wpa2Psk : b->pub.Privacy)
            continue;
        if (best < 0 || b->pub.Rssi > g->bss[best].pub.Rssi)
            best = i;
    }
    if (best >= 0)
        g->cur = g->bss[best];
    spin_unlock(&g->lock);
    return best >= 0;
}

static struct ieee80211_sta *g_alloc_sta(struct rtwg *g)
{
    struct ieee80211_sta *sta = kzalloc(sizeof(*sta) + g->hw.sta_data_size, GFP_KERNEL);
    int i;

    if (!sta)
        return NULL;
    for (i = 0; i <= IEEE80211_NUM_TIDS; i++) {
        sta->txq[i] = kzalloc(sizeof(struct ieee80211_txq) + g->hw.txq_data_size, GFP_KERNEL);
        if (!sta->txq[i])
            goto fail;
        sta->txq[i]->sta = sta;
        sta->txq[i]->vif = g->vif;
        sta->txq[i]->tid = (u8)i;
    }
    return sta;
fail:
    for (i = 0; i <= IEEE80211_NUM_TIDS; i++)
        kfree(sta->txq[i]);
    kfree(sta);
    return NULL;
}

static void g_fill_sta(struct rtwg *g, struct ieee80211_sta *sta, const u8 *ies, int ies_len, u16 aid)
{
    enum nl80211_band band = g->op_chan->band;
    struct ieee80211_supported_band *sb = g->wiphy.bands[band];
    struct g_bss rsp = g->cur;
    int i, j;

    g_parse_ies(&rsp, ies, ies_len);
    memcpy(sta->addr, g->cur.pub.Bssid, ETH_ALEN);
    memcpy(sta->deflink.addr, g->cur.pub.Bssid, ETH_ALEN);
    sta->aid = aid;
    sta->wme = g->cur.wmm;
    sta->deflink.sta = sta;
    sta->deflink.rx_nss = 1;
    sta->deflink.bandwidth = IEEE80211_STA_RX_BW_20;

    for (i = 0; i < sb->n_bitrates; i++)
        for (j = 0; j < rsp.pub.NumRates; j++)
            if ((rsp.pub.Rates[j] & 0x7f) * 5 == sb->bitrates[i].bitrate)
                sta->deflink.supp_rates[band] |= BIT(i);
    if (!sta->deflink.supp_rates[band])
        sta->deflink.supp_rates[band] = (1U << sb->n_bitrates) - 1;

    if (rsp.ht && g->cur.wmm) {
        struct ieee80211_sta_ht_cap *ht = &sta->deflink.ht_cap;

        ht->ht_supported = true;
        ht->cap = get_unaligned_le16(rsp.ht_cap) & sb->ht_cap.cap &
                  ~(IEEE80211_HT_CAP_SUP_WIDTH_20_40 | IEEE80211_HT_CAP_SGI_40);
        ht->ampdu_factor = rsp.ht_cap[2] & 3;
        ht->ampdu_density = (rsp.ht_cap[2] >> 2) & 7;
        memcpy(&ht->mcs, rsp.ht_cap + 3, sizeof(ht->mcs));
        for (i = 0; i < 2; i++)
            ht->mcs.rx_mask[i] &= sb->ht_cap.mcs.rx_mask[i];
        for (i = 2; i < IEEE80211_HT_MCS_MASK_LEN; i++)
            ht->mcs.rx_mask[i] = 0;
        sta->deflink.rx_nss = ht->mcs.rx_mask[1] ? 2 : 1;
    }
}

static void g_put_assoc_ies(struct rtwg *g, struct sk_buff *skb)
{
    enum nl80211_band band = g->op_chan->band;
    struct ieee80211_supported_band *sb = g->wiphy.bands[band];

    g_put_ie(skb, WLAN_EID_SSID, g->cur.pub.Ssid, g->cur.pub.SsidLen);
    if (g->cur.pub.NumRates)
        g_put_rates(skb, g->cur.pub.Rates, g->cur.pub.NumRates);
    else
        g_put_rates(skb, band == NL80211_BAND_2GHZ ? g_rates_2g : g_rates_5g,
                    band == NL80211_BAND_2GHZ ? ARRAY_SIZE(g_rates_2g) : ARRAY_SIZE(g_rates_5g));
    if (g->auth == RTWDRV_AUTH_WPA2PSK)
        skb_put_data(skb, g->rsn_ie, g->rsn_ie_len);
    if (g->cur.ht && g->cur.wmm && sb->ht_cap.ht_supported) {
        u8 ht[26] = { 0 };
        u16 cap = sb->ht_cap.cap & ~(IEEE80211_HT_CAP_SUP_WIDTH_20_40 | IEEE80211_HT_CAP_SGI_40);

        put_unaligned_le16(cap, ht);
        ht[2] = (sb->ht_cap.ampdu_factor & 3) | (sb->ht_cap.ampdu_density << 2);
        memcpy(ht + 3, &sb->ht_cap.mcs, 16);
        g_put_ie(skb, WLAN_EID_HT_CAP, ht, sizeof(ht));
    }
    if (g->cur.wmm) {
        static const u8 wmm[] = { 0x00, 0x50, 0xf2, 0x02, 0x00, 0x01, 0x00 };

        g_put_ie(skb, WLAN_EID_VENDOR, wmm, sizeof(wmm));
    }
}

static void g_join(struct rtwg *g)
{
    struct ieee80211_vif *vif = g->vif;
    struct ieee80211_mgmt *m;
    struct ieee80211_sta *sta;
    struct sk_buff *skb;
    u16 status, aid, cap;
    int try;

    g->state = RTWDRV_STATE_JOINING;
    if (!g_pick(g)) {
        g_scan(g);
        if (!g_pick(g)) {
            g_reason(g, g->auth == RTWDRV_AUTH_WPA2PSK ? "network not found or not WPA2-PSK" : "network not found");
            g->state = RTWDRV_STATE_FAILED;
            return;
        }
    }
    rtwc_log(2, "rtw88: joining " MACSTR " on channel %u, rssi %d\n",
             g->cur.pub.Bssid[0], g->cur.pub.Bssid[1], g->cur.pub.Bssid[2], g->cur.pub.Bssid[3],
             g->cur.pub.Bssid[4], g->cur.pub.Bssid[5], g->cur.pub.Channel, g->cur.pub.Rssi);

    g->op_chan = g_find_chan(g, g->cur.pub.Channel);
    if (!g->op_chan) {
        g_reason(g, "channel of the network is not supported");
        g->state = RTWDRV_STATE_FAILED;
        return;
    }
    g_set_chan(g, g->op_chan);

    memcpy(vif->bss_conf.bssid, g->cur.pub.Bssid, ETH_ALEN);
    vif->bss_conf.beacon_int = g->cur.pub.BeaconInt;
    vif->bss_conf.dtim_period = g->cur.dtim;
    vif->bss_conf.use_short_slot = g->op_chan->band == NL80211_BAND_5GHZ ||
                                   (g->cur.pub.Capability & WLAN_CAPABILITY_SHORT_SLOT);
    vif->bss_conf.chandef = g->hw.conf.chandef;
    rtw_ops.bss_info_changed(&g->hw, vif, &vif->bss_conf, BSS_CHANGED_BSSID | BSS_CHANGED_BEACON_INT);
    skb_queue_purge(&g->mlme_q);

    /* open system authentication */
    for (try = 0, skb = NULL; try < 3 && !skb; try++) {
        struct sk_buff *req = g_alloc_frame(g, 30);

        if (!req)
            break;
        g_fill_hdr(skb_put(req, 24), IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_AUTH,
                   g->cur.pub.Bssid, vif->addr, g->cur.pub.Bssid);
        put_unaligned_le16(0, skb_put(req, 2));
        put_unaligned_le16(1, skb_put(req, 2));
        put_unaligned_le16(0, skb_put(req, 2));
        g_tx_mgmt(g, req);
        skb = g_mlme_wait(g, IEEE80211_STYPE_AUTH, 300);
    }
    if (!skb) {
        g_reason(g, "no answer to authentication");
        goto fail;
    }
    m = (void *)skb->data;
    status = skb->len >= 30 ? m->u.auth.status_code : 0xffff;
    if ((m->frame_control & IEEE80211_FCTL_STYPE) != IEEE80211_STYPE_AUTH || status) {
        dev_kfree_skb_any(skb);
        g_reason(g, "authentication refused");
        goto fail;
    }
    dev_kfree_skb_any(skb);

    /* association */
    if (g->auth == RTWDRV_AUTH_WPA2PSK)
        g_build_rsn_ie(g);
    for (try = 0, skb = NULL; try < 3 && !skb; try++) {
        struct sk_buff *req = g_alloc_frame(g, 256);

        if (!req)
            break;
        g_fill_hdr(skb_put(req, 24), IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ASSOC_REQ,
                   g->cur.pub.Bssid, vif->addr, g->cur.pub.Bssid);
        cap = WLAN_CAPABILITY_ESS | WLAN_CAPABILITY_SHORT_PREAMBLE | WLAN_CAPABILITY_SHORT_SLOT;
        if (g->auth == RTWDRV_AUTH_WPA2PSK)
            cap |= WLAN_CAPABILITY_PRIVACY;
        put_unaligned_le16(cap, skb_put(req, 2));
        put_unaligned_le16(10, skb_put(req, 2));
        g_put_assoc_ies(g, req);
        g_tx_mgmt(g, req);
        skb = g_mlme_wait(g, IEEE80211_STYPE_ASSOC_RESP, 400);
    }
    if (!skb) {
        g_reason(g, "no answer to association");
        goto fail;
    }
    m = (void *)skb->data;
    if ((m->frame_control & IEEE80211_FCTL_STYPE) != IEEE80211_STYPE_ASSOC_RESP ||
        skb->len < offsetof(struct ieee80211_mgmt, u.assoc_resp.variable) || m->u.assoc_resp.status_code) {
        char r[64];

        snprintf(r, sizeof(r), "association refused, status %u", skb->len >= 30 ? m->u.assoc_resp.status_code : 0);
        dev_kfree_skb_any(skb);
        g_reason(g, r);
        goto fail;
    }
    aid = m->u.assoc_resp.aid & 0x3fff;

    sta = g_alloc_sta(g);
    if (!sta) {
        dev_kfree_skb_any(skb);
        g_reason(g, "out of memory");
        goto fail;
    }
    g_fill_sta(g, sta, m->u.assoc_resp.variable,
               (int)(skb->len - offsetof(struct ieee80211_mgmt, u.assoc_resp.variable)), aid);
    dev_kfree_skb_any(skb);

    g->sta = sta;
    if (rtw_ops.sta_add(&g->hw, vif, sta)) {
        g->sta = NULL;
        kfree(sta);
        g_reason(g, "firmware refused the station");
        goto fail;
    }
    vif->cfg.assoc = true;
    vif->cfg.aid = aid;
    memcpy(vif->cfg.ssid, g->cur.pub.Ssid, g->cur.pub.SsidLen);
    vif->cfg.ssid_len = g->cur.pub.SsidLen;
    rtw_ops.bss_info_changed(&g->hw, vif, &vif->bss_conf, BSS_CHANGED_ASSOC | BSS_CHANGED_ERP_SLOT);
    g->last_beacon = jiffies;
    g->assoc_time = jiffies;
    g->seq = 0;
    g->msg1_count = 0;
    g->replay_valid = false;

    if (g->auth == RTWDRV_AUTH_OPEN) {
        g_open_port(g);
    } else {
        g->state = RTWDRV_STATE_HANDSHAKE;
        g_reason(g, "associated, waiting for the WPA2 handshake");
    }
    rtwc_queue_delayed_work(&g->monitor, msecs_to_jiffies(1000));
    return;

fail:
    eth_zero_addr(vif->bss_conf.bssid);
    rtw_ops.bss_info_changed(&g->hw, vif, &vif->bss_conf, BSS_CHANGED_BSSID);
    g->state = RTWDRV_STATE_FAILED;
}

/* ---------------------------------------------------------------- worker */

static void g_work(struct work_struct *work)
{
    struct rtwg *g = container_of(work, struct rtwg, work);
    struct sk_buff *skb;
    int cmd = g->cmd;

    if (cmd != G_CMD_NONE) {
        g->cmd = G_CMD_NONE;
        switch (cmd) {
        case G_CMD_SCAN:
            if (!g->sta || g->state == RTWDRV_STATE_CONNECTED)
                g_scan(g);
            if (!g->sta)
                g->state = RTWDRV_STATE_IDLE;
            break;
        case G_CMD_CONNECT:
            g_teardown(g, true);
            g_join(g);
            break;
        case G_CMD_DISCONNECT:
            g_teardown(g, true);
            if (g->state != RTWDRV_STATE_FAILED)
                g->state = RTWDRV_STATE_IDLE;
            break;
        }
    }

    while ((skb = skb_dequeue(&g->mlme_q))) {
        if (skb->protocol == ETH_P_PAE) {
            if (g->sta && g->auth == RTWDRV_AUTH_WPA2PSK)
                g_eapol(g, skb);
        } else if (g->sta) {
            struct ieee80211_hdr *h = (void *)skb->data;
            u16 st = h->frame_control & IEEE80211_FCTL_STYPE;

            if ((st == IEEE80211_STYPE_DEAUTH || st == IEEE80211_STYPE_DISASSOC) &&
                ether_addr_equal(h->addr2, g->cur.pub.Bssid)) {
                char r[64];

                snprintf(r, sizeof(r), "the network dropped the connection (reason %u)",
                         skb->len >= 26 ? get_unaligned_le16(skb->data + 24) : 0);
                g_reason(g, r);
                g_teardown(g, false);
                g->state = RTWDRV_STATE_FAILED;
            }
        }
        dev_kfree_skb_any(skb);
        if (g->cmd != G_CMD_NONE)
            rtwc_queue_work(&g->work);
    }
}

static void g_monitor(struct work_struct *work)
{
    struct rtwg *g = container_of(to_delayed_work(work), struct rtwg, monitor);

    if (!g->sta) {
        if (g->reconnect && g->state == RTWDRV_STATE_FAILED && g->retries < 5) {
            g->retries++;
            g->cmd = G_CMD_CONNECT;
            rtwc_queue_work(&g->work);
            rtwc_queue_delayed_work(&g->monitor, msecs_to_jiffies(10000));
        }
        return;
    }

    if (time_after(jiffies, g->last_beacon + msecs_to_jiffies(G_BEACON_LOSS_MS))) {
        g_reason(g, "the network went out of range");
        g->state = RTWDRV_STATE_FAILED;
        g->cmd = G_CMD_CONNECT;
        rtwc_queue_work(&g->work);
    } else if (g->state == RTWDRV_STATE_HANDSHAKE &&
               time_after(jiffies, g->assoc_time + msecs_to_jiffies(10000))) {
        g_reason(g, g->msg1_count ? "wrong password (no handshake step 3)" : "the network never started the WPA2 handshake");
        g->state = RTWDRV_STATE_FAILED;
        g->reconnect = false;
        g->cmd = G_CMD_DISCONNECT;
        rtwc_queue_work(&g->work);
        return;
    }
    rtwc_queue_delayed_work(&g->monitor, msecs_to_jiffies(1000));
}

void ieee80211_connection_loss(struct ieee80211_vif *vif)
{
    struct rtw_dev *rtwdev = *(struct rtw_dev **)((u8 *)vif - sizeof(void *));
    struct rtwg *g = rtwp(rtwdev)->g;

    g_reason(g, "firmware lost the beacons of the network");
    g->state = RTWDRV_STATE_FAILED;
    g->cmd = G_CMD_CONNECT;
    rtwc_queue_work(&g->work);
}

/* ---------------------------------------------------------------- interface for the NDIS side */

void *rtwdrv_create(void *os, void *mmio)
{
    struct rtw_dev *rtwdev;
    struct rtwg *g;
    int b, i, ret;

    g = kzalloc(sizeof(*g), GFP_KERNEL);
    rtwdev = kzalloc(sizeof(*rtwdev) + sizeof(struct rtwp), GFP_KERNEL);
    if (!g || !rtwdev)
        goto fail;

    g->os = os;
    g->rtwdev = rtwdev;
    g->hw.priv = rtwdev;
    g->hw.wiphy = &g->wiphy;
    rtwdev->hw = &g->hw;
    rtwdev->dev = &g->dev;
    rtwdev->chip = &rtw8822c_hw_spec;
    rtwdev->hci.ops = rtwp_hci_ops();
    rtwdev->hci.type = RTW_HCI_TYPE_PCIE;
    rtwp(rtwdev)->os = os;
    rtwp(rtwdev)->mmio = mmio;
    rtwp(rtwdev)->g = g;

    spin_lock_init(&g->lock);
    spin_lock_init(&g->tx_lock);
    skb_queue_head_init(&g->mlme_q);
    INIT_WORK(&g->work, g_work);
    INIT_DELAYED_WORK(&g->monitor, g_monitor);
    /* joins sleep for hundreds of ms, keep them off the rtw88 queue */
    g->work.q = 1;
    g->monitor.work.q = 1;

    ret = rtw_core_init(rtwdev);
    if (ret) {
        rtwc_log(0, "rtw88: core init failed %d (firmware file?)\n", ret);
        goto fail;
    }
    ret = rtwp_init(rtwdev);
    if (ret)
        goto fail_core;
    ret = rtw_chip_info_setup(rtwdev);
    if (ret) {
        rtwc_log(0, "rtw88: chip info setup failed %d\n", ret);
        goto fail_pci;
    }
    rtwp_phy_cfg(rtwdev);
    ret = rtw_register_hw(rtwdev, &g->hw);
    if (ret)
        goto fail_pci;

    for (b = 0; b < NUM_NL80211_BANDS; b++)
        if (g->wiphy.bands[b])
            for (i = 0; i < g->wiphy.bands[b]->n_channels; i++)
                g->wiphy.bands[b]->channels[i].band = (enum nl80211_band)b;

    rtwc_log(2, "rtw88: RTL8822C cut %u, rfe %u, MAC " MACSTR "\n", rtwdev->hal.cut_version,
             rtwdev->efuse.rfe_option, rtwdev->efuse.addr[0], rtwdev->efuse.addr[1], rtwdev->efuse.addr[2],
             rtwdev->efuse.addr[3], rtwdev->efuse.addr[4], rtwdev->efuse.addr[5]);
    return g;

fail_pci:
    rtwp_deinit(rtwdev);
fail_core:
    rtw_core_deinit(rtwdev);
fail:
    kfree(rtwdev);
    kfree(g);
    return NULL;
}

int rtwdrv_start(void *drv)
{
    struct rtwg *g = drv;
    struct ieee80211_vif *vif;
    unsigned int flags = 0;
    int ret;

    ret = rtw_ops.start(&g->hw);
    if (ret) {
        rtwc_log(0, "rtw88: power on failed %d\n", ret);
        return ret;
    }

    /* the vif is preceded by a back pointer to the device, see ieee80211_find_sta */
    vif = (void *)((u8 *)kzalloc(sizeof(void *) + sizeof(*vif) + g->hw.vif_data_size, GFP_KERNEL) + sizeof(void *));
    if (vif == (void *)sizeof(void *))
        return -ENOMEM;
    *(struct rtw_dev **)((u8 *)vif - sizeof(void *)) = g->rtwdev;
    vif->type = NL80211_IFTYPE_STATION;
    memcpy(vif->addr, g->rtwdev->efuse.addr, ETH_ALEN);
    vif->txq = kzalloc(sizeof(struct ieee80211_txq) + g->hw.txq_data_size, GFP_KERNEL);
    if (vif->txq)
        vif->txq->vif = vif;
    g->vif = vif;

    ret = rtw_ops.add_interface(&g->hw, vif);
    if (ret) {
        rtwc_log(0, "rtw88: add interface failed %d\n", ret);
        return ret;
    }
    rtw_ops.configure_filter(&g->hw, 0, &flags, 0);
    g->op_chan = g_find_chan(g, 1);
    if (g->op_chan)
        g_set_chan(g, g->op_chan);
    g->state = RTWDRV_STATE_IDLE;
    return 0;
}

void rtwdrv_stop(void *drv)
{
    struct rtwg *g = drv;

    g->cmd = G_CMD_NONE;
    cancel_delayed_work_sync(&g->monitor);
    cancel_work_sync(&g->work);
    g_teardown(g, true);
    if (g->vif) {
        rtw_ops.remove_interface(&g->hw, g->vif);
        kfree(g->vif->txq);
        kfree((u8 *)g->vif - sizeof(void *));
        g->vif = NULL;
    }
    rtw_ops.stop(&g->hw, false);
}

void rtwdrv_destroy(void *drv)
{
    struct rtwg *g = drv;

    skb_queue_purge(&g->mlme_q);
    rtwp_deinit(g->rtwdev);
    rtw_core_deinit(g->rtwdev);
    kfree(g->rtwdev);
    kfree(g);
}

int rtwdrv_isr(void *drv)
{
    return rtwp_isr(((struct rtwg *)drv)->rtwdev);
}

void rtwdrv_dpc(void *drv)
{
    rtwp_dpc(((struct rtwg *)drv)->rtwdev);
}

void rtwdrv_get_mac(void *drv, unsigned char *mac)
{
    memcpy(mac, ((struct rtwg *)drv)->rtwdev->efuse.addr, ETH_ALEN);
}

int rtwdrv_scan(void *drv)
{
    struct rtwg *g = drv;

    if (g->state == RTWDRV_STATE_JOINING || g->state == RTWDRV_STATE_HANDSHAKE)
        return -EBUSY;
    g->cmd = G_CMD_SCAN;
    rtwc_queue_work(&g->work);
    return 0;
}

int rtwdrv_bss_list(void *drv, RTWDRV_BSS *out, int max)
{
    struct rtwg *g = drv;
    unsigned long now = jiffies;
    int i, n;

    spin_lock(&g->lock);
    n = min(g->nbss, max);
    for (i = 0; i < n; i++) {
        out[i] = g->bss[i].pub;
        out[i].AgeMs = jiffies_to_msecs(now - g->bss[i].seen);
    }
    spin_unlock(&g->lock);
    return n;
}

int rtwdrv_connect(void *drv, const unsigned char *ssid, unsigned int ssid_len, const unsigned char *bssid,
                   int auth, const char *passphrase)
{
    struct rtwg *g = drv;
    size_t plen = passphrase ? strlen(passphrase) : 0;

    if (!ssid_len || ssid_len > 32)
        return -EINVAL;
    if (auth == RTWDRV_AUTH_WPA2PSK) {
        if (plen == 64) {
            unsigned int i;

            for (i = 0; i < 32; i++) {
                char hi = passphrase[i * 2], lo = passphrase[i * 2 + 1];
                int h = hi <= '9' ? hi - '0' : (hi | 0x20) - 'a' + 10;
                int l = lo <= '9' ? lo - '0' : (lo | 0x20) - 'a' + 10;

                g->pmk[i] = (u8)(h << 4 | l);
            }
        } else if (plen >= 8 && plen <= 63) {
            pbkdf2_sha1(passphrase, ssid, ssid_len, 4096, g->pmk, 32);
        } else {
            g_reason(g, "WPA2 password must be 8 to 63 characters");
            g->state = RTWDRV_STATE_FAILED;
            return -EINVAL;
        }
    }

    memcpy(g->ssid, ssid, ssid_len);
    g->ssid_len = (u8)ssid_len;
    g->have_want_bssid = bssid && !is_zero_ether_addr(bssid) && !is_broadcast_ether_addr(bssid);
    if (g->have_want_bssid)
        memcpy(g->want_bssid, bssid, ETH_ALEN);
    g->auth = auth;
    g->reconnect = true;
    g->retries = 0;
    g_reason(g, "connecting");
    g->cmd = G_CMD_CONNECT;
    rtwc_queue_work(&g->work);
    return 0;
}

void rtwdrv_disconnect(void *drv)
{
    struct rtwg *g = drv;

    g->reconnect = false;
    g->cmd = G_CMD_DISCONNECT;
    rtwc_queue_work(&g->work);
}

void rtwdrv_status(void *drv, RTWDRV_STATUS *st)
{
    struct rtwg *g = drv;

    memset(st, 0, sizeof(*st));
    st->State = g->state;
    memcpy(st->Reason, g->reason, sizeof(st->Reason));
    if (g->sta) {
        memcpy(st->Bssid, g->cur.pub.Bssid, ETH_ALEN);
        st->SsidLen = g->cur.pub.SsidLen;
        memcpy(st->Ssid, g->cur.pub.Ssid, st->SsidLen);
        st->Channel = g->cur.pub.Channel;
        st->Rssi = g->cur.pub.Rssi;
    }
}
