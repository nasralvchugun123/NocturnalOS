/*
 * PROJECT:     NocturnalOS RTL8822CE wireless driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     PCIe buffer-descriptor rings, after rtw88 pci.c
 * FILE:        drivers/network/dd/rtw88/glue/rtwpci.c
 * COPYRIGHT:   Copyright 2018-2019 Realtek Corporation
 *              Copyright 2026 Nasralvchugun
 */

/*
 * Same ring layout as the Linux driver, but every slot owns a bounce buffer
 * below 4 GB: the chip only takes 32-bit addresses and pool memory can sit
 * anywhere on an 8 GB laptop.
 */
#include "main.h"
#include "reg.h"
#include "tx.h"
#include "rx.h"
#include "fw.h"
#include "ps.h"
#include "mac.h"
#include "debug.h"
#include "rtwglue.h"

#define RTK_PCI_CTRL            0x300
#define BIT_RST_TRXDMA_INTF     BIT(20)
#define BIT_RX_TAG_EN           BIT(15)
#define REG_DBI_WDATA_V1        0x03E8
#define REG_DBI_RDATA_V1        0x03EC
#define REG_DBI_FLAG_V1         0x03F0
#define BIT_DBI_RFLAG           BIT(17)
#define BIT_DBI_WFLAG           BIT(16)
#define BITS_DBI_WREN           GENMASK(15, 12)
#define BITS_DBI_ADDR_MASK      GENMASK(11, 2)
#define REG_MDIO_V1             0x03F4
#define REG_PCIE_MIX_CFG        0x03F8
#define BITS_MDIO_ADDR_MASK     GENMASK(4, 0)
#define BIT_MDIO_WFLAG_V1       BIT(5)
#define RTW_PCI_MDIO_PG_SZ      BIT(5)
#define RTW_PCI_MDIO_PG_OFFS_G1 0
#define RTW_PCI_MDIO_PG_OFFS_G2 2
#define RTW_PCI_WR_RETRY_CNT    20
#define RTK_PCIE_LINK_CFG       0x0719
#define BIT_CLKREQ_SW_EN        BIT(4)
#define RTK_PCIE_CLKDLY_CTRL    0x0725
#define BIT_PCI_BCNQ_FLAG       BIT(4)
#define RTK_PCI_TXBD_DESA_BCNQ  0x308
#define RTK_PCI_TXBD_DESA_H2CQ  0x1320
#define RTK_PCI_TXBD_DESA_MGMTQ 0x310
#define RTK_PCI_TXBD_DESA_BKQ   0x330
#define RTK_PCI_TXBD_DESA_BEQ   0x328
#define RTK_PCI_TXBD_DESA_VIQ   0x320
#define RTK_PCI_TXBD_DESA_VOQ   0x318
#define RTK_PCI_TXBD_DESA_HI0Q  0x340
#define RTK_PCI_RXBD_DESA_MPDUQ 0x338
#define TRX_BD_IDX_MASK         GENMASK(11, 0)
#define TRX_BD_HW_IDX_MASK      GENMASK(27, 16)
#define RTK_PCI_TXBD_NUM_H2CQ   0x1328
#define RTK_PCI_TXBD_NUM_MGMTQ  0x380
#define RTK_PCI_TXBD_NUM_BKQ    0x38A
#define RTK_PCI_TXBD_NUM_BEQ    0x388
#define RTK_PCI_TXBD_NUM_VIQ    0x386
#define RTK_PCI_TXBD_NUM_VOQ    0x384
#define RTK_PCI_TXBD_NUM_HI0Q   0x38C
#define RTK_PCI_RXBD_NUM_MPDUQ  0x382
#define RTK_PCI_TXBD_IDX_H2CQ   0x132C
#define RTK_PCI_TXBD_IDX_MGMTQ  0x3B0
#define RTK_PCI_TXBD_IDX_BKQ    0x3AC
#define RTK_PCI_TXBD_IDX_BEQ    0x3A8
#define RTK_PCI_TXBD_IDX_VIQ    0x3A4
#define RTK_PCI_TXBD_IDX_VOQ    0x3A0
#define RTK_PCI_TXBD_IDX_HI0Q   0x3B8
#define RTK_PCI_RXBD_IDX_MPDUQ  0x3B4
#define RTK_PCI_TXBD_RWPTR_CLR  0x39C
#define RTK_PCI_TXBD_H2CQ_CSR   0x1330
#define BIT_CLR_H2CQ_HOST_IDX   BIT(16)
#define BIT_CLR_H2CQ_HW_IDX     BIT(8)
#define RTK_PCI_HIMR0           0x0B0
#define RTK_PCI_HISR0           0x0B4
#define RTK_PCI_HIMR1           0x0B8
#define RTK_PCI_HISR1           0x0BC
#define RTK_PCI_HIMR3           0x10B8
#define RTK_PCI_HISR3           0x10BC
#define IMR_BCNDMAINT_E         BIT(14)
#define IMR_C2HCMD              BIT(10)
#define IMR_HIGHDOK             BIT(7)
#define IMR_MGNTDOK             BIT(6)
#define IMR_BKDOK               BIT(5)
#define IMR_BEDOK               BIT(4)
#define IMR_VIDOK               BIT(3)
#define IMR_VODOK               BIT(2)
#define IMR_ROK                 BIT(0)
#define IMR_TXFOVW              BIT(9)
#define IMR_H2CDOK              BIT(16)
#define RTK_PCI_TXBD_OWN_OFFSET 15
#define RTK_PCI_TXBD_BCN_WORK   0x383
#define RX_TAG_MAX              8192

