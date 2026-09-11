// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * riscv-veryl EthMac: PIO + store-and-forward FIFO RMII MAC (src/eth_mac.veryl)
 *
 * Register map (see doc/ethernet.md):
 *   +0x00 TX_DATA   W   push the bytes selected by the write strobes (lane 0 first)
 *   +0x04 TX_CTRL   W   [10:0] frame length -> commit; bit 31 = abort
 *   +0x08 TX_STATUS R   [11:0] free bytes, [16] busy, [17] record FIFO full,
 *                       [18] overflow (sticky), [31:24] frames sent
 *   +0x0C RX_STATUS R   [10:0] head frame length, [15] frame available,
 *                       [16] head frame FCS ok, [31:24] RX errors
 *   +0x10 RX_DATA   R   pops up to 4 bytes of the head frame (byte 0 in [7:0])
 *   +0x14 RX_CTRL   W   1 = release the head frame
 *   +0x18 MDIO      RW  [0] MDC, [1] MDIO out, [2] MDIO oe, [3] MDIO in, [4] PHY reset_n
 *   +0x1C IRQ       RW  [0] rx irq enable, [1] tx-done irq enable;
 *                       R [8] rx pending (level), [9] tx-done pending (W1C via bit 9)
 *   +0x28 MAC_LO    RW  station MAC bytes 0..3
 *   +0x2C MAC_HI    RW  [15:0] bytes 4..5, [16] destination filter enable
 *
 * The MAC has no DMA: the CPU moves every word. RX runs under NAPI, the RX
 * interrupt is level ("a frame is available") and is masked while polling.
 * TX is synchronous: a frame is pushed into the TX FIFO from ndo_start_xmit;
 * when the FIFO cannot take another maximum-size frame the queue is stopped
 * and restarted from the TX-done interrupt.
 */
#include <linux/etherdevice.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mdio-bitbang.h>
#include <linux/module.h>
#include <linux/of_mdio.h>
#include <linux/of_net.h>
#include <linux/phy.h>
#include <linux/platform_device.h>
#include <asm/unaligned.h>

#define DRV_NAME "rveth"

#define RVETH_TX_DATA	0x00
#define RVETH_TX_CTRL	0x04
#define RVETH_TX_STATUS	0x08
#define RVETH_RX_STATUS	0x0C
#define RVETH_RX_DATA	0x10
#define RVETH_RX_CTRL	0x14
#define RVETH_MDIO	0x18
#define RVETH_IRQ	0x1C
#define RVETH_MAC_LO	0x28
#define RVETH_MAC_HI	0x2C

#define TX_STATUS_FREE(s)	((s) & 0xFFF)
#define TX_STATUS_REC_FULL	BIT(17)
#define TX_STATUS_OVF		BIT(18)
#define RX_STATUS_LEN(s)	((s) & 0x7FF)
#define RX_STATUS_AVAIL		BIT(15)
#define RX_STATUS_FCS_OK	BIT(16)
#define RX_STATUS_ERRORS(s)	((s) >> 24)
#define MDIO_MDC		BIT(0)
#define MDIO_OUT		BIT(1)
#define MDIO_OE			BIT(2)
#define MDIO_IN			BIT(3)
#define MDIO_RST_N		BIT(4)
#define IRQ_RX_EN		BIT(0)
#define IRQ_TX_EN		BIT(1)
#define IRQ_RX_PENDING		BIT(8)
#define IRQ_TX_PENDING		BIT(9)
#define MAC_HI_FILTER		BIT(16)

#define RVETH_MAX_FRAME		1518
#define RVETH_NAPI_WEIGHT	16

struct rveth {
	void __iomem *base;
	struct net_device *ndev;
	struct device *dev;
	struct napi_struct napi;
	spinlock_t lock;		/* IRQ register (enables + W1C) */
	u32 irq_en;			/* current enable bits */
	struct mdiobb_ctrl bb;
	u32 mdio_shadow;		/* last value written to MDIO */
	struct mii_bus *mii;
	u8 rx_errors;			/* last hardware error counter value */
};

