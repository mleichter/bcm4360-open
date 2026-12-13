// SPDX-License-Identifier: GPL-2.0-only
/*
 * D11 MAC core: enable/disable (phase 5), identification (phase 6),
 * microcode and initial values (phase 7), MAC settings (phase 8a, 8b, 8d).
 * Spec: docs/spec/bring-up.md, firmware.md.
 */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/iopoll.h>

#include "bcm4360.h"

/* phase 8a, values for D11 revision 42 */
#define FIFO7_UNITS		0x002a
#define FIFO_UNITS_REV42	0x000b
#define FIFO_54C_REV42		0x0020
#define FIFO_550		0x740c
#define FIFO_COMMIT		0x0010
#define BUFTBL_ENTRIES		42
#define BUF_POLL_US		200

/* --- phase 5/6 --- */

bool bcm4360_d11_is_up(struct bcm4360_dev *dev)
{
	u32 w = dev->d11->wrap;
	u32 ioctl = bcm4360_read32(dev, w + BCMA_IOCTL);
	u32 reset = bcm4360_read32(dev, w + BCMA_RESET_CTL);
	u32 iost = bcm4360_read32(dev, w + BCMA_IOST);

	dev_info(&dev->pdev->dev, "d11 wrapper: ioctl %08x iost %08x resetctl %08x\n",
		 ioctl, iost, reset);
	return ioctl != ~0U && reset != ~0U &&
	       (ioctl & BCMA_IOCTL_CLK) && !(reset & BCMA_RESET_CTL_RESET);
}

static void bcm4360_d11_ioctl(struct bcm4360_dev *dev, u32 val)
{
	bcm4360_write32(dev, dev->d11->wrap + BCMA_IOCTL, val);
	bcm4360_read32(dev, dev->d11->wrap + BCMA_IOCTL);
	udelay(10);
}

static int bcm4360_d11_force_ht(struct bcm4360_dev *dev)
{
	u32 v;
	int err;

	v = d11_read32(dev, D11_CLKCTLST);
	d11_write32(dev, D11_CLKCTLST, v | BCMA_CLKCTLST_FORCEHT);
	err = read_poll_timeout_atomic(d11_read32, v, v & BCMA_CLKCTLST_HAVEHT,
				       10, BCM4360_HT_TIMEOUT_US, false,
				       dev, D11_CLKCTLST);
	if (err)
		dev_err(&dev->pdev->dev, "d11: no HT clock (clkctlst %08x)\n", v);
	return err;
}