#define RTWP_RX_NUM             64
#define RTWP_RX_BUF             (11454 + 24)

struct rtw_pci_tx_buffer_desc { __le16 buf_size; __le16 psb_len; __le32 dma; };
struct rtw_pci_rx_buffer_desc { __le16 buf_size; __le16 total_pkt_size; __le32 dma; };

static const u32 rtwp_idx_addr[RTK_MAX_TX_QUEUE_NUM] = {
    [RTW_TX_QUEUE_BK] = RTK_PCI_TXBD_IDX_BKQ,
    [RTW_TX_QUEUE_BE] = RTK_PCI_TXBD_IDX_BEQ,
    [RTW_TX_QUEUE_VI] = RTK_PCI_TXBD_IDX_VIQ,
    [RTW_TX_QUEUE_VO] = RTK_PCI_TXBD_IDX_VOQ,
    [RTW_TX_QUEUE_MGMT] = RTK_PCI_TXBD_IDX_MGMTQ,
    [RTW_TX_QUEUE_HI0] = RTK_PCI_TXBD_IDX_HI0Q,
    [RTW_TX_QUEUE_H2C] = RTK_PCI_TXBD_IDX_H2CQ,
};

static const struct { u32 num; u32 buf; u32 desa; u32 numreg; } rtwp_ring_cfg[RTK_MAX_TX_QUEUE_NUM] = {
    [RTW_TX_QUEUE_BK] = { 16, 2048, RTK_PCI_TXBD_DESA_BKQ, RTK_PCI_TXBD_NUM_BKQ },
    [RTW_TX_QUEUE_BE] = { 64, 2048, RTK_PCI_TXBD_DESA_BEQ, RTK_PCI_TXBD_NUM_BEQ },
    [RTW_TX_QUEUE_VI] = { 16, 2048, RTK_PCI_TXBD_DESA_VIQ, RTK_PCI_TXBD_NUM_VIQ },
    [RTW_TX_QUEUE_VO] = { 16, 2048, RTK_PCI_TXBD_DESA_VOQ, RTK_PCI_TXBD_NUM_VOQ },
    [RTW_TX_QUEUE_BCN] = { 1, 16384, RTK_PCI_TXBD_DESA_BCNQ, 0 },
    [RTW_TX_QUEUE_MGMT] = { 32, 2048, RTK_PCI_TXBD_DESA_MGMTQ, RTK_PCI_TXBD_NUM_MGMTQ },
    [RTW_TX_QUEUE_HI0] = { 8, 2048, RTK_PCI_TXBD_DESA_HI0Q, RTK_PCI_TXBD_NUM_HI0Q },
    [RTW_TX_QUEUE_H2C] = { 16, 512, RTK_PCI_TXBD_DESA_H2CQ, RTK_PCI_TXBD_NUM_H2CQ },
};

static inline u32 avail_desc(u32 wp, u32 rp, u32 len)
{
    return rp > wp ? rp - wp - 1 : len - wp + rp - 1;
}

static u8 rtwp_read8(struct rtw_dev *d, u32 a) { return *(volatile u8 *)(rtwp(d)->mmio + a); }
static u16 rtwp_read16(struct rtw_dev *d, u32 a) { return *(volatile u16 *)(rtwp(d)->mmio + a); }
static u32 rtwp_read32(struct rtw_dev *d, u32 a) { return *(volatile u32 *)(rtwp(d)->mmio + a); }
static void rtwp_write8(struct rtw_dev *d, u32 a, u8 v) { *(volatile u8 *)(rtwp(d)->mmio + a) = v; }
static void rtwp_write16(struct rtw_dev *d, u32 a, u16 v) { *(volatile u16 *)(rtwp(d)->mmio + a) = v; }
static void rtwp_write32(struct rtw_dev *d, u32 a, u32 v) { *(volatile u32 *)(rtwp(d)->mmio + a) = v; }

