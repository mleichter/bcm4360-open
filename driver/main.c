// SPDX-License-Identifier: GPL-2.0-only
/*
 * bcm4360: open driver for the Broadcom BCM4360 802.11ac chip.
 *
 * Hardware probe stage (see docs/spec/bring-up.md, phases 1-6):
 *
 *  - default (active=0): read-only. Identifies the chip, walks the
 *    enumeration ROM, reads ChipCommon/PMU capabilities and the SPROM, and
 *    reports the D11 core's reset and clock state. D11 registers are only
 *    read if the core is already out of reset with its clock enabled.
 *  - active=1: additionally takes the D11 core through the wrapper enable
 *    sequence with the PHY clock flag, requests the HT clock, and reads the
 *    PHY version and the radio ID registers.
 *  - ucode=1 (implies active): phase 7. Uploads the microcode from
 *    /lib/firmware/bcm4360-open/ucode42.bin, starts the PSM and waits for
 *    the "MAC suspended" handshake, clears the receive address match table,
 *    writes the initial values (initvals42.bin) and checks a few of them,
 *    then halts the PSM and puts the D11 core back into reset.
 *
 * Nothing here touches the radio's transmit path. Bus mastering stays off,
 * so the microcode cannot reach host memory.
 */

#include <linux/bcma/bcma.h>
#include <linux/bcma/bcma_driver_chipcommon.h>
#include <linux/bcma/bcma_regs.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/module.h>
#include <linux/pci.h>

static bool active;
module_param(active, bool, 0444);
MODULE_PARM_DESC(active, "Enable the D11 core and read PHY/radio IDs (default: read-only)");

static bool ucode;
module_param(ucode, bool, 0444);
MODULE_PARM_DESC(ucode, "Upload and start the D11 microcode, then stop it (implies active)");

#define BCM4360_FW_UCODE	"bcm4360-open/ucode42.bin"
#define BCM4360_FW_INITVALS	"bcm4360-open/initvals42.bin"
#define BCM4360_UCODE_SIZE	43400

#define BCM4360_ENUM_BASE	0x18000000	/* ChipCommon on the backplane */
#define BCM4360_WIN_MASK	(~(u32)(BCMA_CORE_SIZE - 1))
#define BCM4360_EROM_MAX	512		/* entries, sanity limit */
#define BCM4360_MAX_CORES	16
#define BCM4360_SPROM_OFF	0x0800		/* ChipCommon SPROM shadow */
#define BCM4360_SPROM_WORDS	128

/* Enumeration ROM entry format (spec: bring-up.md phase 1, BCMA standard) */
#define EROM_VALID		0x00000001
#define EROM_TAG		0x0000000e
#define EROM_TAG_CI		0x00000000
#define EROM_TAG_MP		0x00000002
#define EROM_TAG_ADDR		0x00000004
#define EROM_END		0x0000000f
#define EROM_CIA_ID(e)		(((e) >> 8) & 0xfff)
#define EROM_CIA_MANUF(e)	(((e) >> 20) & 0xfff)
#define EROM_CIB_REV(e)		(((e) >> 24) & 0xff)
#define EROM_ADDR_AG32		0x00000008	/* 64-bit address follows */
#define EROM_ADDR_SZ(e)		(((e) >> 4) & 0x3)
#define EROM_ADDR_SZ_SZD	3		/* size descriptor follows */
#define EROM_ADDR_TYPE(e)	(((e) >> 6) & 0x3)
#define EROM_ADDR_TYPE_SLAVE	0
#define EROM_ADDR_TYPE_SWRAP	2
#define EROM_ADDR_TYPE_MWRAP	3
#define EROM_ADDR_PORT(e)	(((e) >> 8) & 0xf)
#define EROM_SIZE_SG32		0x00000008	/* 64-bit size follows */

/* D11 core registers (spec: register-access.md) */
#define D11_CLKCTLST		BCMA_CLKCTLST
#define D11_PHY_VERSION		0x03e0
#define D11_RADIO_ADDR		0x03d8
#define D11_RADIO_DATA		0x03da

/* D11 wrapper I/O control core flags (spec: bring-up.md phases 5 and 7) */
#define D11_IOCTL_PHY_CLK	0x0004
#define D11_IOCTL_PHY_RESET	0x0008
#define D11_IOCTL_BW_20MHZ	0x0040
#define D11_IOCTL_DAC_1		0x0100
#define D11_IOCTL_GMODE		0x2000