int bcm4360_d11_enable(struct bcm4360_dev *dev)
{
	u32 w = dev->d11->wrap;

	bcm4360_write32(dev, w + BCMA_IOCTL,
			D11_IOCTL_PHY_CLK | BCMA_IOCTL_FGC | BCMA_IOCTL_CLK);
	bcm4360_read32(dev, w + BCMA_IOCTL);
	bcm4360_write32(dev, w + BCMA_RESET_CTL, BCMA_RESET_CTL_RESET);
	udelay(1);
	bcm4360_write32(dev, w + BCMA_RESET_CTL, 0);
	udelay(1);
	bcm4360_write32(dev, w + BCMA_IOCTL, D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_read32(dev, w + BCMA_IOCTL);
	udelay(1);
	dev->state = BCM4360_CORE_ON;
	return bcm4360_d11_force_ht(dev);
}

void bcm4360_d11_disable(struct bcm4360_dev *dev)
{
	bcm4360_write32(dev, dev->d11->wrap + BCMA_RESET_CTL, BCMA_RESET_CTL_RESET);
	udelay(10);
	bcm4360_write32(dev, dev->d11->wrap + BCMA_IOCTL, 0);
	dev->state = BCM4360_DOWN;
}

void bcm4360_report_d11(struct bcm4360_dev *dev, bool radio_id)
{
	u16 phyver, radio_rev, radio_id_reg;

	dev_info(&dev->pdev->dev, "d11: clkctlst %08x\n",
		 d11_read32(dev, D11_CLKCTLST));

	phyver = d11_read16(dev, D11_PHY_VERSION);
	dev_info(&dev->pdev->dev, "phy version %04x: type %u rev %u analog %u\n",
		 phyver, (phyver >> 8) & 0xf, phyver & 0xff, phyver >> 12);
	if (!radio_id)
		return;
	radio_rev = bcm4360_radio_read(dev, 0x0000);
	radio_id_reg = bcm4360_radio_read(dev, 0x0001);
	dev_info(&dev->pdev->dev, "radio id %04x rev %u\n", radio_id_reg, radio_rev);
}

/* --- MAC control and shared memory --- */

/* Keep the last written value: phase 8b modifies it, not a read-back. */
void bcm4360_macctl_write(struct bcm4360_dev *dev, u32 val)
{
	dev->macctl = val;
	d11_write32(dev, D11_MACCTL, val);
}

void bcm4360_macctl_mod(struct bcm4360_dev *dev, u32 mask, u32 val)
{
	bcm4360_macctl_write(dev, (dev->macctl & ~mask) | (val & mask));
}

static u32 bcm4360_shm_ctl(u16 routing, u16 offset)
{
	return ((u32)routing << 16) | offset;
}

/*
 * Shared memory takes byte offsets (control word = offset >> 2, bit 1
 * selects the high half); the other routings take a word index.
 */
static u16 bcm4360_shm_select(struct bcm4360_dev *dev, u16 routing, u16 off)
{
	if (routing == SHM_SHARED) {
		d11_write32(dev, D11_SHM_CONTROL, bcm4360_shm_ctl(routing, off >> 2));
		return (off & 2) ? D11_SHM_DATA_HI : D11_SHM_DATA;
	}
	d11_write32(dev, D11_SHM_CONTROL, bcm4360_shm_ctl(routing, off));
	return D11_SHM_DATA;
}

u16 bcm4360_shm_read16(struct bcm4360_dev *dev, u16 routing, u16 off)
{
	return d11_read16(dev, bcm4360_shm_select(dev, routing, off));
}

void bcm4360_shm_write16(struct bcm4360_dev *dev, u16 routing, u16 off, u16 val)
{
	d11_write16(dev, bcm4360_shm_select(dev, routing, off), val);
}

/* --- phase 7 --- */

/* Validate the whole image first, then write it (spec: firmware.md). */
static int bcm4360_write_initvals(struct bcm4360_dev *dev, const char *name)
{
	const struct bcm4360_initval *iv;
	const struct firmware *fw;
	size_t n, i, count = 0;
	int err;

	err = request_firmware(&fw, name, &dev->pdev->dev);
	if (err) {
		dev_err(&dev->pdev->dev, "%s missing; see tools/bcm4360-fwcutter.py\n",
			name);
		return err;
	}
	err = -EINVAL;
	if (fw->size % sizeof(*iv))
		goto bad;
	iv = (const struct bcm4360_initval *)fw->data;
	n = fw->size / sizeof(*iv);
	for (i = 0; i < n; i++) {
		u16 off = le16_to_cpu(iv[i].offset), width = le16_to_cpu(iv[i].width);

		if (off == INITVAL_END)
			break;
		if ((width != 2 && width != 4) || off % width || off >= D11_REG_END)
			goto bad;
		count++;
	}
	if (i == n)
		goto bad;	/* no end marker */

	for (i = 0; i < count; i++) {
		u16 off = le16_to_cpu(iv[i].offset);
		u32 val = le32_to_cpu(iv[i].value);

		if (le16_to_cpu(iv[i].width) == 2)
			d11_write16(dev, off, val);
		else
			d11_write32(dev, off, val);
	}
	dev_info(&dev->pdev->dev, "%s: %zu entries written\n", name, count);
	err = 0;
	goto out;
bad:
	dev_err(&dev->pdev->dev, "%s: malformed (entry %zu)\n", name, i);
out:
	release_firmware(fw);
	return err;
}

static int bcm4360_ucode_upload(struct bcm4360_dev *dev)
{
	const struct firmware *fw;
	const __le32 *words;
	size_t i;
	int err;

	err = request_firmware(&fw, BCM4360_FW_UCODE, &dev->pdev->dev);
	if (err) {
		dev_err(&dev->pdev->dev, "%s missing; see tools/bcm4360-fwcutter.py\n",
			BCM4360_FW_UCODE);
		return err;
	}
	if (fw->size != BCM4360_UCODE_SIZE) {
		dev_err(&dev->pdev->dev, "%s: size %zu, expected %u\n",
			BCM4360_FW_UCODE, fw->size, BCM4360_UCODE_SIZE);
		err = -EINVAL;
		goto out;
	}
	d11_write32(dev, D11_SHM_CONTROL,
		    bcm4360_shm_ctl(SHM_UCODE | SHM_AUTOINC_W | SHM_AUTOINC_R, 0));
	words = (const __le32 *)fw->data;
	for (i = 0; i < fw->size / 4; i++)
		d11_write32(dev, D11_SHM_DATA, le32_to_cpu(words[i]));
out:
	release_firmware(fw);
	return err;
}

/* Steps 2-11 of phase 7, then "After the start". Core must be enabled. */
int bcm4360_ucode_start(struct bcm4360_dev *dev)
{
	u32 reason = 0, tmpl0;
	int err, i;

	/* steps 2-8 */
	bcm4360_d11_ioctl(dev, D11_IOCTL_DAC_1 | D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, D11_IOCTL_DAC_1 | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, D11_IOCTL_DAC_1 | D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_macctl_write(dev, MACCTL_AWAKE | MACCTL_IHR_ENABLED);
	err = bcm4360_d11_force_ht(dev);
	if (err)
		return err;
	bcm4360_d11_ioctl(dev, D11_IOCTL_DAC_1 | D11_IOCTL_BW_20MHZ |
			  D11_IOCTL_PHY_RESET | D11_IOCTL_PHY_CLK |
			  BCMA_IOCTL_FGC | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, D11_IOCTL_DAC_1 | D11_IOCTL_BW_20MHZ | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, D11_IOCTL_DAC_1 | D11_IOCTL_BW_20MHZ |
			  D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	d11_write16(dev, D11_UNKNOWN_3E6, 0);
	d11_write32(dev, D11_IRQ_MASK, 0);
	bcm4360_d11_ioctl(dev, D11_IOCTL_GMODE | D11_IOCTL_DAC_1 |
			  D11_IOCTL_BW_20MHZ | D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_macctl_write(dev, MACCTL_AWAKE | MACCTL_IHR_ENABLED | MACCTL_PSM_JMP0);

	/* step 9 */
	err = bcm4360_ucode_upload(dev);
	if (err)
		return err;

	/* steps 10-11 */
	d11_write32(dev, D11_IRQ_REASON, ~0U);
	bcm4360_macctl_write(dev, MACCTL_AWAKE | MACCTL_INFRA |
			     MACCTL_IHR_ENABLED | MACCTL_PSM_RUN);
	dev->state = BCM4360_PSM_RUNNING;
	err = read_poll_timeout_atomic(d11_read32, reason,
				       reason & IRQ_MAC_SUSPENDED, 10,
				       BCM4360_PSM_TIMEOUT_US, false,
				       dev, D11_IRQ_REASON);
	if (err) {
		dev_err(&dev->pdev->dev, "microcode did not start (irq reason %08x, macctl %08x)\n",
			reason, d11_read32(dev, D11_MACCTL));
		return err;
	}
	dev_info(&dev->pdev->dev, "microcode running (irq reason %08x)\n", reason);

	/* after the start: clear the receive address match table, initvals */
	for (i = 0; i < SHM_RCMTA_WORDS; i++) {
		d11_write32(dev, D11_SHM_CONTROL, bcm4360_shm_ctl(SHM_RCMTA, i));
		d11_write32(dev, D11_SHM_DATA, 0);
	}
	err = bcm4360_write_initvals(dev, BCM4360_FW_INITVALS);
	if (err)
		return err;

	d11_write32(dev, D11_TMPL_ADDR, 0);
	tmpl0 = d11_read32(dev, D11_TMPL_DATA);
	dev_info(&dev->pdev->dev,
		 "after initvals: shm[0x14] %04x (expect 00b4), tmpl[0] %08x (expect 00000094), macctl %08x, irq reason %08x\n",
		 bcm4360_shm_read16(dev, SHM_SHARED, 0x14), tmpl0,
		 d11_read32(dev, D11_MACCTL), d11_read32(dev, D11_IRQ_REASON));
	return 0;
}

void bcm4360_psm_halt(struct bcm4360_dev *dev)
{
	bcm4360_macctl_write(dev, MACCTL_AWAKE | MACCTL_IHR_ENABLED);
	dev->state = BCM4360_CORE_ON;
}

/* --- phase 8a: TX buffer memory --- */

static int bcm4360_poll16(struct bcm4360_dev *dev, u16 reg, u16 busy, u16 *val)
{
	return read_poll_timeout_atomic(d11_read16, *val, !(*val & busy), 10,
					BUF_POLL_US, false, dev, reg);
}

static int bcm4360_txbuf_setup(struct bcm4360_dev *dev)
{
	static const u8 fifo_order[] = { 7, 0, 1, 2, 3, 4, 5 };
	u32 caps = d11_read32(dev, D11_HWCAP);
	u16 units = (caps >> 1) & 0xffc, v;
	int i, err;

	d11_write16(dev, D11_BUF_SIZE, units);
	d11_write16(dev, D11_BUF_CMD, 0x0005);
	err = bcm4360_poll16(dev, D11_BUF_CMD, 0x0001, &v);
	if (err) {
		dev_err(&dev->pdev->dev, "tx buffer init busy (%04x)\n", v);
		return err;
	}

	for (i = 0; i < ARRAY_SIZE(fifo_order); i++) {
		u8 f = fifo_order[i];
		bool f7 = f == 7;
		u16 x = f7 ? FIFO7_UNITS : FIFO_UNITS_REV42;
		u16 y = f7 ? FIFO7_UNITS : 2 * x;

		d11_write16(dev, D11_FIFO_54A, f7 ? FIFO7_UNITS : units - FIFO7_UNITS);
		d11_write16(dev, D11_FIFO_54C, f7 ? FIFO7_UNITS : FIFO_54C_REV42);
		d11_write16(dev, D11_FIFO_SEL, x);
		d11_write16(dev, D11_FIFO_54E, (y - 4) << 8 | y);
		d11_write16(dev, D11_FIFO_550, FIFO_550);
		d11_write16(dev, D11_FIFO_COMMIT, FIFO_COMMIT | f);
	}

	for (i = 0; i < BUFTBL_ENTRIES; i++) {
		u16 b = min(i + 2, BUFTBL_ENTRIES - 1);

		d11_write16(dev, D11_BUFTBL_IDX, i);
		d11_write16(dev, D11_BUFTBL_B, b);
		d11_write16(dev, D11_BUFTBL_A, b + 1 - i);
		d11_write16(dev, D11_BUFTBL_CMD, 0x8007 | i << 4);
		err = bcm4360_poll16(dev, D11_BUFTBL_CMD, BUFTBL_BUSY, &v);
		if (err) {
			dev_err(&dev->pdev->dev, "buffer table entry %d busy (%04x)\n",
				i, v);
			return err;
		}
	}
	dev_info(&dev->pdev->dev, "tx buffer: %u units, 7 fifos, %d table entries\n",
		 units, BUFTBL_ENTRIES);
	return 0;
}

/* --- phase 8a + 8b --- */

int bcm4360_mac_setup(struct bcm4360_dev *dev)
{
	u32 caps;
	int err;

	err = bcm4360_txbuf_setup(dev);
	if (err)
		return err;

	bcm4360_shm_write16(dev, SHM_SHARED, 0x80, 0x0008);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x5c, 0x000a);
	d11_write32(dev, D11_UNKNOWN_100, 0x01000000);
	bcm4360_macctl_mod(dev, 0x40060000, 0x40020000);
	d11_write32(dev, D11_UNKNOWN_188, 0x80000000);
	d11_write32(dev, D11_UNKNOWN_18C, 0x02000000);
	d11_write32(dev, D11_IRQ_REASON, 0x00004000);
	d11_write32(dev, D11_FIFO0_INTMASK, 0x00010000);
	bcm4360_d11_ioctl(dev, bcm4360_read32(dev, dev->d11->wrap + BCMA_IOCTL) |
			  D11_IOCTL_MACPHY_CLK);
	d11_write16(dev, D11_PWRUP_DELAY, 1500);	/* todo: derive from PMU */

	caps = d11_read32(dev, D11_HWCAP);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x16, dev->d11->rev);
	bcm4360_shm_write16(dev, SHM_SHARED, 0xc0, caps & 0xffff);
	bcm4360_shm_write16(dev, SHM_SHARED, 0xc2, caps >> 16);
	bcm4360_shm_write16(dev, SHM_SCRATCH, 6, 7);	/* retry limits, inferred */
	bcm4360_shm_write16(dev, SHM_SCRATCH, 7, 6);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x44, 0x0003);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x46, 0x0002);
	d11_write16(dev, D11_UNKNOWN_688, d11_read16(dev, D11_UNKNOWN_688) & 0x0fff);
	d11_write16(dev, D11_UNKNOWN_69C, 0x0001);

	dev_info(&dev->pdev->dev, "mac settings: macctl %08x ioctl %08x\n",
		 d11_read32(dev, D11_MACCTL),
		 bcm4360_read32(dev, dev->d11->wrap + BCMA_IOCTL));
	return 0;
}

