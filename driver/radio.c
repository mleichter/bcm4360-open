// SPDX-License-Identifier: GPL-2.0-only
/*
 * PHY and radio register access (spec: register-access.md) and radio
 * power-up with RC calibration (spec: bring-up.md phase 9).
 */
#include <linux/delay.h>
#include <linux/iopoll.h>

#include "bcm4360.h"

/* --- access; a flush read before every write (register-access.md) --- */

u16 bcm4360_phy_read(struct bcm4360_dev *dev, u16 reg)
{
	d11_write16(dev, D11_PHY_ADDR, reg);
	return d11_read16(dev, D11_PHY_DATA);
}

void bcm4360_phy_write(struct bcm4360_dev *dev, u16 reg, u16 val)
{
	d11_read16(dev, D11_PHY_VERSION);
	d11_write32(dev, D11_PHY_ADDR, (u32)val << 16 | reg);
}

void bcm4360_phy_mod(struct bcm4360_dev *dev, u16 reg, u16 mask, u16 val)
{
	u16 old;

	d11_write16(dev, D11_PHY_ADDR, reg);
	old = d11_read16(dev, D11_PHY_DATA);
	d11_write16(dev, D11_PHY_DATA, (old & ~mask) | (val & mask));
}

u16 bcm4360_radio_read(struct bcm4360_dev *dev, u16 reg)
{
	d11_write16(dev, D11_RADIO_ADDR, reg);
	return d11_read16(dev, D11_RADIO_DATA);
}

void bcm4360_radio_write(struct bcm4360_dev *dev, u16 reg, u16 val)
{
	d11_read32(dev, D11_MACCTL);
	d11_write16(dev, D11_RADIO_ADDR, reg);
	d11_write16(dev, D11_RADIO_DATA, val);
}

void bcm4360_radio_mod(struct bcm4360_dev *dev, u16 reg, u16 mask, u16 val)
{
	u16 old = bcm4360_radio_read(dev, reg);

	bcm4360_radio_write(dev, reg, (old & ~mask) | (val & mask));
}

static void radio_set(struct bcm4360_dev *dev, u16 reg, u16 bits)
{
	bcm4360_radio_mod(dev, reg, bits, bits);
}

static void radio_clr(struct bcm4360_dev *dev, u16 reg, u16 bits)
{
	bcm4360_radio_mod(dev, reg, bits, 0);
}

/* --- 9a: preamble --- */

static void bcm4360_cc_bracket(struct bcm4360_dev *dev, u32 val)
{
	u32 base = dev->cc->base;

	bcm4360_write32(dev, base + CC_UNKNOWN_140, 0);
	bcm4360_write32(dev, base + CC_UNKNOWN_144, val);
	bcm4360_write32(dev, base + CC_UNKNOWN_140, 0x40000000);
}

/* --- 9b: power-up --- */

/* radio revision 4, in this order */
static const u16 radio2069_r4_pwrup[][2] = {
	{ 0x63a, 0x0000 }, { 0x63d, 0x000f }, { 0x645, 0x3000 },
	{ 0x646, 0x0303 }, { 0x647, 0x36e2 }, { 0x649, 0x6000 },
	{ 0x64a, 0x0003 }, { 0x65e, 0x0ff4 }, { 0x666, 0x0b2d },
	{ 0x667, 0x03ff }, { 0x115, 0x3337 }, { 0x117, 0x1337 },
	{ 0x718, 0x7777 }, { 0x71c, 0x1000 }, { 0x726, 0x0100 },
	{ 0x727, 0x0002 }, { 0x761, 0x0100 }, { 0x407, 0x8382 },
	{ 0x55e, 0x0020 }, { 0x885, 0x0700 }, { 0x8e9, 0x01ce },
	{ 0x8ea, 0x00ff }, { 0x8ec, 0x06ff }, { 0x972, 0x0600 },
};