/* D11 MAC registers (spec: bring-up.md phase 7) */
#define D11_MACCTL		0x0120
#define  MACCTL_PSM_RUN		0x00000002
#define  MACCTL_PSM_JMP0	0x00000004
#define  MACCTL_IHR_ENABLED	0x00000400
#define  MACCTL_INFRA		0x00020000
#define  MACCTL_AWAKE		0x04000000
#define D11_IRQ_REASON		0x0128
#define  IRQ_MAC_SUSPENDED	0x00000001
#define D11_IRQ_MASK		0x012c
#define D11_SHM_CONTROL		0x0160
#define D11_SHM_DATA		0x0164
#define D11_SHM_DATA_HI		0x0166
#define  SHM_UCODE		0x0000
#define  SHM_SHARED		0x0001
#define  SHM_SCRATCH		0x0002
#define  SHM_RCMTA		0x0004
#define  SHM_RCMTA_WORDS	128
#define  SHM_AUTOINC_W		0x0100
#define  SHM_AUTOINC_R		0x0200
#define D11_UNKNOWN_3E6		0x03e6
#define D11_TMPL_ADDR		0x0130
#define D11_TMPL_DATA		0x0134
#define D11_REG_END		0x1000		/* initvals must stay inside */

/* initial-values entry (spec: firmware.md) */
struct bcm4360_initval {
	__le16 offset;
	__le16 width;
	__le32 value;
} __packed;
#define INITVAL_END		0xffff

#define BCM4360_PSM_TIMEOUT_US	20000

#define BCM4360_HT_TIMEOUT_US	10000

struct bcm4360_core {
	u16 id;
	u16 manuf;
	u8 rev;
	u32 base;
	u32 wrap;
};

struct bcm4360_dev {
	struct pci_dev *pdev;
	void __iomem *regs;
	u32 saved_win;
	u32 cur_win;
	struct bcm4360_core cores[BCM4360_MAX_CORES];
	int ncores;
};

/* --- backplane access through the BAR0 core window --- */

static int bcm4360_set_window(struct bcm4360_dev *dev, u32 addr)
{
	u32 win = addr & BCM4360_WIN_MASK, check;
	int err;

	if (win == dev->cur_win)
		return 0;
	err = pci_write_config_dword(dev->pdev, BCMA_PCI_BAR0_WIN, win);
	if (!err)
		err = pci_read_config_dword(dev->pdev, BCMA_PCI_BAR0_WIN, &check);
	if (err)
		return pcibios_err_to_errno(err);
	if (check != win) {
		dev_err(&dev->pdev->dev, "BAR0 window stuck at %08x (wanted %08x)\n",
			check, win);
		return -EIO;
	}
	dev->cur_win = win;
	return 0;
}

static u32 bcm4360_read32(struct bcm4360_dev *dev, u32 addr)
{
	if (bcm4360_set_window(dev, addr))
		return ~0U;
	return ioread32(dev->regs + (addr & ~BCM4360_WIN_MASK));
}

static u16 bcm4360_read16(struct bcm4360_dev *dev, u32 addr)
{
	if (bcm4360_set_window(dev, addr))
		return 0xffff;
	return ioread16(dev->regs + (addr & ~BCM4360_WIN_MASK));
}

static void bcm4360_write32(struct bcm4360_dev *dev, u32 addr, u32 val)
{
	if (bcm4360_set_window(dev, addr))
		return;
	iowrite32(val, dev->regs + (addr & ~BCM4360_WIN_MASK));
}

static void bcm4360_write16(struct bcm4360_dev *dev, u32 addr, u16 val)
{
	if (bcm4360_set_window(dev, addr))
		return;
	iowrite16(val, dev->regs + (addr & ~BCM4360_WIN_MASK));
}

/* --- phase 1: enumeration ROM --- */

static struct bcm4360_core *bcm4360_find_core(struct bcm4360_dev *dev, u16 id)
{
	int i;

	for (i = 0; i < dev->ncores; i++)
		if (dev->cores[i].id == id && dev->cores[i].base)
			return &dev->cores[i];
	return NULL;
}