/* --- phase 8d and the band-specific initial values --- */

/* chanset.md "Host flags" */
static const u16 mhf_shm[BCM4360_MHF_WORDS] = { 0x5e, 0x60, 0x62, 0x78, 0xd4 };
static const u16 mhf_init_2g[BCM4360_MHF_WORDS] = {
	0x0110, 0x0000, 0x1140, 0x0000, 0x0081
};
static const u16 mhf_init_5g[BCM4360_MHF_WORDS] = {
	0x0100, 0x0000, 0x0040, 0x0000, 0x0080
};

static void mhf_write_all(struct bcm4360_dev *dev, bool g5)
{
	int i;

	dev->mhf_5g = g5;
	for (i = 0; i < BCM4360_MHF_WORDS; i++)
		bcm4360_shm_write16(dev, SHM_SHARED, mhf_shm[i], dev->mhf[g5][i]);
}

void bcm4360_mhf(struct bcm4360_dev *dev, unsigned int word, u16 mask, u16 val,
		 unsigned int bands)
{
	u16 old = dev->mhf[dev->mhf_5g][word];
	int b;

	for (b = 0; b < 2; b++)
		if (bands & (b ? BCM4360_MHF_5G : BCM4360_MHF_2G))
			dev->mhf[b][word] = (dev->mhf[b][word] & ~mask) | val;
	if (dev->mhf_live && dev->mhf[dev->mhf_5g][word] != old)
		bcm4360_shm_write16(dev, SHM_SHARED, mhf_shm[word],
				    dev->mhf[dev->mhf_5g][word]);
}

