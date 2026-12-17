// SPDX-License-Identifier: GPL-2.0-only
/*
 * bcm4360: open driver for the Broadcom BCM4360 802.11ac chip.
 *
 * Bring-up stage (docs/spec/bring-up.md). The module parameter "stage"
 * selects how far probe() goes; remove() undoes it in reverse order:
 *
 *   0  read-only: chip, enumeration ROM, ChipCommon/PMU, SPROM, D11 state
 *   6  enable the D11 core, read PHY version and radio ID
 *   7  upload and start the microcode, write the initial values
 *   8  TX buffer memory, MAC settings, DMA engines (empty rings),
 *      band-specific initial values
 *   9  radio power-up, regulator start, RC calibration
 *  10  PHY initialisation up to the first channel set (phy-init.md 1-4)
 *  11  first channel set to channel 1, as far as chanset.md specifies it
 *  12  then change to channel 2 at runtime (no init flag)
 *  13  then change band: 5 GHz channel 36
 *  14  then back to channel 1, then 5 GHz channel 38 at 40 MHz
 *  15  then channel rxch (20 MHz): post receive buffers, enable the MAC in
 *      promiscuous mode for rxms milliseconds and log statistics (rx.md)
 *  16  operational (default): stages 1-11 plus the settings after the first channel,
 *      then register with mac80211 (monitor mode; transmits injected frames only with tx=1)
 *
 * Only stage 16 transmits, and only with tx=1 (the default).
 */
#include <linux/module.h>

#include "bcm4360.h"

static int stage = 16;
static int wtrace;
module_param(wtrace, int, 0444);
MODULE_PARM_DESC(wtrace, "Debug: log all register writes of the last channel set (1)");
module_param(stage, int, 0444);
MODULE_PARM_DESC(stage, "Bring-up stage to reach: 0 (read-only), 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 or 16 (default: operational, mac80211)");
static unsigned int rxch = 1;
module_param(rxch, uint, 0444);
MODULE_PARM_DESC(rxch, "Stage 15: channel to receive on (20 MHz), default 1");
static unsigned int rxms = 2000;
module_param(rxms, uint, 0444);
MODULE_PARM_DESC(rxms, "Stage 15: receive time in ms, default 2000");

static void bcm4360_teardown(struct bcm4360_dev *dev)
{
	if (dev->state >= BCM4360_RADIO_ON)
		bcm4360_radio_down(dev);
	if (dev->state >= BCM4360_DMA_ON)
		bcm4360_dma_stop(dev);
	if (dev->state >= BCM4360_PSM_RUNNING)
		bcm4360_psm_halt(dev);
	if (dev->state >= BCM4360_CORE_ON) {
		bcm4360_d11_disable(dev);
		dev_info(&dev->pdev->dev, "d11 core stopped and in reset\n");
	}
	bcm4360_restore_window(dev);
}