static inline u32 rv_rd(struct rveth *p, u32 off)
{
	return readl_relaxed(p->base + off);
}

static inline void rv_wr(struct rveth *p, u32 off, u32 v)
{
	writel_relaxed(v, p->base + off);
}

/* ---- MDIO bit-bang (PHY reset_n stays asserted high in the shadow) ---- */

static void rveth_mdio_update(struct rveth *p, u32 mask, u32 val)
{
	p->mdio_shadow = (p->mdio_shadow & ~mask) | (val & mask);
	rv_wr(p, RVETH_MDIO, p->mdio_shadow);
}

static void rveth_bb_set_mdc(struct mdiobb_ctrl *ctrl, int level)
{
	struct rveth *p = container_of(ctrl, struct rveth, bb);

	rveth_mdio_update(p, MDIO_MDC, level ? MDIO_MDC : 0);
}

static void rveth_bb_set_mdio_dir(struct mdiobb_ctrl *ctrl, int output)
{
	struct rveth *p = container_of(ctrl, struct rveth, bb);

	rveth_mdio_update(p, MDIO_OE, output ? MDIO_OE : 0);
}

static void rveth_bb_set_mdio_data(struct mdiobb_ctrl *ctrl, int value)
{
	struct rveth *p = container_of(ctrl, struct rveth, bb);

	rveth_mdio_update(p, MDIO_OUT, value ? MDIO_OUT : 0);
}

static int rveth_bb_get_mdio_data(struct mdiobb_ctrl *ctrl)
{
	struct rveth *p = container_of(ctrl, struct rveth, bb);

	return !!(rv_rd(p, RVETH_MDIO) & MDIO_IN);
}

static const struct mdiobb_ops rveth_bb_ops = {
	.owner = THIS_MODULE,
	.set_mdc = rveth_bb_set_mdc,
	.set_mdio_dir = rveth_bb_set_mdio_dir,
	.set_mdio_data = rveth_bb_set_mdio_data,
	.get_mdio_data = rveth_bb_get_mdio_data,
};

static int rveth_mdio_init(struct rveth *p)
{
	struct device_node *np = p->dev->of_node, *mdio_np;
	int err;

	mdio_np = of_get_child_by_name(np, "mdio");
	if (!mdio_np)
		return 0;	/* no MDIO bus described: fixed-link only */

	p->bb.ops = &rveth_bb_ops;
	p->mii = alloc_mdio_bitbang(&p->bb);
	if (!p->mii) {
		of_node_put(mdio_np);
		return -ENOMEM;
	}
	p->mii->name = DRV_NAME "-mdio";
	p->mii->parent = p->dev;
	snprintf(p->mii->id, MII_BUS_ID_SIZE, "%s", dev_name(p->dev));

	dev_dbg(p->dev, "probe: registering MDIO bus\n");
	err = of_mdiobus_register(p->mii, mdio_np);
	dev_dbg(p->dev, "probe: MDIO bus registered (%d)\n", err);
	of_node_put(mdio_np);
	if (err) {
		free_mdio_bitbang(p->mii);
		p->mii = NULL;
	}
	return err;
}

static void rveth_mdio_exit(struct rveth *p)
{
	if (!p->mii)
		return;
	mdiobus_unregister(p->mii);
	free_mdio_bitbang(p->mii);
	p->mii = NULL;
}

/* ---- station address / filter ---- */

static void rveth_set_hw_addr(struct rveth *p)
{
	const u8 *a = p->ndev->dev_addr;
	u32 hi = a[4] | (a[5] << 8);

	if (!(p->ndev->flags & IFF_PROMISC))
		hi |= MAC_HI_FILTER;	/* multicast/broadcast always pass */
	rv_wr(p, RVETH_MAC_LO, a[0] | (a[1] << 8) | (a[2] << 16) | (a[3] << 24));
	rv_wr(p, RVETH_MAC_HI, hi);
}

static void rveth_set_rx_mode(struct net_device *ndev)
{
	rveth_set_hw_addr(netdev_priv(ndev));
}