static void rtwp_free_rings(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);
    u32 q, i;

    for (q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++) {
        struct rtwp_tx_ring *r = &p->tx[q];

        for (i = 0; i < r->len; i++) {
            if (r->skbs && r->skbs[i])
                dev_kfree_skb_any(r->skbs[i]);
            if (r->bufs && r->bufs[i].Va)
                rtwos_dma_free(p->os, &r->bufs[i]);
        }
        kfree(r->skbs);
        kfree(r->bufs);
        if (r->desc.Va)
            rtwos_dma_free(p->os, &r->desc);
        memset(r, 0, sizeof(*r));
    }
    for (i = 0; i < RTWP_RX_NUM; i++)
        if (p->rx.bufs[i].Va)
            rtwos_dma_free(p->os, &p->rx.bufs[i]);
    if (p->rx.desc.Va)
        rtwos_dma_free(p->os, &p->rx.desc);
}

int rtwp_init(struct rtw_dev *rtwdev)
{
    const struct rtw_chip_info *chip = rtwdev->chip;
    struct rtwp *p = rtwp(rtwdev);
    u32 q, i;

    p->irq_mask[0] = IMR_HIGHDOK | IMR_MGNTDOK | IMR_BKDOK | IMR_BEDOK | IMR_VIDOK |
                     IMR_VODOK | IMR_ROK | IMR_BCNDMAINT_E | IMR_C2HCMD;
    p->irq_mask[1] = IMR_TXFOVW;
    p->irq_mask[3] = IMR_H2CDOK;
    spin_lock_init(&p->irq_lock);

    for (q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++) {
        struct rtwp_tx_ring *r = &p->tx[q];

        r->len = rtwp_ring_cfg[q].num;
        r->desc_size = chip->tx_buf_desc_sz;
        if (rtwos_dma_alloc(p->os, r->len * r->desc_size, &r->desc))
            goto fail;
        r->bufs = kcalloc(r->len, sizeof(*r->bufs), GFP_KERNEL);
        r->skbs = kcalloc(r->len, sizeof(*r->skbs), GFP_KERNEL);
        if (!r->bufs || !r->skbs)
            goto fail;
        for (i = 0; i < r->len; i++)
            if (rtwos_dma_alloc(p->os, rtwp_ring_cfg[q].buf, &r->bufs[i]))
                goto fail;
    }

    p->rx.desc_size = chip->rx_buf_desc_sz;
    if (rtwos_dma_alloc(p->os, RTWP_RX_NUM * p->rx.desc_size, &p->rx.desc))
        goto fail;
    for (i = 0; i < RTWP_RX_NUM; i++)
        if (rtwos_dma_alloc(p->os, RTWP_RX_BUF, &p->rx.bufs[i]))
            goto fail;
    return 0;

fail:
    rtw_err(rtwdev, "rtwp: out of DMA memory below 4 GB\n");
    rtwp_free_rings(rtwdev);
    return -ENOMEM;
}

void rtwp_deinit(struct rtw_dev *rtwdev)
{
    rtwp_free_rings(rtwdev);
}

static void rtwp_reset_rx_desc(struct rtwp *p, u32 i)
{
    struct rtw_pci_rx_buffer_desc *bd = (void *)((u8 *)p->rx.desc.Va + i * p->rx.desc_size);

    memset(bd, 0, p->rx.desc_size);
    bd->buf_size = RTWP_RX_BUF;
    bd->dma = (u32)p->rx.bufs[i].Pa;
}

static void rtwp_drop_tx(struct rtwp_tx_ring *r)
{
    u32 i;

    for (i = 0; i < r->len; i++) {
        if (r->skbs[i]) {
            dev_kfree_skb_any(r->skbs[i]);
            r->skbs[i] = NULL;
        }
    }
    r->wp = r->rp = 0;
}

