// SPDX-License-Identifier: GPL-2.0-only
/*
 * Backplane access through the BAR0 core window, enumeration ROM,
 * ChipCommon report (spec: bring-up.md phases 1-3).
 */
#include <linux/vmalloc.h>
#include <linux/delay.h>
#include "bcm4360.h"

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

/* Put back the window the firmware/BIOS left, so other users find it. */
void bcm4360_restore_window(struct bcm4360_dev *dev)
{
	unsigned long flags;

	spin_lock_irqsave(&dev->io_lock, flags);
	pci_write_config_dword(dev->pdev, BCMA_PCI_BAR0_WIN, dev->saved_win);
	dev->cur_win = ~0U;
	spin_unlock_irqrestore(&dev->io_lock, flags);
}

u32 bcm4360_read32(struct bcm4360_dev *dev, u32 addr)
{
	unsigned long flags;
	u32 v = ~0U;

	spin_lock_irqsave(&dev->io_lock, flags);
	if (!bcm4360_set_window(dev, addr))
		v = ioread32(dev->regs + (addr & ~BCM4360_WIN_MASK));
	spin_unlock_irqrestore(&dev->io_lock, flags);
	return v;
}

u16 bcm4360_read16(struct bcm4360_dev *dev, u32 addr)
{
	unsigned long flags;
	u16 v = 0xffff;

	spin_lock_irqsave(&dev->io_lock, flags);
	if (!bcm4360_set_window(dev, addr))
		v = ioread16(dev->regs + (addr & ~BCM4360_WIN_MASK));
	spin_unlock_irqrestore(&dev->io_lock, flags);
	return v;
}

static void wt_rec(struct bcm4360_dev *dev, u32 addr, u32 val, u8 width)
{
	if (dev->wt && dev->wt_n < dev->wt_max)
		dev->wt[dev->wt_n++] = (struct bcm4360_wt_ent){ addr, val, width };
	else if (dev->wt)
		dev->wt_n = dev->wt_max + 1;	/* overflow marker */
}

#define WT_MAX	32768

void bcm4360_wt_start(struct bcm4360_dev *dev)
{
	if (!dev->wt)
		dev->wt = vmalloc(array_size(WT_MAX, sizeof(*dev->wt)));
	dev->wt_n = 0;
	dev->wt_max = dev->wt ? WT_MAX : 0;
}

/* one line per 12 writes: "wt <addr>:<w><val> ..." (addresses hex) */
void bcm4360_wt_dump(struct bcm4360_dev *dev, const char *what)
{
	struct bcm4360_wt_ent *wt = dev->wt;
	unsigned int n = min(dev->wt_n, dev->wt_max), i, k;
	char line[12 * 24 + 16];
	int len;

	if (!wt)
		return;
	dev->wt = NULL;
	dev_info(&dev->pdev->dev, "wt begin %s: %u writes%s (d11 %08x wrap %08x cc %08x)\n",
		 what, n, dev->wt_n > dev->wt_max ? ", overflow" : "",
		 dev->d11->base, dev->d11->wrap, dev->cc->base);
	for (i = 0; i < n; i += 12) {
		len = 0;
		for (k = i; k < n && k < i + 12; k++)
			len += scnprintf(line + len, sizeof(line) - len, " %x:%u%x",
					 wt[k].addr, wt[k].width, wt[k].val);
		dev_info(&dev->pdev->dev, "wt%s\n", line);
		/* let journald drain the kernel log (it drops lines otherwise) */
		if ((i / 12) % 16 == 15)
			msleep(20);
	}
	dev_info(&dev->pdev->dev, "wt end\n");
	vfree(wt);
}

void bcm4360_write32(struct bcm4360_dev *dev, u32 addr, u32 val)
{
	unsigned long flags;

	spin_lock_irqsave(&dev->io_lock, flags);
	wt_rec(dev, addr, val, 4);
	if (!bcm4360_set_window(dev, addr))
		iowrite32(val, dev->regs + (addr & ~BCM4360_WIN_MASK));
	spin_unlock_irqrestore(&dev->io_lock, flags);
}

void bcm4360_write16(struct bcm4360_dev *dev, u32 addr, u16 val)
{
	unsigned long flags;

	spin_lock_irqsave(&dev->io_lock, flags);
	wt_rec(dev, addr, val, 2);
	if (!bcm4360_set_window(dev, addr))
		iowrite16(val, dev->regs + (addr & ~BCM4360_WIN_MASK));
	spin_unlock_irqrestore(&dev->io_lock, flags);
}

struct bcm4360_core *bcm4360_find_core(struct bcm4360_dev *dev, u16 id)
{
	int i;

	for (i = 0; i < dev->ncores; i++)
		if (dev->cores[i].id == id && dev->cores[i].base)
			return &dev->cores[i];
	return NULL;
}

int bcm4360_scan_erom(struct bcm4360_dev *dev)
{
	u32 erom = bcm4360_read32(dev, BCM4360_ENUM_BASE + BCMA_CC_EROM);
	struct bcm4360_core *core = NULL;
	unsigned int i = 0;

	if (erom == ~0U)
		return -EIO;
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

void bcm4360_report_chipcommon(struct bcm4360_dev *dev)
{
	u32 base = dev->cc->base;

	dev_info(&dev->pdev->dev,
		 "chipcommon: cap %08x pmu-cap %08x clkctlst %08x\n",
		 bcm4360_read32(dev, base + BCMA_CC_CAP),
		 bcm4360_read32(dev, base + BCMA_CC_PMU_CAP),
		 bcm4360_read32(dev, base + BCMA_CLKCTLST));

}