static int rveth_set_mac_address(struct net_device *ndev, void *addr)
{
	int err = eth_mac_addr(ndev, addr);

	if (err)
		return err;
	rveth_set_hw_addr(netdev_priv(ndev));
	return 0;
}

/* ---- IRQ enables ---- */

static void rveth_irq_write(struct rveth *p, u32 en, u32 clear)
{
	unsigned long flags;

	spin_lock_irqsave(&p->lock, flags);
	p->irq_en = en;
	rv_wr(p, RVETH_IRQ, en | clear);
	spin_unlock_irqrestore(&p->lock, flags);
}

/* ---- RX ---- */

/*
 * Pop `len` bytes of the head frame into `dst`. skb data is normally 2 mod 4
 * aligned (NET_IP_ALIGN), so words are re-packed with a carry instead of
 * byte stores; misaligned stores trap on this CPU.
 */
static void rveth_rx_copy(struct rveth *p, u8 *dst, int len)
{
	void __iomem *reg = p->base + RVETH_RX_DATA;

	if (((uintptr_t)dst & 3) == 2) {
		u16 *h = (u16 *)dst;
		u32 w;

		while (len >= 4) {
			w = readl_relaxed(reg);
			h[0] = w;
			h[1] = w >> 16;
			h += 2;
			len -= 4;
		}
		dst = (u8 *)h;
	} else if (((uintptr_t)dst & 3) == 0) {
		u32 *d = (u32 *)dst;

		while (len >= 4) {
			*d++ = readl_relaxed(reg);
			len -= 4;
		}
		dst = (u8 *)d;
	} else {
		while (len >= 4) {
			put_unaligned_le32(readl_relaxed(reg), dst);
			dst += 4;
			len -= 4;
		}
	}
	if (len > 0) {
		u32 w = readl_relaxed(reg);

		while (len-- > 0) {
			*dst++ = w;
			w >>= 8;
		}
	}
}

static int rveth_poll(struct napi_struct *napi, int budget)
{
	struct rveth *p = container_of(napi, struct rveth, napi);
	struct net_device *ndev = p->ndev;
	int done = 0;
	u32 st;
	u8 errs;

	while (done < budget) {
		struct sk_buff *skb;
		int len;

		st = rv_rd(p, RVETH_RX_STATUS);
		if (!(st & RX_STATUS_AVAIL))
			break;
		len = RX_STATUS_LEN(st);
		if (!(st & RX_STATUS_FCS_OK) || len < ETH_ZLEN || len > RVETH_MAX_FRAME) {
			rv_wr(p, RVETH_RX_CTRL, 1);
			ndev->stats.rx_errors++;
			if (!(st & RX_STATUS_FCS_OK))
				ndev->stats.rx_crc_errors++;
			else
				ndev->stats.rx_length_errors++;
			done++;
			continue;
		}
		skb = netdev_alloc_skb_ip_align(ndev, len);
		if (unlikely(!skb)) {
			rv_wr(p, RVETH_RX_CTRL, 1);
			ndev->stats.rx_dropped++;
			done++;
			continue;
		}
		rveth_rx_copy(p, skb_put(skb, len), len);
		rv_wr(p, RVETH_RX_CTRL, 1);
		skb->protocol = eth_type_trans(skb, ndev);
		ndev->stats.rx_packets++;
		ndev->stats.rx_bytes += len;
		napi_gro_receive(napi, skb);
		done++;
	}

	/* hardware error counter (bad FCS on a dropped frame, overflow, runt) */
	errs = RX_STATUS_ERRORS(st);
	if (errs != p->rx_errors) {
		ndev->stats.rx_fifo_errors += (u8)(errs - p->rx_errors);
		p->rx_errors = errs;
	}

	if (done < budget && napi_complete_done(napi, done))
		rveth_irq_write(p, p->irq_en | IRQ_RX_EN, 0);
	return done;
}

/* ---- TX ---- */