static int bcm4360_scan_erom(struct bcm4360_dev *dev, u32 erom)
{
	struct bcm4360_core *core = NULL;
	unsigned int i = 0;

	while (i < BCM4360_EROM_MAX) {
		u32 e = bcm4360_read32(dev, erom + 4 * i++);

		if (e == ~0U)
			return -EIO;
		if (e == EROM_END)
			return 0;
		if (!(e & EROM_VALID))
			continue;

		switch (e & EROM_TAG) {
		case EROM_TAG_CI: {
			u32 cib = bcm4360_read32(dev, erom + 4 * i++);

			if (dev->ncores == BCM4360_MAX_CORES) {
				core = NULL;
				break;
			}
			core = &dev->cores[dev->ncores++];
			core->id = EROM_CIA_ID(e);
			core->manuf = EROM_CIA_MANUF(e);
			core->rev = EROM_CIB_REV(cib);
			break;
		}
		case EROM_TAG_MP:
			break;
		case EROM_TAG_ADDR: {
			u32 addr = e & BCM4360_WIN_MASK;
			unsigned int type = EROM_ADDR_TYPE(e);

			if (e & EROM_ADDR_AG32)
				i++;	/* high address word: unused below 4 GiB */
			if (EROM_ADDR_SZ(e) == EROM_ADDR_SZ_SZD) {
				u32 sz = bcm4360_read32(dev, erom + 4 * i++);

				if (sz & EROM_SIZE_SG32)
					i++;
			}
			if (!core)
				break;
			if (type == EROM_ADDR_TYPE_SLAVE && EROM_ADDR_PORT(e) == 0 &&
			    !core->base)
				core->base = addr;
			if ((type == EROM_ADDR_TYPE_MWRAP ||
			     type == EROM_ADDR_TYPE_SWRAP) && !core->wrap)
				core->wrap = addr;
			break;
		}
		}
	}
	dev_warn(&dev->pdev->dev, "enumeration ROM has no end marker\n");
	return -EIO;
}

/* --- phase 2/3: ChipCommon, PMU, SPROM --- */

static void bcm4360_report_chipcommon(struct bcm4360_dev *dev,
				      struct bcm4360_core *cc)
{
	u16 sprom[BCM4360_SPROM_WORDS];
	int i;

	dev_info(&dev->pdev->dev,
		 "chipcommon: cap %08x pmu-cap %08x clkctlst %08x\n",
		 bcm4360_read32(dev, cc->base + BCMA_CC_CAP),
		 bcm4360_read32(dev, cc->base + BCMA_CC_PMU_CAP),
		 bcm4360_read32(dev, cc->base + BCMA_CLKCTLST));

	for (i = 0; i < BCM4360_SPROM_WORDS; i++)
		sprom[i] = bcm4360_read16(dev, cc->base + BCM4360_SPROM_OFF + 2 * i);
	/* Board/subsystem words only; the SPROM also holds the MAC address. */
	dev_info(&dev->pdev->dev,
		 "sprom: %04x %04x %04x %04x ... last %04x\n",
		 sprom[0], sprom[1], sprom[2], sprom[3],
		 sprom[BCM4360_SPROM_WORDS - 1]);
}

/* --- phase 5/6: D11 core --- */

static bool bcm4360_d11_up(struct bcm4360_dev *dev, struct bcm4360_core *d11)
{
	u32 ioctl = bcm4360_read32(dev, d11->wrap + BCMA_IOCTL);
	u32 reset = bcm4360_read32(dev, d11->wrap + BCMA_RESET_CTL);
	u32 iost = bcm4360_read32(dev, d11->wrap + BCMA_IOST);

	dev_info(&dev->pdev->dev, "d11 wrapper: ioctl %08x iost %08x resetctl %08x\n",
		 ioctl, iost, reset);
	return ioctl != ~0U && reset != ~0U &&
	       (ioctl & BCMA_IOCTL_CLK) && !(reset & BCMA_RESET_CTL_RESET);
}

static void bcm4360_d11_enable(struct bcm4360_dev *dev, struct bcm4360_core *d11)
{
	u32 w = d11->wrap;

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
}

static int bcm4360_d11_force_ht(struct bcm4360_dev *dev, struct bcm4360_core *d11)
{
	u32 reg = d11->base + D11_CLKCTLST, v;
	int t;

	v = bcm4360_read32(dev, reg);
	bcm4360_write32(dev, reg, v | BCMA_CLKCTLST_FORCEHT);
	for (t = 0; t < BCM4360_HT_TIMEOUT_US; t += 10) {
		v = bcm4360_read32(dev, reg);
		if (v & BCMA_CLKCTLST_HAVEHT)
			return 0;
		udelay(10);
	}
	dev_err(&dev->pdev->dev, "d11: no HT clock (clkctlst %08x)\n", v);
	return -ETIMEDOUT;
}