static int bcm4360_bring_up(struct bcm4360_dev *dev)
{
	struct pci_dev *pdev = dev->pdev;
	u32 chipid;
	int err, i;

	/* phase 1 */
	chipid = bcm4360_read32(dev, BCM4360_ENUM_BASE + BCMA_CC_ID);
	if (chipid == ~0U) {
		dev_err(&pdev->dev, "chip does not respond\n");
		return -EIO;
	}
	dev_info(&pdev->dev, "chip %04x rev %u (id %08x), stage %d\n",
		 chipid & BCMA_CC_ID_ID,
		 (chipid & BCMA_CC_ID_REV) >> BCMA_CC_ID_REV_SHIFT, chipid, stage);

	err = bcm4360_scan_erom(dev);
	if (err)
		return err;
	for (i = 0; i < dev->ncores; i++)
		dev_info(&pdev->dev, "core %d: manuf %03x id %03x rev %u base %08x wrap %08x\n",
			 i, dev->cores[i].manuf, dev->cores[i].id, dev->cores[i].rev,
			 dev->cores[i].base, dev->cores[i].wrap);
	dev->cc = bcm4360_find_core(dev, BCMA_CORE_CHIPCOMMON);
	dev->d11 = bcm4360_find_core(dev, BCMA_CORE_80211);
	if (!dev->cc || !dev->d11 || !dev->d11->wrap) {
		dev_err(&pdev->dev, "ChipCommon or D11 core missing\n");
		return -ENODEV;
	}

	/* phases 2/3 */
	bcm4360_report_chipcommon(dev);
	err = bcm4360_srom_read(dev);
	if (err && stage >= 9)
		return err;	/* radio and PHY setup need the board values */

	/* phases 5/6 */
	if (stage < 6) {
		if (bcm4360_d11_is_up(dev))
			bcm4360_report_d11(dev, false);
		else
			dev_info(&pdev->dev, "d11 core is down; not touching its registers\n");
		return 0;
	}
	err = bcm4360_d11_enable(dev);
	if (err)
		return err;
	bcm4360_d11_is_up(dev);
	bcm4360_report_d11(dev, true);
	if (stage < 7)
		return 0;

	/* phase 7 */
	err = bcm4360_ucode_start(dev);
	if (err || stage < 8)
		return err;

	/* phase 8 */
	err = bcm4360_mac_setup(dev);
	if (!err)
		err = bcm4360_dma_init(dev);
	if (!err)
		err = bcm4360_mac_finish(dev);
	if (err || stage < 9)
		return err;

	/* phase 9 */
	err = bcm4360_radio_up(dev);
	if (err)
		return err;
	dev_info(&pdev->dev, "radio up; macctl %08x irq reason %08x\n",
		 d11_read32(dev, D11_MACCTL), d11_read32(dev, D11_IRQ_REASON));
	if (stage < 10)
		return 0;

	/* PHY initialisation */
	err = bcm4360_phy_init_early(dev);
	if (err || stage < 11)
		return err;
	if (stage == 11 && wtrace)
		bcm4360_wt_start(dev);
	err = bcm4360_chanset(dev, BCM4360_CS_2G_20(1), true);
	bcm4360_wt_dump(dev, "chanset 1 init");
	if (err || stage < 12)
		return err;
	bcm4360_phy_post_tune(dev);
	/* wl's default interference mitigation, set after the first channel */
	bcm4360_interference_on(dev);
	/* chanset.md "Band init sequence", steps 4-10 at init */
	err = bcm4360_mac_band_init(dev, false, false);
	if (err || stage == 16)
		return err;	/* stage 16: operational, mac80211 takes over */
	/* stage 12: channel change at runtime (chanset.md) */
	if (stage == 12 && wtrace)
		bcm4360_wt_start(dev);
	err = bcm4360_set_channel(dev, BCM4360_CS_2G_20(2));
	bcm4360_wt_dump(dev, "set_channel 2");
	if (err || stage < 13)
		return err;
	/* stage 13: band change to 5 GHz, channel 36 */
	if (wtrace)
		bcm4360_wt_start(dev);
	err = bcm4360_set_channel(dev, BCM4360_CS_5G_20(36));
	bcm4360_wt_dump(dev, "set_channel 36");
	if (err || stage < 14)
		return err;
	/* stage 14: back to 2.4 GHz channel 1, then 5 GHz channel 38, 40 MHz */
	if (wtrace)
		bcm4360_wt_start(dev);
	err = bcm4360_set_channel(dev, BCM4360_CS_2G_20(1));
	bcm4360_wt_dump(dev, "set_channel 1");
	if (err)
		return err;
	if (wtrace)
		bcm4360_wt_start(dev);
	err = bcm4360_set_channel(dev, BCM4360_CS_5G_40(38, 1));
	bcm4360_wt_dump(dev, "set_channel 38/40");
	if (err || stage < 15)
		return err;
	/* stage 15: receive on channel rxch, 20 MHz (rx.md) */
	err = bcm4360_set_channel(dev, rxch > 14 ? BCM4360_CS_5G_20(rxch) :
					     BCM4360_CS_2G_20(rxch));
	if (err)
		return err;
	return bcm4360_rx_test(dev, rxms);
}

static int bcm4360_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct bcm4360_dev *dev;
	int err;

	if (stage < 0 || stage > 16) {
		dev_err(&pdev->dev, "stage must be 0-16\n");
		return -EINVAL;
	}

	dev = devm_kzalloc(&pdev->dev, sizeof(*dev), GFP_KERNEL);
	if (!dev)
		return -ENOMEM;
	dev->pdev = pdev;
	spin_lock_init(&dev->io_lock);
	spin_lock_init(&dev->tx_lock);
	spin_lock_init(&dev->sched_lock);
	memset(dev->tpc_saved, -1, sizeof(dev->tpc_saved));
	memset(dev->tpc_band_idx, -1, sizeof(dev->tpc_band_idx));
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

	err = bcm4360_bring_up(dev);
	if (!err && stage == 16)
		err = bcm4360_mac80211_register(dev);
	if (err) {
		bcm4360_teardown(dev);
		return err;
	}
	/* keep the hardware as it is until remove(); only the window goes back */
	bcm4360_restore_window(dev);
	return 0;
}

static void bcm4360_remove(struct pci_dev *pdev)
{
	struct bcm4360_dev *dev = pci_get_drvdata(pdev);

	bcm4360_mac80211_unregister(dev);
	bcm4360_teardown(dev);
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

MODULE_DESCRIPTION("Open driver for Broadcom BCM4360 802.11ac (bring-up stage)");
MODULE_FIRMWARE(BCM4360_FW_UCODE);
MODULE_FIRMWARE(BCM4360_FW_INITVALS);
MODULE_FIRMWARE(BCM4360_FW_BSINITVALS);
MODULE_FIRMWARE(BCM4360_FW_PHYTABLES);
MODULE_FIRMWARE(BCM4360_FW_TUNING);
MODULE_FIRMWARE(BCM4360_FW_CHANSET);
MODULE_FIRMWARE(BCM4360_FW_TXGAIN);
MODULE_FIRMWARE(BCM4360_FW_RXFARROW);
MODULE_FIRMWARE(BCM4360_FW_TXFARROW);
MODULE_FIRMWARE(BCM4360_FW_PDGBIAS);
MODULE_LICENSE("GPL");