static void bcm4360_radio_pwrup(struct bcm4360_dev *dev)
{
	u16 o, c;
	int i;

	o = bcm4360_phy_read(dev, 0x728);
	c = bcm4360_phy_read(dev, 0x408) & 0xfc38;
	bcm4360_phy_write(dev, 0x415, 0);
	bcm4360_phy_write(dev, 0x40e, 0);
	bcm4360_phy_write(dev, 0x40c, 0x2000);
	bcm4360_phy_write(dev, 0x408, c);
	bcm4360_phy_write(dev, 0x417, 0);
	bcm4360_phy_write(dev, 0x416, 0x000d);
	bcm4360_phy_write(dev, 0x728, o & 0x7e7f);
	bcm4360_phy_write(dev, 0x720, bcm4360_phy_read(dev, 0x720) | 0x0180);

	bcm4360_phy_write(dev, 0x408, c);
	bcm4360_phy_write(dev, 0x408, c | 1);
	udelay(1);
	bcm4360_phy_write(dev, 0x408, c);

	for (i = 0; i < ARRAY_SIZE(radio2069_r4_pwrup); i++)
		bcm4360_radio_write(dev, radio2069_r4_pwrup[i][0],
				    radio2069_r4_pwrup[i][1]);
	if (dev->srom.boardflags & BIT(1))	/* step 5 */
		radio_set(dev, 0x8ea, 0x0100);

	radio_set(dev, 0x96b, 0x0800);
	radio_set(dev, 0x96b, 0x4000);
	radio_set(dev, 0x96c, 0x0800);
	radio_set(dev, 0x96b, 0x8000);
	radio_set(dev, 0x96b, 0x1000);
	radio_set(dev, 0x96b, 0x0004);
	radio_set(dev, 0x407, 0x0002);
	radio_set(dev, 0x55e, 0x0010);

	for (i = 0; i < BCM4360_RF_CORES; i++) {
		bcm4360_radio_mod(dev, RADIO_CORE(0x126, i), 0x0300, 0x0100);
		bcm4360_radio_mod(dev, RADIO_CORE(0x127, i), 0x0003, 0x0002);
		radio_clr(dev, RADIO_CORE(0x06f, i), 0x0004);
		radio_clr(dev, RADIO_CORE(0x06f, i), 0x0001);
		radio_clr(dev, RADIO_CORE(0x06f, i), 0x0002);
		radio_clr(dev, RADIO_CORE(0x065, i), 0x0001);
	}

	radio_clr(dev, 0x40c, 0x0010);
	bcm4360_phy_write(dev, 0x408, c | 6);
	udelay(100);
	radio_set(dev, 0x40c, 0x0010);

	bcm4360_phy_write(dev, 0x417, 0x000d);
	bcm4360_phy_write(dev, 0x408, c | 2);
	bcm4360_phy_write(dev, 0x728, o | 0x0180);
	udelay(100);
	bcm4360_phy_write(dev, 0x417, 0x0004);
	bcm4360_phy_write(dev, 0x728, o & 0xfeff);

	bcm4360_phy_mod(dev, 0x16b, 0x0400, 0);
	udelay(3);
	bcm4360_phy_write(dev, 0x175, 0);
	udelay(3);
}

/* --- 9c: regulator start --- */

static int bcm4360_radio_regulator(struct bcm4360_dev *dev)
{
	u16 v;
	int i, err;

	radio_set(dev, 0x8ea, 0x0040);
	radio_set(dev, 0x8ea, 0x0080);
	radio_clr(dev, 0x8ed, 0x0600);
	radio_clr(dev, 0x8ed, 0x1800);
	radio_set(dev, 0x548, 0x0001);
	for (i = 0x549; i <= 0x54c; i++)
		bcm4360_radio_write(dev, i, 0);
	radio_clr(dev, 0x40b, 0x0001);
	udelay(1);
	radio_set(dev, 0x40b, 0x0001);
	err = read_poll_timeout_atomic(bcm4360_radio_read, v, v & 0x0008, 10,
				       1000, true, dev, 0x40b);
	radio_clr(dev, 0x548, 0x0001);
	radio_clr(dev, 0x8ea, 0x0040);
	radio_clr(dev, 0x8ea, 0x0080);
	radio_clr(dev, 0x40b, 0x0001);
	if (err)
		dev_err(&dev->pdev->dev, "radio regulator not ready (%04x)\n", v);
	else
		dev_info(&dev->pdev->dev, "radio regulator ready (%04x)\n", v);
	return err;
}

/* --- 9d: RC calibration --- */

struct rccal_pass {
	u8 bit12;
	u8 sel;		/* radio[0x410] bits 3-4 */
	u8 hi;		/* radio[0x411] bits 8-15 */
	u16 val;	/* radio[0x412] */
};

/* radio revision 4 */
static const struct rccal_pass rccal_r4[] = {
	{ 1, 0, 0x1c, 0x014a },
	{ 0, 2, 0x70, 0x0101 },
	{ 0, 1, 0x40, 0x011a },
};
#define RCCAL_R4_SCALE	0xc1