static int rtwp_setup(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);
    u32 q, i;
    u8 tmp;

    tmp = rtw_read8(rtwdev, RTK_PCI_CTRL + 3);
    rtw_write8(rtwdev, RTK_PCI_CTRL + 3, tmp | 0xf7);

    for (q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++) {
        struct rtwp_tx_ring *r = &p->tx[q];

        rtwp_drop_tx(r);
        if (rtwp_ring_cfg[q].numreg)
            rtw_write16(rtwdev, rtwp_ring_cfg[q].numreg, r->len & TRX_BD_IDX_MASK);
        rtw_write32(rtwdev, rtwp_ring_cfg[q].desa, (u32)r->desc.Pa);
    }

    for (i = 0; i < RTWP_RX_NUM; i++)
        rtwp_reset_rx_desc(p, i);
    p->rx.wp = p->rx.rp = 0;
    rtw_write16(rtwdev, RTK_PCI_RXBD_NUM_MPDUQ, RTWP_RX_NUM & TRX_BD_IDX_MASK);
    rtw_write32(rtwdev, RTK_PCI_RXBD_DESA_MPDUQ, (u32)p->rx.desc.Pa);

    rtw_write32(rtwdev, RTK_PCI_TXBD_RWPTR_CLR, 0xffffffff);
    rtw_write32_set(rtwdev, RTK_PCI_TXBD_H2CQ_CSR, BIT_CLR_H2CQ_HOST_IDX | BIT_CLR_H2CQ_HW_IDX);

    /* reset dma and rx tag */
    rtw_write32_set(rtwdev, RTK_PCI_CTRL, BIT_RST_TRXDMA_INTF | BIT_RX_TAG_EN);
    p->rx_tag = 0;
    return 0;
}

static void rtwp_enable_irq(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);

    rtw_write32(rtwdev, RTK_PCI_HIMR0, p->irq_mask[0]);
    rtw_write32(rtwdev, RTK_PCI_HIMR1, p->irq_mask[1]);
    rtw_write32(rtwdev, RTK_PCI_HIMR3, p->irq_mask[3]);
    p->irq_enabled = true;
}

static void rtwp_disable_irq(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);

    rtw_write32(rtwdev, RTK_PCI_HIMR0, 0);
    rtw_write32(rtwdev, RTK_PCI_HIMR1, 0);
    rtw_write32(rtwdev, RTK_PCI_HIMR3, 0);
    p->irq_enabled = false;
}

static int rtwp_start(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);

    spin_lock(&p->irq_lock);
    p->running = true;
    rtwp_enable_irq(rtwdev);
    spin_unlock(&p->irq_lock);
    return 0;
}

static void rtwp_stop(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);
    u32 q;

    spin_lock(&p->irq_lock);
    p->running = false;
    rtwp_disable_irq(rtwdev);
    for (q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++)
        rtwp_drop_tx(&p->tx[q]);
    spin_unlock(&p->irq_lock);
}

static void rtwp_deep_ps(struct rtw_dev *rtwdev, bool enter)
{
    /* LPS deep is never entered: the station layer keeps power save off */
    if (!enter && test_and_clear_bit(RTW_FLAG_LEISURE_PS_DEEP, rtwdev->flags))
        rtw_power_mode_change(rtwdev, false);
}

static void rtwp_link_ps(struct rtw_dev *rtwdev, bool enter)
{
}

static void rtwp_interface_cfg(struct rtw_dev *rtwdev)
{
    if (rtwdev->chip->id == RTW_CHIP_TYPE_8822C && rtwdev->hal.cut_version >= RTW_CHIP_VER_CUT_D)
        rtw_write32_mask(rtwdev, REG_HCI_MIX_CFG, BIT_PCIE_EMAC_PDN_AUX_TO_FAST_CLK, 1);
}

static void rtwp_kick(struct rtw_dev *rtwdev, enum rtw_tx_queue_type q)
{
    rtw_write16(rtwdev, rtwp_idx_addr[q], rtwp(rtwdev)->tx[q].wp & TRX_BD_IDX_MASK);
}

static void rtwp_tx_kick_off(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);
    u32 q;

    spin_lock(&p->irq_lock);
    for (q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++)
        if (test_and_clear_bit(q, p->tx_queued))
            rtwp_kick(rtwdev, q);
    spin_unlock(&p->irq_lock);
}

static u8 rtwp_qsel(struct sk_buff *skb, enum rtw_tx_queue_type q)
{
    switch (q) {
    case RTW_TX_QUEUE_BCN: return TX_DESC_QSEL_BEACON;
    case RTW_TX_QUEUE_H2C: return TX_DESC_QSEL_H2C;
    case RTW_TX_QUEUE_MGMT: return TX_DESC_QSEL_MGMT;
    case RTW_TX_QUEUE_HI0: return TX_DESC_QSEL_HIGH;
    default: return skb->priority;
    }
}

static int rtwp_tx_write_data(struct rtw_dev *rtwdev, struct rtw_tx_pkt_info *pkt_info,
                              struct sk_buff *skb, enum rtw_tx_queue_type q)
{
    const struct rtw_chip_info *chip = rtwdev->chip;
    struct rtwp *p = rtwp(rtwdev);
    struct rtwp_tx_ring *r = &p->tx[q];
    struct rtw_pci_tx_buffer_desc *bd;
    u32 size = skb->len, psb_len, slot;
    u8 *pkt_desc;