static void rveth_tx_copy(struct rveth *p, const u8 *src, int len)
{
	void __iomem *reg = p->base + RVETH_TX_DATA;

	if (((uintptr_t)src & 3) == 2) {
		const u16 *h = (const u16 *)src;

		while (len >= 4) {
			writel_relaxed(h[0] | ((u32)h[1] << 16), reg);
			h += 2;
			len -= 4;
		}
		src = (const u8 *)h;
	} else if (((uintptr_t)src & 3) == 0) {
		const u32 *s = (const u32 *)src;

		while (len >= 4) {
			writel_relaxed(*s++, reg);
			len -= 4;
		}
		src = (const u8 *)s;
	} else {
		while (len >= 4) {
			writel_relaxed(get_unaligned_le32(src), reg);
			src += 4;
			len -= 4;
		}
	}
	while (len-- > 0)
		writeb_relaxed(*src++, reg);
}

static bool rveth_tx_room(struct rveth *p, int len)
{
	u32 st = rv_rd(p, RVETH_TX_STATUS);

	return !(st & TX_STATUS_REC_FULL) && TX_STATUS_FREE(st) >= len;
}

static netdev_tx_t rveth_start_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct rveth *p = netdev_priv(ndev);
	int len = skb->len;

	if (unlikely(len > RVETH_MAX_FRAME || skb_linearize(skb))) {
		dev_kfree_skb_any(skb);
		ndev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}
	if (unlikely(!rveth_tx_room(p, len))) {
		/* the TX-done interrupt restarts the queue */
		netif_stop_queue(ndev);
		return NETDEV_TX_BUSY;
	}

	rveth_tx_copy(p, skb->data, len);
	rv_wr(p, RVETH_TX_CTRL, len);	/* commit; hardware pads to 60 and adds the FCS */

	ndev->stats.tx_packets++;
	ndev->stats.tx_bytes += len;
	dev_kfree_skb_any(skb);

	if (!rveth_tx_room(p, RVETH_MAX_FRAME))
		netif_stop_queue(ndev);
	return NETDEV_TX_OK;
}

/* ---- interrupt ---- */

static irqreturn_t rveth_interrupt(int irq, void *dev_id)
{
	struct net_device *ndev = dev_id;
	struct rveth *p = netdev_priv(ndev);
	u32 st = rv_rd(p, RVETH_IRQ);
	irqreturn_t ret = IRQ_NONE;

	if ((st & IRQ_RX_PENDING) && (p->irq_en & IRQ_RX_EN)) {
		/* mask the (level) RX interrupt until the poll drains the FIFO */
		rveth_irq_write(p, p->irq_en & ~IRQ_RX_EN, 0);
		napi_schedule(&p->napi);
		ret = IRQ_HANDLED;
	}
	if (st & IRQ_TX_PENDING) {
		rveth_irq_write(p, p->irq_en, IRQ_TX_PENDING);
		if (netif_queue_stopped(ndev) && rveth_tx_room(p, RVETH_MAX_FRAME))
			netif_wake_queue(ndev);
		ret = IRQ_HANDLED;
	}
	return ret;
}

/* ---- PHY ---- */

static void rveth_adjust_link(struct net_device *ndev)
{
	/* RMII at 100 Mbps is fixed in hardware; nothing to program */
	phy_print_status(ndev->phydev);
}

/* ---- open / stop ---- */

static void rveth_drain_rx(struct rveth *p)
{
	int guard = 64;

	while (guard-- && (rv_rd(p, RVETH_RX_STATUS) & RX_STATUS_AVAIL))
		rv_wr(p, RVETH_RX_CTRL, 1);
}

static int rveth_open(struct net_device *ndev)
{
	struct rveth *p = netdev_priv(ndev);
	int err;

	rveth_set_hw_addr(p);
	rveth_drain_rx(p);
	rv_wr(p, RVETH_TX_CTRL, BIT(31));	/* abort any half-pushed frame */
	p->rx_errors = RX_STATUS_ERRORS(rv_rd(p, RVETH_RX_STATUS));
	rveth_irq_write(p, 0, IRQ_TX_PENDING);

	if (!of_phy_get_and_connect(ndev, p->dev->of_node, rveth_adjust_link)) {
		netdev_err(ndev, "no PHY (phy-handle or fixed-link)\n");
		return -ENODEV;
	}

	err = request_irq(ndev->irq, rveth_interrupt, 0, ndev->name, ndev);
	if (err) {
		phy_disconnect(ndev->phydev);
		return err;
	}

	napi_enable(&p->napi);
	rveth_irq_write(p, IRQ_RX_EN | IRQ_TX_EN, 0);
	phy_start(ndev->phydev);
	netif_start_queue(ndev);
	return 0;
}