int bcm4360_mac_finish(struct bcm4360_dev *dev)
{
	dev_info(&dev->pdev->dev, "shm[0x92] %04x (expect 0acc)\n",
		 bcm4360_shm_read16(dev, SHM_SHARED, 0x92));
	/*
	 * 0x78c-0x790 take the station's MAC address. Its SPROM location is
	 * not specified yet, and nothing is sent or received at this stage,
	 * so it stays zero for now.
	 */
	bcm4360_shm_write16(dev, SHM_SHARED, 0x78c, 0);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x78e, 0);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x790, 0);
	bcm4360_shm_read16(dev, SHM_SHARED, 0x8e);

	d11_write16(dev, D11_MACCLK_LO, 0x614b);	/* todo: derive from PLL */
	d11_write16(dev, D11_MACCLK_HI, 0x0006);

	memcpy(dev->mhf[0], mhf_init_2g, sizeof(mhf_init_2g));
	memcpy(dev->mhf[1], mhf_init_5g, sizeof(mhf_init_5g));
	mhf_write_all(dev, false);
	dev->mhf_live = true;

	return bcm4360_write_initvals(dev, BCM4360_FW_BSINITVALS);
}

/*
 * tx.md "Response rates": entry offsets by PLCP rate code, in the order of
 * the BCM4360_RR_* bits (1, 2, 5.5, 11, then 6 ... 54 Mbit/s).
 */