    spin_lock(&p->irq_lock);
    if (q == RTW_TX_QUEUE_BCN) {
        if (r->skbs[0]) {
            dev_kfree_skb_any(r->skbs[0]);
            r->skbs[0] = NULL;
        }
        slot = 0;
    } else if (!avail_desc(r->wp, r->rp, r->len)) {
        spin_unlock(&p->irq_lock);
        return -ENOSPC;
    } else {
        slot = r->wp;
    }

    if (size + chip->tx_pkt_desc_sz > r->bufs[slot].Size) {
        spin_unlock(&p->irq_lock);
        rtw_err(rtwdev, "rtwp: %u byte frame does not fit queue %d\n", size, q);
        return -EINVAL;
    }

    pkt_desc = skb_push(skb, chip->tx_pkt_desc_sz);
    memset(pkt_desc, 0, chip->tx_pkt_desc_sz);
    pkt_info->qsel = rtwp_qsel(skb, q);
    rtw_tx_fill_tx_desc(rtwdev, pkt_info, skb);
    memcpy(r->bufs[slot].Va, skb->data, skb->len);

    bd = (void *)((u8 *)r->desc.Va + slot * r->desc_size);
    memset(bd, 0, r->desc_size);
    psb_len = (skb->len - 1) / 128 + 1;
    if (q == RTW_TX_QUEUE_BCN)
        psb_len |= 1 << RTK_PCI_TXBD_OWN_OFFSET;
    bd[0].psb_len = (u16)psb_len;
    bd[0].buf_size = chip->tx_pkt_desc_sz;
    bd[0].dma = (u32)r->bufs[slot].Pa;
    bd[1].buf_size = (u16)size;
    bd[1].dma = (u32)r->bufs[slot].Pa + chip->tx_pkt_desc_sz;
    wmb();

    r->skbs[slot] = skb;
    ((struct rtwp_tx_data *)IEEE80211_SKB_CB(skb)->status.status_driver_data)->sn = pkt_info->sn;
    if (q != RTW_TX_QUEUE_BCN) {
        set_bit(q, p->tx_queued);
        if (++r->wp >= r->len)
            r->wp = 0;
    }
    spin_unlock(&p->irq_lock);
    return 0;
}

static int rtwp_tx_write(struct rtw_dev *rtwdev, struct rtw_tx_pkt_info *pkt_info, struct sk_buff *skb)
{
    return rtwp_tx_write_data(rtwdev, pkt_info, skb, rtw_tx_queue_mapping(skb));
}

static int rtwp_write_data_rsvd_page(struct rtw_dev *rtwdev, u8 *buf, u32 size)
{
    struct rtw_tx_pkt_info pkt_info = {0};
    struct sk_buff *skb;
    int ret;

    skb = rtw_tx_write_data_rsvd_page_get(rtwdev, &pkt_info, buf, size);
    if (!skb)
        return -ENOMEM;

    ret = rtwp_tx_write_data(rtwdev, &pkt_info, skb, RTW_TX_QUEUE_BCN);
    if (ret) {
        dev_kfree_skb_any(skb);
        return ret;
    }

    /* reserved pages go through the beacon queue */
    rtw_write8(rtwdev, RTK_PCI_TXBD_BCN_WORK, rtw_read8(rtwdev, RTK_PCI_TXBD_BCN_WORK) | BIT_PCI_BCNQ_FLAG);
    return 0;
}

static int rtwp_write_data_h2c(struct rtw_dev *rtwdev, u8 *buf, u32 size)
{
    struct rtw_tx_pkt_info pkt_info = {0};
    struct sk_buff *skb;
    int ret;

    skb = rtw_tx_write_data_h2c_get(rtwdev, &pkt_info, buf, size);
    if (!skb)
        return -ENOMEM;

    ret = rtwp_tx_write_data(rtwdev, &pkt_info, skb, RTW_TX_QUEUE_H2C);
    if (ret) {
        dev_kfree_skb_any(skb);
        return ret;
    }
    spin_lock(&rtwp(rtwdev)->irq_lock);
    clear_bit(RTW_TX_QUEUE_H2C, rtwp(rtwdev)->tx_queued);
    rtwp_kick(rtwdev, RTW_TX_QUEUE_H2C);
    spin_unlock(&rtwp(rtwdev)->irq_lock);
    return 0;
}