static int rveth_stop(struct net_device *ndev)
{
	struct rveth *p = netdev_priv(ndev);

	netif_stop_queue(ndev);
	phy_stop(ndev->phydev);
	rveth_irq_write(p, 0, IRQ_TX_PENDING);
	napi_disable(&p->napi);
	free_irq(ndev->irq, ndev);
	phy_disconnect(ndev->phydev);
	return 0;
}

static const struct net_device_ops rveth_netdev_ops = {
	.ndo_open		= rveth_open,
	.ndo_stop		= rveth_stop,
	.ndo_start_xmit		= rveth_start_xmit,
	.ndo_set_rx_mode	= rveth_set_rx_mode,
	.ndo_set_mac_address	= rveth_set_mac_address,
	.ndo_validate_addr	= eth_validate_addr,
	.ndo_eth_ioctl		= phy_do_ioctl_running,
};

/* ---- probe / remove ---- */

static int rveth_probe(struct platform_device *pdev)
{
	struct net_device *ndev;
	struct rveth *p;
	int irq, err;

	ndev = devm_alloc_etherdev(&pdev->dev, sizeof(*p));
	if (!ndev)
		return -ENOMEM;
	SET_NETDEV_DEV(ndev, &pdev->dev);
	platform_set_drvdata(pdev, ndev);
	p = netdev_priv(ndev);
	p->ndev = ndev;
	p->dev = &pdev->dev;
	spin_lock_init(&p->lock);

	p->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(p->base))
		return PTR_ERR(p->base);

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	ndev->irq = irq;

	/* quiet hardware: interrupts off, PHY out of reset, MDIO idle */
	rveth_irq_write(p, 0, IRQ_TX_PENDING);
	p->mdio_shadow = MDIO_RST_N;
	rv_wr(p, RVETH_MDIO, p->mdio_shadow);

	err = of_get_mac_address(pdev->dev.of_node, ndev->dev_addr);
	if (err) {
		eth_hw_addr_random(ndev);
		dev_info(&pdev->dev, "using random MAC %pM\n", ndev->dev_addr);
	}

	ndev->netdev_ops = &rveth_netdev_ops;
	ndev->min_mtu = ETH_MIN_MTU;
	ndev->max_mtu = ETH_DATA_LEN;
	netif_napi_add(ndev, &p->napi, rveth_poll, RVETH_NAPI_WEIGHT);

	err = rveth_mdio_init(p);
	if (err) {
		dev_err(&pdev->dev, "MDIO bus registration failed: %d\n", err);
		return err;
	}

	dev_dbg(&pdev->dev, "probe: registering netdev\n");
	err = register_netdev(ndev);
	if (err) {
		rveth_mdio_exit(p);
		return err;
	}
	netdev_info(ndev, "riscv-veryl EthMac at %pa, irq %d, MAC %pM\n",
		    &pdev->resource[0].start, irq, ndev->dev_addr);
	return 0;
}

static int rveth_remove(struct platform_device *pdev)
{
	struct net_device *ndev = platform_get_drvdata(pdev);
	struct rveth *p = netdev_priv(ndev);

	unregister_netdev(ndev);
	rveth_mdio_exit(p);
	return 0;
}

static const struct of_device_id rveth_of_match[] = {
	{ .compatible = "riscv-veryl,eth-mac" },
	{ }
};
MODULE_DEVICE_TABLE(of, rveth_of_match);

static struct platform_driver rveth_driver = {
	.probe = rveth_probe,
	.remove = rveth_remove,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = rveth_of_match,
	},
};
module_platform_driver(rveth_driver);

MODULE_DESCRIPTION("riscv-veryl EthMac (RMII, PIO) network driver");
MODULE_LICENSE("GPL");