static const u16 rr_off[12] = {
	0x220 + 2 * 0xa, 0x220 + 2 * 0x4, 0x220 + 2 * 0x7, 0x220 + 2 * 0xe,
	0x1e0 + 2 * 0xb, 0x1e0 + 2 * 0xf, 0x1e0 + 2 * 0xa, 0x1e0 + 2 * 0xe,
	0x1e0 + 2 * 0x9, 0x1e0 + 2 * 0xd, 0x1e0 + 2 * 0x8, 0x1e0 + 2 * 0xc,
};

/* highest rate of the same modulation in mask not above rate i, or -1 */
static int rr_pick(int i, u16 mask)
{
	int j, lo = i < 4 ? 0 : 4, best = -1;

	for (j = lo; j <= i; j++)
		if (mask & BIT(j))
			best = j;
	return best;
}

void bcm4360_set_resp_rates(struct bcm4360_dev *dev, bool g5, u16 basic)
{
	int i, r;

	if (!dev->resp_blk_ok) {	/* still the initial values */
		for (i = 0; i < 12; i++)
			dev->resp_blk[i] = bcm4360_shm_read16(dev, SHM_SHARED,
							      rr_off[i]);
		dev->resp_blk_ok = true;
	}
	for (i = g5 ? 4 : 0; i < 12; i++) {
		r = rr_pick(i, basic);
		if (r < 0)
			r = rr_pick(i, BCM4360_RR_MANDATORY);
		bcm4360_shm_write16(dev, SHM_SHARED, rr_off[i], dev->resp_blk[r]);
	}
}