static void rtwp_flush_queues(struct rtw_dev *rtwdev, u32 queues, bool drop)
{
    u32 q, i;

    for (q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++) {
        if (q == RTW_TX_QUEUE_BCN || q == RTW_TX_QUEUE_H2C || q == RTW_TX_QUEUE_HI0)
            continue;
        for (i = 0; i < 30; i++) {
            u32 hw_rp = FIELD_GET(TRX_BD_IDX_MASK, (u32)rtw_read16(rtwdev, rtwp_idx_addr[q] + 2));

            if (hw_rp == rtwp(rtwdev)->tx[q].wp)
                break;
            udelay(1);
        }
    }
}

static const struct rtw_hci_ops rtwp_ops = {
    .tx_write = rtwp_tx_write,
    .tx_kick_off = rtwp_tx_kick_off,
    .flush_queues = rtwp_flush_queues,
    .setup = rtwp_setup,
    .start = rtwp_start,
    .stop = rtwp_stop,
    .deep_ps = rtwp_deep_ps,
    .link_ps = rtwp_link_ps,
    .interface_cfg = rtwp_interface_cfg,
    .write_data_rsvd_page = rtwp_write_data_rsvd_page,
    .write_data_h2c = rtwp_write_data_h2c,
    .read8 = rtwp_read8,
    .read16 = rtwp_read16,
    .read32 = rtwp_read32,
    .write8 = rtwp_write8,
    .write16 = rtwp_write16,
    .write32 = rtwp_write32,
};

const struct rtw_hci_ops *rtwp_hci_ops(void)
{
    return &rtwp_ops;
}

/* ---------------------------------------------------------------- interrupts */

/* called with irq_lock held: only unhooks the finished frames */
static void rtwp_tx_done(struct rtw_dev *rtwdev, enum rtw_tx_queue_type q, struct sk_buff_head *done)
{
    struct rtwp *p = rtwp(rtwdev);
    struct rtwp_tx_ring *r = &p->tx[q];
    u32 cur_rp = (rtw_read32(rtwdev, rtwp_idx_addr[q]) >> 16) & TRX_BD_IDX_MASK;
    struct sk_buff *skb;

    while (r->rp != cur_rp && cur_rp < r->len) {
        skb = r->skbs[r->rp];
        r->skbs[r->rp] = NULL;
        if (++r->rp >= r->len)
            r->rp = 0;
        if (!skb)
            continue;
        if (q == RTW_TX_QUEUE_H2C)
            skb->priority = 0xffffffff;
        __skb_queue_tail(done, skb);
    }
}

/* without irq_lock: the status path can call back into NDIS and from there into tx */
static void rtwp_tx_complete(struct rtw_dev *rtwdev, struct sk_buff_head *done)
{
    struct sk_buff *skb;

    while ((skb = __skb_dequeue(done))) {
        if (skb->priority == 0xffffffff) {
            dev_kfree_skb_any(skb);
            continue;
        }
        skb_pull(skb, rtwdev->chip->tx_pkt_desc_sz);
        if (IEEE80211_SKB_CB(skb)->flags & IEEE80211_TX_CTL_REQ_TX_STATUS) {
            rtw_tx_report_enqueue(rtwdev, skb, ((struct rtwp_tx_data *)IEEE80211_SKB_CB(skb)->status.status_driver_data)->sn);
            continue;
        }
        ieee80211_tx_status_irqsafe(rtwdev->hw, skb);
    }
}