static void bcm4360_report_d11(struct bcm4360_dev *dev, struct bcm4360_core *d11)
{
	u16 phyver, radio_rev, radio_id;

	dev_info(&dev->pdev->dev, "d11: clkctlst %08x\n",
		 bcm4360_read32(dev, d11->base + D11_CLKCTLST));

	/* phase 6 (spec: hardware.md, register-access.md) */
	phyver = bcm4360_read16(dev, d11->base + D11_PHY_VERSION);
	dev_info(&dev->pdev->dev, "phy version %04x: type %u rev %u analog %u\n",
		 phyver, (phyver >> 8) & 0xf, phyver & 0xff, phyver >> 12);

	if (!active)
		return;
	bcm4360_write16(dev, d11->base + D11_RADIO_ADDR, 0x0000);
	radio_rev = bcm4360_read16(dev, d11->base + D11_RADIO_DATA);
	bcm4360_write16(dev, d11->base + D11_RADIO_ADDR, 0x0001);
	radio_id = bcm4360_read16(dev, d11->base + D11_RADIO_DATA);
	dev_info(&dev->pdev->dev, "radio id %04x rev %u\n", radio_id, radio_rev);
}

/* --- phase 7: microcode --- */

static void bcm4360_d11_ioctl(struct bcm4360_dev *dev, struct bcm4360_core *d11,
			      u32 val)
{
	bcm4360_write32(dev, d11->wrap + BCMA_IOCTL, val);
	bcm4360_read32(dev, d11->wrap + BCMA_IOCTL);
	udelay(10);
}

static u32 bcm4360_shm_ctl(u16 routing, u16 offset)
{
	return ((u32)routing << 16) | offset;
}

static u32 bcm4360_shm_read32(struct bcm4360_dev *dev, struct bcm4360_core *d11,
			      u16 routing, u16 offset)
{
	u32 lo, hi;

	bcm4360_write32(dev, d11->base + D11_SHM_CONTROL,
			bcm4360_shm_ctl(routing, offset));
	lo = bcm4360_read16(dev, d11->base + D11_SHM_DATA);
	hi = bcm4360_read16(dev, d11->base + D11_SHM_DATA_HI);
	return hi << 16 | lo;
}