static int bcm4360_rccal(struct bcm4360_dev *dev)
{
	int pass, i, err, ret = 0;
	u16 v;

	dev->rc_bw = 0x80;	/* defaults if a pass fails (chanset.md) */
	dev->rc_cap = 0x0c;
	radio_set(dev, 0x8ea, 0x0080);
	bcm4360_radio_mod(dev, 0x8ed, 0x0600, 0x0400);

	for (pass = 0; pass < ARRAY_SIZE(rccal_r4); pass++) {
		const struct rccal_pass *p = &rccal_r4[pass];

		bcm4360_radio_mod(dev, 0x410, 0x1000, p->bit12 << 12);
		bcm4360_radio_mod(dev, 0x410, 0x0018, p->sel << 3);
		bcm4360_radio_mod(dev, 0x411, 0xff00, p->hi << 8);
		bcm4360_radio_write(dev, 0x412, p->val);
		if (pass == 2) {
			for (i = 0; i < BCM4360_RF_CORES; i++) {
				radio_clr(dev, RADIO_CORE(0x11d, i), 0x0004);
				radio_set(dev, RADIO_CORE(0x171, i), 0x2000);
			}
		}
		radio_clr(dev, 0x410, 0x0001);
		udelay(1);
		radio_set(dev, 0x410, 0x0001);
		udelay(35);
		radio_set(dev, 0x411, 0x0001);
		err = read_poll_timeout(bcm4360_radio_read, v, v & 0x0010,
					100, 10000, true, dev, 0x413);
		radio_clr(dev, 0x411, 0x0001);

		if (err) {
			dev_err(&dev->pdev->dev, "rc calibration pass %d timed out\n",
				pass);
			ret = err;
		} else if (pass == 0) {
			u16 lo = bcm4360_radio_read(dev, 0x414);
			u16 hi = bcm4360_radio_read(dev, 0x415);

			dev->rc_bw = ((u32)(u16)(hi - lo) * RCCAL_R4_SCALE >> 8) & 0xff;
			dev_info(&dev->pdev->dev,
				 "rc cal pass 0: %04x..%04x -> %u (trace: 164)\n",
				 lo, hi, dev->rc_bw);
		} else if (pass == 1) {
			u16 r = bcm4360_radio_read(dev, 0x416) & 0x1f;

			for (i = 0; i < BCM4360_RF_CORES; i++) {
				bcm4360_radio_mod(dev, RADIO_CORE(0x126, i), 0x1f, r);
				bcm4360_radio_mod(dev, RADIO_CORE(0x043, i), 0x1f, r);
			}
			dev_info(&dev->pdev->dev, "rc cal pass 1: %u (trace: 10)\n", r);
		} else {
			dev->rc_cap = (bcm4360_radio_read(dev, 0x416) >> 5) & 0x1f;
			dev_info(&dev->pdev->dev, "rc cal pass 2: %u (trace: 15)\n",
				 dev->rc_cap);
		}
		if (pass == 2) {
			for (i = 0; i < BCM4360_RF_CORES; i++)
				radio_clr(dev, RADIO_CORE(0x171, i), 0x2000);
		}
		radio_clr(dev, 0x410, 0x0001);
	}
	radio_clr(dev, 0x8ea, 0x0080);
	return ret;
}

int bcm4360_radio_up(struct bcm4360_dev *dev)
{
	u16 rev = bcm4360_radio_read(dev, 0x0000);
	u16 id = bcm4360_radio_read(dev, 0x0001);
	int err;

	if (id != 0x2069 || rev != 4) {
		dev_err(&dev->pdev->dev, "radio %04x rev %u: only 2069 rev 4 is specified\n",
			id, rev);
		return -ENODEV;
	}

	/* 9a */
	bcm4360_shm_write16(dev, SHM_SHARED, 0xa0, 0x1001);
	d11_write16(dev, D11_UNKNOWN_3E6, 0);
	bcm4360_cc_bracket(dev, 0x1000);
	bcm4360_cc_bracket(dev, 0x1200);

	/* 9b-9d */
	dev->state = BCM4360_RADIO_ON;
	bcm4360_radio_pwrup(dev);
	err = bcm4360_radio_regulator(dev);
	if (err)
		return err;
	return bcm4360_rccal(dev);
}

/* 9e */
void bcm4360_radio_down(struct bcm4360_dev *dev)
{
	bcm4360_phy_write(dev, PHY_BCAST | 0x73e, 0x1c00);
	bcm4360_phy_write(dev, PHY_BCAST | 0x739, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x73a, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x725, 0x1fff);
	bcm4360_phy_write(dev, PHY_BCAST | 0x729, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x721, 0xffff);
	bcm4360_phy_write(dev, PHY_BCAST | 0x728, 0);
	bcm4360_phy_write(dev, PHY_BCAST | 0x720, 0x03ff);
	bcm4360_phy_mod(dev, 0x408, 0x0002, 0);
	bcm4360_phy_write(dev, 0x417, 0);
	bcm4360_phy_write(dev, 0x416, 0x0001);
	dev->state = BCM4360_DMA_ON;
}