static u32 rtwp_rx(struct rtw_dev *rtwdev, u32 limit)
{
    const struct rtw_chip_info *chip = rtwdev->chip;
    struct rtwp *p = rtwp(rtwdev);
    struct ieee80211_rx_status rx_status;
    struct rtw_rx_pkt_stat pkt_stat;
    u32 cur_wp, count, done = 0;
    u32 cur_rp = p->rx.rp;

    cur_wp = FIELD_GET(TRX_BD_HW_IDX_MASK, rtw_read32(rtwdev, RTK_PCI_RXBD_IDX_MPDUQ));
    count = cur_wp >= p->rx.wp ? cur_wp - p->rx.wp : RTWP_RX_NUM - (p->rx.wp - cur_wp);
    count = min(count, limit);

    while (count--) {
        struct rtw_pci_rx_buffer_desc *bd = (void *)((u8 *)p->rx.desc.Va + cur_rp * p->rx.desc_size);
        u8 *rx_desc = p->rx.bufs[cur_rp].Va;
        struct sk_buff *new;
        u32 pkt_offset, new_len;

        rmb();
        if (bd->total_pkt_size != p->rx_tag)
            rtw_warn(rtwdev, "rtwp: rx tag mismatch, pci bus timeout?\n");
        p->rx_tag = (p->rx_tag + 1) % RX_TAG_MAX;

        memset(&rx_status, 0, sizeof(rx_status));
        if (rtw_rx_query_rx_desc(rtwdev, rx_desc, &pkt_stat, &rx_status))
            goto next;

        pkt_offset = chip->rx_pkt_desc_sz + pkt_stat.drv_info_sz + pkt_stat.shift;
        new_len = pkt_stat.pkt_len + pkt_offset;
        if (new_len > RTWP_RX_BUF)
            goto next;
        new = dev_alloc_skb(new_len);
        if (!new)
            goto next;
        skb_put_data(new, rx_desc, new_len);

        if (pkt_stat.is_c2h) {
            rtw_fw_c2h_cmd_rx_irqsafe(rtwdev, pkt_offset, new);
        } else {
            skb_pull(new, pkt_offset);
            rtw_update_rx_freq_for_invalid(rtwdev, new, &rx_status, &pkt_stat);
            rtw_rx_stats(rtwdev, pkt_stat.vif, new);
            memcpy(new->cb, &rx_status, sizeof(rx_status));
            ieee80211_rx_irqsafe(rtwdev->hw, new);
            done++;
        }
next:
        rtwp_reset_rx_desc(p, cur_rp);
        if (++cur_rp >= RTWP_RX_NUM)
            cur_rp = 0;
    }

    p->rx.rp = cur_rp;
    p->rx.wp = cur_rp;
    rtw_write16(rtwdev, RTK_PCI_RXBD_IDX_MPDUQ, (u16)p->rx.rp);
    return done;
}

int rtwp_isr(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);

    if (!p->irq_enabled)
        return 0;
    if (!(rtw_read32(rtwdev, RTK_PCI_HISR0) & p->irq_mask[0]) &&
        !(rtw_read32(rtwdev, RTK_PCI_HISR1) & p->irq_mask[1]) &&
        !(rtw_read32(rtwdev, RTK_PCI_HISR3) & p->irq_mask[3]))
        return 0;

    /* no new edge until every HISR bit is cleared, so mask until the DPC ran */
    rtw_write32(rtwdev, RTK_PCI_HIMR0, 0);
    rtw_write32(rtwdev, RTK_PCI_HIMR1, 0);
    rtw_write32(rtwdev, RTK_PCI_HIMR3, 0);
    return 1;
}

void rtwp_dpc(struct rtw_dev *rtwdev)
{
    struct rtwp *p = rtwp(rtwdev);
    struct sk_buff_head done;
    u32 st[4], q;

    skb_queue_head_init(&done);
    spin_lock(&p->irq_lock);
    st[0] = rtw_read32(rtwdev, RTK_PCI_HISR0) & p->irq_mask[0];
    st[1] = rtw_read32(rtwdev, RTK_PCI_HISR1) & p->irq_mask[1];
    st[3] = rtw_read32(rtwdev, RTK_PCI_HISR3) & p->irq_mask[3];
    rtw_write32(rtwdev, RTK_PCI_HISR0, st[0]);
    rtw_write32(rtwdev, RTK_PCI_HISR1, st[1]);
    rtw_write32(rtwdev, RTK_PCI_HISR3, st[3]);

    /* the hardware read index is the truth, a missed DOK bit only delays */
    for (q = 0; q < RTK_MAX_TX_QUEUE_NUM; q++)
        if (q != RTW_TX_QUEUE_BCN)
            rtwp_tx_done(rtwdev, q, &done);
    spin_unlock(&p->irq_lock);
    rtwp_tx_complete(rtwdev, &done);

    /* the ring index is the truth, so poll it even if ROK was not raised */
    while (rtwp_rx(rtwdev, RTWP_RX_NUM))
        ;
    if (st[0] & IMR_C2HCMD)
        rtw_fw_c2h_cmd_isr(rtwdev);

    spin_lock(&p->irq_lock);
    if (p->running)
        rtwp_enable_irq(rtwdev);
    spin_unlock(&p->irq_lock);
}

/* ---------------------------------------------------------------- PCIe PHY parameters */

static void rtwp_dbi_write8(struct rtw_dev *rtwdev, u16 addr, u8 data)
{
    u16 remainder = addr & ~(BITS_DBI_WREN | BITS_DBI_ADDR_MASK);
    u16 write_addr = (addr & BITS_DBI_ADDR_MASK) | u16_encode_bits(BIT(remainder), BITS_DBI_WREN);
    u8 cnt;

    rtw_write8(rtwdev, REG_DBI_WDATA_V1 + remainder, data);
    rtw_write16(rtwdev, REG_DBI_FLAG_V1, write_addr);
    rtw_write8(rtwdev, REG_DBI_FLAG_V1 + 2, BIT_DBI_WFLAG >> 16);
    for (cnt = 0; cnt < RTW_PCI_WR_RETRY_CNT; cnt++) {
        if (!rtw_read8(rtwdev, REG_DBI_FLAG_V1 + 2))
            return;
        udelay(10);
    }
    rtw_warn(rtwdev, "rtwp: DBI write 0x%04x timed out\n", addr);
}