/*
 * tx.md "Transmit cores". wl writes 7 (all cores) for every group; with
 * data frames on core 0 only and power control for one core, that breaks
 * transmission here (2026-12-13), so the initial values stay by default.
 */
static int txcshm = -1;
module_param(txcshm, int, 0644);
MODULE_PARM_DESC(txcshm, "Debug: core mask (1-7) written for every rate group of the microcode's transmit-core table; -1 = keep the initial values");

void bcm4360_set_txcores(struct bcm4360_dev *dev)
{
	int i, m = READ_ONCE(txcshm);

	if (m < 1 || m > 7)
		return;
	for (i = 0; i < 5; i++)
		bcm4360_shm_write16(dev, SHM_SHARED, 0x5d4 + 2 * i, m);
	if (dev->pdev->subsystem_vendor == 0x106b)
		bcm4360_shm_write16(dev, SHM_SHARED, 0x5de, 0);
}

/* tx.md "Slot time"; the caller suspends the MAC */
void bcm4360_set_slot(struct bcm4360_dev *dev, bool g5, bool short_slot)
{
	short_slot |= g5;
	d11_write16(dev, D11_IFS_SLOT, short_slot ? 0x0207 : 0x0212);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x10, short_slot ? 9 : 20);
}

/*
 * chanset.md "Band init sequence". full: band change, steps 2-10 (step 1,
 * the G-mode bit, is the caller's); otherwise steps 4-10 after the first
 * channel set at init.
 */
int bcm4360_mac_band_init(struct bcm4360_dev *dev, bool g5, bool full)
{
	u16 phyver;
	int err;

	phyver = d11_read16(dev, D11_PHY_VERSION);
	if (full) {
		mhf_write_all(dev, g5);
		err = bcm4360_write_initvals(dev, BCM4360_FW_BSINITVALS);
		if (err)
			return err;
	}
	bcm4360_shm_write16(dev, SHM_SCRATCH, 3, 15);		/* cwmin */
	bcm4360_shm_write16(dev, SHM_SCRATCH, 4, 1023);		/* cwmax */
	/* slot time; 2.4 GHz: long until a BSS asks for short */
	dev->short_slot = false;
	bcm4360_set_slot(dev, g5, false);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x52, (phyver >> 8) & 0xf);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x50, phyver & 0xff);
	/* Bluetooth coexistence is on (host flags); field 1, or 2 by boardflags2 */
	bcm4360_shm_write16(dev, SHM_SHARED, 0x22,
			    (bcm4360_shm_read16(dev, SHM_SHARED, 0x22) & 0xfc3f) |
			    (dev->srom.boardflags2 & BIT(23) ? 0x0080 : 0x0040));
	bcm4360_shm_write16(dev, SHM_SHARED, 0x94, 0x0200);
	bcm4360_mhf(dev, 4, 0x0008, g5 ? 0x0008 : 0, BCM4360_MHF_BOTH);
	bcm4360_shm_write16(dev, SHM_SHARED, 0x64, 0x0480);
	bcm4360_set_txcores(dev);
	/* tx.md "Response rates": no network yet, the mandatory rates */
	bcm4360_set_resp_rates(dev, g5, BCM4360_RR_MANDATORY);
	return 0;
}