/* Validate the whole image first, then write it (spec: firmware.md). */
static int bcm4360_write_initvals(struct bcm4360_dev *dev, struct bcm4360_core *d11,
				  const char *name)
{
	const struct bcm4360_initval *iv;
	const struct firmware *fw;
	size_t n, i, count = 0;
	int err;

	err = request_firmware(&fw, name, &dev->pdev->dev);
	if (err) {
		dev_err(&dev->pdev->dev, "%s missing\n", name);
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
		u32 addr = d11->base + le16_to_cpu(iv[i].offset);
		u32 val = le32_to_cpu(iv[i].value);

		if (le16_to_cpu(iv[i].width) == 2)
			bcm4360_write16(dev, addr, val);
		else
			bcm4360_write32(dev, addr, val);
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

/* After the start handshake (spec: bring-up.md phase 7, "After the start") */
static int bcm4360_post_start(struct bcm4360_dev *dev, struct bcm4360_core *d11)
{
	const u32 base = d11->base;
	u32 shm5, tmpl0, scratch;
	int i, err;

	for (i = 0; i < SHM_RCMTA_WORDS; i++) {
		bcm4360_write32(dev, base + D11_SHM_CONTROL, bcm4360_shm_ctl(SHM_RCMTA, i));
		bcm4360_write32(dev, base + D11_SHM_DATA, 0);
	}

	err = bcm4360_write_initvals(dev, d11, BCM4360_FW_INITVALS);
	if (err)
		return err;

	/* Spot checks: the first shared-memory word and the first template
	 * word the initial values set, and whether the PSM is still alive. */
	shm5 = bcm4360_shm_read32(dev, d11, SHM_SHARED, 5);
	bcm4360_write32(dev, base + D11_TMPL_ADDR, 0);
	tmpl0 = bcm4360_read32(dev, base + D11_TMPL_DATA);
	bcm4360_write32(dev, base + D11_SHM_CONTROL, bcm4360_shm_ctl(SHM_SCRATCH, 9));
	scratch = bcm4360_read16(dev, base + D11_SHM_DATA);
	dev_info(&dev->pdev->dev,
		 "after initvals: shm[5] %08x (expect 000000b4), tmpl[0] %08x (expect 00000094), scratch[9] %04x, macctl %08x, irq reason %08x\n",
		 shm5, tmpl0, scratch, bcm4360_read32(dev, base + D11_MACCTL),
		 bcm4360_read32(dev, base + D11_IRQ_REASON));
	return 0;
}

static int bcm4360_ucode_test(struct bcm4360_dev *dev, struct bcm4360_core *d11)
{
	const u32 base = d11->base;
	const struct firmware *fw;
	const __le32 *words;
	u32 reason = 0, scratch;
	int err, t;
	size_t i;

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

	/* steps 2-8 (core enable, step 1, already done) */
	bcm4360_d11_ioctl(dev, d11, D11_IOCTL_DAC_1 | D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, d11, D11_IOCTL_DAC_1 | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, d11, D11_IOCTL_DAC_1 | D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_write32(dev, base + D11_MACCTL, MACCTL_AWAKE | MACCTL_IHR_ENABLED);
	err = bcm4360_d11_force_ht(dev, d11);
	if (err)
		goto out;
	bcm4360_d11_ioctl(dev, d11, D11_IOCTL_DAC_1 | D11_IOCTL_BW_20MHZ |
			  D11_IOCTL_PHY_RESET | D11_IOCTL_PHY_CLK |
			  BCMA_IOCTL_FGC | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, d11, D11_IOCTL_DAC_1 | D11_IOCTL_BW_20MHZ | BCMA_IOCTL_CLK);
	bcm4360_d11_ioctl(dev, d11, D11_IOCTL_DAC_1 | D11_IOCTL_BW_20MHZ |
			  D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_write16(dev, base + D11_UNKNOWN_3E6, 0);
	bcm4360_write32(dev, base + D11_IRQ_MASK, 0);
	bcm4360_d11_ioctl(dev, d11, D11_IOCTL_GMODE | D11_IOCTL_DAC_1 |
			  D11_IOCTL_BW_20MHZ | D11_IOCTL_PHY_CLK | BCMA_IOCTL_CLK);
	bcm4360_write32(dev, base + D11_MACCTL,
			MACCTL_AWAKE | MACCTL_IHR_ENABLED | MACCTL_PSM_JMP0);

	/* step 9: upload */
	bcm4360_write32(dev, base + D11_SHM_CONTROL,
			bcm4360_shm_ctl(SHM_UCODE | SHM_AUTOINC_W | SHM_AUTOINC_R, 0));
	words = (const __le32 *)fw->data;
	for (i = 0; i < fw->size / 4; i++)
		bcm4360_write32(dev, base + D11_SHM_DATA, le32_to_cpu(words[i]));

	/* steps 10-11: start and wait for the handshake */
	bcm4360_write32(dev, base + D11_IRQ_REASON, ~0U);
	bcm4360_write32(dev, base + D11_MACCTL, MACCTL_AWAKE | MACCTL_INFRA |
			MACCTL_IHR_ENABLED | MACCTL_PSM_RUN);
	for (t = 0; t < BCM4360_PSM_TIMEOUT_US; t += 10) {
		reason = bcm4360_read32(dev, base + D11_IRQ_REASON);
		if (reason & IRQ_MAC_SUSPENDED)
			break;
		udelay(10);
	}
	if (!(reason & IRQ_MAC_SUSPENDED)) {
		dev_err(&dev->pdev->dev, "microcode did not start (irq reason %08x, macctl %08x)\n",
			reason, bcm4360_read32(dev, base + D11_MACCTL));
		err = -ETIMEDOUT;
	} else {
		bcm4360_write32(dev, base + D11_SHM_CONTROL,
				bcm4360_shm_ctl(SHM_SCRATCH, 9));
		scratch = bcm4360_read16(dev, base + D11_SHM_DATA);
		dev_info(&dev->pdev->dev,
			 "microcode running: suspended after ~%d us, irq reason %08x, scratch[9] %04x\n",
			 t, reason, scratch);
		err = bcm4360_post_start(dev, d11);
	}

	/* halt the PSM and put the core back into reset */
	bcm4360_write32(dev, base + D11_MACCTL, MACCTL_AWAKE | MACCTL_IHR_ENABLED);
	bcm4360_write32(dev, d11->wrap + BCMA_RESET_CTL, BCMA_RESET_CTL_RESET);
	udelay(10);
	bcm4360_write32(dev, d11->wrap + BCMA_IOCTL, 0);
	dev_info(&dev->pdev->dev, "d11 core stopped and in reset\n");
out:
	release_firmware(fw);
	return err;
}

/* --- probe --- */

static int bcm4360_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct bcm4360_core *cc, *d11;
	struct bcm4360_dev *dev;
	u32 chipid, erom;
	int err, i;

	dev = devm_kzalloc(&pdev->dev, sizeof(*dev), GFP_KERNEL);
	if (!dev)
		return -ENOMEM;
	dev->pdev = pdev;
	pci_set_drvdata(pdev, dev);

	err = pcim_enable_device(pdev);
	if (err)
		return err;

	dev->regs = pcim_iomap_region(pdev, 0, KBUILD_MODNAME);
	if (IS_ERR(dev->regs))
		return PTR_ERR(dev->regs);

	err = pci_read_config_dword(pdev, BCMA_PCI_BAR0_WIN, &dev->saved_win);
	if (err)
		return pcibios_err_to_errno(err);
	dev->cur_win = ~0U;
	if (ucode)
		active = true;

	/* phase 1 */
	chipid = bcm4360_read32(dev, BCM4360_ENUM_BASE + BCMA_CC_ID);
	if (chipid == ~0U) {
		dev_err(&pdev->dev, "chip does not respond\n");
		err = -EIO;
		goto out;
	}
	dev_info(&pdev->dev, "chip %04x rev %u (id %08x)%s\n",
		 chipid & BCMA_CC_ID_ID, (chipid & BCMA_CC_ID_REV) >> BCMA_CC_ID_REV_SHIFT,
		 chipid, active ? ", active mode" : ", read-only mode");

	erom = bcm4360_read32(dev, BCM4360_ENUM_BASE + BCMA_CC_EROM);
	err = bcm4360_scan_erom(dev, erom);
	if (err)
		goto out;
	for (i = 0; i < dev->ncores; i++)
		dev_info(&pdev->dev, "core %d: manuf %03x id %03x rev %u base %08x wrap %08x\n",
			 i, dev->cores[i].manuf, dev->cores[i].id, dev->cores[i].rev,
			 dev->cores[i].base, dev->cores[i].wrap);

	cc = bcm4360_find_core(dev, BCMA_CORE_CHIPCOMMON);
	d11 = bcm4360_find_core(dev, BCMA_CORE_80211);
	if (!cc || !d11 || !d11->wrap) {
		dev_err(&pdev->dev, "ChipCommon or D11 core missing\n");
		err = -ENODEV;
		goto out;
	}

	/* phase 2/3 */
	bcm4360_report_chipcommon(dev, cc);

	/* phase 5/6 */
	if (active) {
		bcm4360_d11_enable(dev, d11);
		if (bcm4360_d11_force_ht(dev, d11)) {
			err = -EIO;
			goto out;
		}
	}
	if (bcm4360_d11_up(dev, d11))
		bcm4360_report_d11(dev, d11);
	else
		dev_info(&pdev->dev, "d11 core is down; not touching its registers\n");

	/* phase 7 */
	err = ucode ? bcm4360_ucode_test(dev, d11) : 0;
out:
	pci_write_config_dword(pdev, BCMA_PCI_BAR0_WIN, dev->saved_win);
	return err;
}

static void bcm4360_remove(struct pci_dev *pdev)
{
}

static const struct pci_device_id bcm4360_ids[] = {
	{ PCI_DEVICE(PCI_VENDOR_ID_BROADCOM, 0x43a0) },
	{ }
};
MODULE_DEVICE_TABLE(pci, bcm4360_ids);

static struct pci_driver bcm4360_driver = {
	.name		= KBUILD_MODNAME,
	.id_table	= bcm4360_ids,
	.probe		= bcm4360_probe,
	.remove		= bcm4360_remove,
};
module_pci_driver(bcm4360_driver);

MODULE_DESCRIPTION("Open driver for Broadcom BCM4360 802.11ac (hardware probe stage)");
MODULE_FIRMWARE(BCM4360_FW_UCODE);
MODULE_FIRMWARE(BCM4360_FW_INITVALS);
MODULE_LICENSE("GPL");