static int rtwp_dbi_read8(struct rtw_dev *rtwdev, u16 addr, u8 *value)
{
    u8 cnt;

    rtw_write16(rtwdev, REG_DBI_FLAG_V1, addr & BITS_DBI_ADDR_MASK);
    rtw_write8(rtwdev, REG_DBI_FLAG_V1 + 2, BIT_DBI_RFLAG >> 16);
    for (cnt = 0; cnt < RTW_PCI_WR_RETRY_CNT; cnt++) {
        if (!rtw_read8(rtwdev, REG_DBI_FLAG_V1 + 2)) {
            *value = rtw_read8(rtwdev, REG_DBI_RDATA_V1 + (addr & 3));
            return 0;
        }
        udelay(10);
    }
    return -EIO;
}

static void rtwp_mdio_write(struct rtw_dev *rtwdev, u8 addr, u16 data, bool g1)
{
    u8 page, cnt;

    rtw_write16(rtwdev, REG_MDIO_V1, data);
    page = addr < RTW_PCI_MDIO_PG_SZ ? 0 : 1;
    page += g1 ? RTW_PCI_MDIO_PG_OFFS_G1 : RTW_PCI_MDIO_PG_OFFS_G2;
    rtw_write8(rtwdev, REG_PCIE_MIX_CFG, addr & BITS_MDIO_ADDR_MASK);
    rtw_write8(rtwdev, REG_PCIE_MIX_CFG + 3, page);
    rtw_write32_mask(rtwdev, REG_PCIE_MIX_CFG, BIT_MDIO_WFLAG_V1, 1);
    for (cnt = 0; cnt < RTW_PCI_WR_RETRY_CNT; cnt++) {
        if (!rtw_read32_mask(rtwdev, REG_PCIE_MIX_CFG, BIT_MDIO_WFLAG_V1))
            return;
        udelay(10);
    }
    rtw_warn(rtwdev, "rtwp: MDIO write 0x%02x timed out\n", addr);
}

void rtwp_phy_cfg(struct rtw_dev *rtwdev)
{
    const struct rtw_chip_info *chip = rtwdev->chip;
    const struct rtw_intf_phy_para *para;
    u16 cut = BIT(0) << rtwdev->hal.cut_version;
    u8 value;
    int i;

    for (i = 0; i < chip->intf_table->n_gen1_para; i++) {
        para = &chip->intf_table->gen1_para[i];
        if (!(para->cut_mask & cut))
            continue;
        if (para->offset == 0xffff)
            break;
        if (para->ip_sel == RTW_IP_SEL_PHY)
            rtwp_mdio_write(rtwdev, (u8)para->offset, para->value, true);
        else
            rtwp_dbi_write8(rtwdev, para->offset, (u8)para->value);
    }
    for (i = 0; i < chip->intf_table->n_gen2_para; i++) {
        para = &chip->intf_table->gen2_para[i];
        if (!(para->cut_mask & cut))
            continue;
        if (para->offset == 0xffff)
            break;
        if (para->ip_sel == RTW_IP_SEL_PHY)
            rtwp_mdio_write(rtwdev, (u8)para->offset, para->value, false);
        else
            rtwp_dbi_write8(rtwdev, para->offset, (u8)para->value);
    }

    /* 8822CE calibrates REFCLK itself */
    if (chip->id == RTW_CHIP_TYPE_8822C)
        rtwp_dbi_write8(rtwdev, RTK_PCIE_CLKDLY_CTRL, 0);

    /* CLKREQ follows the host's link control, ASPM stays off */
    if ((rtwos_pci_link_ctrl(rtwp(rtwdev)->os) & 0x0100) && !rtwp_dbi_read8(rtwdev, RTK_PCIE_LINK_CFG, &value))
        rtwp_dbi_write8(rtwdev, RTK_PCIE_LINK_CFG, value | BIT_CLKREQ_SW_EN);

    if (chip->id == RTW_CHIP_TYPE_8822C && rtwdev->efuse.rfe_option == 5)
        rtw_write32_mask(rtwdev, REG_ANAPARSW_MAC_0, BIT_CF_L_V2, 0x1);
}
