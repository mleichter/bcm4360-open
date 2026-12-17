/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * bcm4360: open driver for the Broadcom BCM4360 802.11ac chip.
 * Shared definitions. All register facts come from docs/spec.
 */
#ifndef BCM4360_H
#define BCM4360_H

#include <linux/bcma/bcma.h>
#include <linux/bcma/bcma_driver_chipcommon.h>
#include <linux/bcma/bcma_regs.h>
#include <linux/pci.h>
#include <net/cfg80211.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/if_ether.h>

/* --- firmware (spec: firmware.md) --- */
#define BCM4360_FW_UCODE	"bcm4360-open/ucode42.bin"
#define BCM4360_FW_INITVALS	"bcm4360-open/initvals42.bin"
#define BCM4360_FW_BSINITVALS	"bcm4360-open/bsinitvals42.bin"
#define BCM4360_FW_PHYTABLES	"bcm4360-open/acphy-tables-rev0.bin"
#define BCM4360_FW_TUNING	"bcm4360-open/chan-tuning-2069r4.bin"
#define BCM4360_FW_CHANSET	"bcm4360-open/acphy-chanset-rev0.bin"
#define BCM4360_FW_TXGAIN	"bcm4360-open/acphy-txgain-2069r4.bin"
#define BCM4360_FW_RXFARROW	"bcm4360-open/rx-farrow.bin"
#define BCM4360_FW_TXFARROW	"bcm4360-open/tx-farrow-dac1.bin"
#define BCM4360_FW_PDGBIAS	"bcm4360-open/acphy-pdgain-bias.bin"
#define BCM4360_UCODE_SIZE	43400

/* --- backplane and enumeration ROM (spec: bring-up.md phases 1-3) --- */
#define BCM4360_ENUM_BASE	0x18000000	/* ChipCommon on the backplane */
#define BCM4360_WIN_MASK	(~(u32)(BCMA_CORE_SIZE - 1))
#define BCM4360_EROM_MAX	512		/* entries, sanity limit */
#define BCM4360_MAX_CORES	16
#define BCM4360_SPROM_OFF	0x0800		/* ChipCommon SPROM shadow */
#define BCM4360_SPROM_WORDS	128
#define BCM4360_SROM_WORDS	234		/* revision 11 (srom.md) */
#define CC_UNKNOWN_140		0x0140		/* phase 9a, meaning todo */
#define CC_UNKNOWN_144		0x0144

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

/* --- D11 core registers (names after b43 where it has them) --- */
#define D11_IOCTL_PHY_CLK	0x0004
#define D11_IOCTL_PHY_RESET	0x0008
#define D11_IOCTL_MACPHY_CLK	0x0010
#define D11_IOCTL_BW_20MHZ	0x0040
#define D11_IOCTL_DAC_1		0x0100
#define D11_IOCTL_GMODE		0x2000

#define D11_DMA_TX(n)		(0x0200 + 0x40 * (n))	/* phase 8c */
#define D11_DMA_RX		0x0220
#define  DMA_CTL		0x00
#define  DMA_RXPTR		0x04
#define  DMA_ADDR_LO		0x08
#define  DMA_ADDR_HI		0x0c
#define  DMA_TX_CTL_INIT	0x03780040
#define  DMA_TX_CTL_ON		0x03780841
#define  DMA_RX_CTL_ON		0x036c0851
#define  DMA_ADDR_HI_PCIE	0x80000000	/* inferred */
#define D11_FIFO0_INTSTAT	0x0020		/* rx.md "Receive interrupt" */
#define  FIFO_INT_RX		0x00010000
#define D11_FIFO0_INTMASK	0x0024
#define D11_UNKNOWN_100		0x0100
#define D11_MACCTL		0x0120
#define  MACCTL_ENABLED		0x00000001
#define  MACCTL_PSM_RUN		0x00000002
#define  MACCTL_PSM_JMP0	0x00000004
#define  MACCTL_IHR_ENABLED	0x00000400
#define  MACCTL_INFRA		0x00020000
#define  MACCTL_PROMISC		0x01400000	/* promiscuous + keep control */
#define  MACCTL_AWAKE		0x04000000
#define  MACCTL_TSF_WRITE	0x10000000	/* station.md "Beacon timing" */
#define  MACCTL_BCN_ALL		0x00100000	/* beacons of all networks */
#define  MACCTL_KEEP_CTL	0x00400000
#define  MACCTL_PROMISC_ONLY	0x01000000
#define D11_IRQ_REASON		0x0128
#define  IRQ_MAC_SUSPENDED	0x00000001
#define  IRQ_DMA		0x00008000
#define  IRQ_TXSTATUS		0x20000000	/* tx.md */
#define D11_IRQ_MASK		0x012c
#define D11_TXSTATUS		0x0170		/* tx.md, 0x170-0x17c */
#define D11_TMPL_ADDR		0x0130
#define D11_TMPL_DATA		0x0134
#define D11_HWCAP		0x015c		/* phase 8a */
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
#define D11_UNKNOWN_188		0x0188
#define D11_UNKNOWN_18C		0x018c
#define D11_CLKCTLST		BCMA_CLKCTLST
#define D11_RADIO_ADDR		0x03d8
#define D11_RADIO_DATA		0x03da
#define D11_PHY_VERSION		0x03e0
#define D11_UNKNOWN_3E6		0x03e6
#define D11_PHY_ADDR		0x03fc
#define D11_PHY_DATA		0x03fe
#define D11_FIFO_SEL		0x0520		/* phase 8a; names ours */
#define D11_BUFTBL_CMD		0x0530
#define  BUFTBL_BUSY		0x8000
#define D11_BUFTBL_A		0x0532
#define D11_BUFTBL_IDX		0x0534
#define D11_BUFTBL_B		0x0536
#define D11_BUF_CMD		0x0540
#define D11_BUF_SIZE		0x0542
#define D11_FIFO_COMMIT		0x0548
#define D11_FIFO_54A		0x054a
#define D11_FIFO_54C		0x054c
#define D11_FIFO_54E		0x054e
#define D11_FIFO_550		0x0550
#define D11_IFS_SLOT		0x0684		/* chanset.md band init 5 */
#define D11_MACCLK_LO		0x062e		/* phase 8d */
#define D11_MACCLK_HI		0x0630
#define D11_UNKNOWN_688		0x0688
#define D11_UNKNOWN_69C		0x069c
#define D11_PWRUP_DELAY		0x06a8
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

/* --- DMA (phase 8c) --- */
#define BCM4360_TX_RINGS	4
#define BCM4360_RING_BYTES	8192	/* 512 descriptors of 16 bytes */
#define BCM4360_DESC_BYTES	16

/* --- radio (phase 9) --- */
#define BCM4360_RF_CORES	3
#define RADIO_CORE(r, c)	((r) | (c) << 9)
#define PHY_BCAST		0x1000	/* write all cores (phy-init.md) */

struct bcm4360_core {
	u16 id;
	u16 manuf;
	u8 rev;
	u32 base;
	u32 wrap;
};

struct bcm4360_ring {
	void *cpu;
	dma_addr_t dma;
};

/* How far the bring-up got; teardown undoes it in reverse. */
enum bcm4360_state {
	BCM4360_DOWN,
	BCM4360_CORE_ON,	/* phase 5: D11 core out of reset */
	BCM4360_PSM_RUNNING,	/* phase 7: microcode running */
	BCM4360_DMA_ON,		/* phase 8: DMA engines enabled */
	BCM4360_RADIO_ON,	/* phase 9: radio powered */
};

struct bcm4360_srom_rxgain {
	u8 elna, triso, byp;	/* raw SPROM fields (srom.md per-path) */
};

struct bcm4360_srom {
	bool valid;
	u8 rev;
	u16 boardtype, subvendor, boardrev;
	u32 boardflags, boardflags2, boardflags3;
	u8 txchain, rxchain;
	u8 ledbh[4];		/* LED behaviour per GPIO 0-3 (srom.md) */
	u8 macaddr[ETH_ALEN];	/* station.md: words 0x048-0x04a, high byte first */
	u8 epagain2g, pdgain2g, femctrl, epagain5g, pdgain5g;
	u16 rpcal2g, rpcal5g[4];
	u16 rxgainerr2g;
	u16 subband5gver;
	struct bcm4360_srom_rxgain rx2g[BCM4360_RF_CORES], rx5g[BCM4360_RF_CORES];
	struct bcm4360_srom_rxgain rx5gm[BCM4360_RF_CORES], rx5gh[BCM4360_RF_CORES];
	/* txpower.md: per core, range 0 = 2.4 GHz, 1-4 = 5 GHz ranges */
	u8 maxp[BCM4360_RF_CORES][5];		/* qdBm */
	s16 pa[BCM4360_RF_CORES][5][3];		/* w0, w1, w2 */
	u16 pdoff2g40, pdoff40[BCM4360_RF_CORES], pdoff80[BCM4360_RF_CORES];
	u8 ag_raw[2][BCM4360_RF_CORES];	/* antenna gain bytes, 2.4 / 5 GHz */
	u8 antgain[2];			/* largest per band, qdB (srom.md) */
};

/* debug write trace (module parameter wtrace), see main.c */
struct bcm4360_wt_ent {
	u32 addr;		/* backplane address */
	u32 val;
	u8 width;		/* 2 or 4 */
};

/* host flags (chanset.md "Host flags"): words 0-4, bands to change */
#define BCM4360_MHF_WORDS	5
#define BCM4360_MHF_2G		BIT(0)
#define BCM4360_MHF_5G		BIT(1)
#define BCM4360_MHF_BOTH	(BCM4360_MHF_2G | BCM4360_MHF_5G)

struct ieee80211_hw;

/* rx.md */
#define BCM4360_RX_BUFS		64	/* ring slots used; end of table on the last */
#define BCM4360_RX_BUF_SIZE	4096
#define BCM4360_RX_OFFSET	40	/* bits 1-7 of DMA_RX_CTL_ON */
#define BCM4360_RX_PLCP_LEN	6

/* tx.md */
#define BCM4360_TXH_LEN		124
#define BCM4360_TX_SLOTS	64	/* frame ID holds 6 bits of slot */
#define BCM4360_TX_BUF_SIZE	4096
#define BCM4360_TX_FIFO_DATA	1
#define BCM4360_TX_FIFO_MGMT	3

struct bcm4360_txq {
	void *buf[BCM4360_TX_SLOTS];
	dma_addr_t buf_dma[BCM4360_TX_SLOTS];
	void *skb[BCM4360_TX_SLOTS];
	u8 nent[BCM4360_TX_SLOTS];	/* rate entries in the TX header */
	bool ampdu[BCM4360_TX_SLOTS];	/* A-MPDU member (ampdu.md) */
	struct {			/* ampdu.md "Epoch": last member */
		bool valid, epoch;
		u8 tid, rate;
	} agg;
	u8 rate[BCM4360_TX_SLOTS][2];	/* debug: their rates */
	ktime_t qtime[BCM4360_TX_SLOTS];	/* debug: when queued */
	unsigned int wr, rd;	/* next slot to fill / oldest pending */
};

struct bcm4360_txs {		/* decoded TX status (tx.md) */
	u16 frameid;
	u8 supr;
	bool acked;
	unsigned int attempts;
	u8 count[2];		/* transmissions per rate entry */
	/* ampdu.md "Status": set for each MPDU of an aggregate */
	bool ampdu;
	u8 ampdu_len, ampdu_ack;	/* first MPDU only, 0 for the others */
	bool bar;		/* last unacknowledged MPDU: move the peer's window past it */
	u32 w0, w2;		/* debug: raw status words */
};

/* cal.md: software state of the calibration */
struct bcm4360_cal {
	u16 start[BCM4360_RF_CORES][5];	/* S: A0 (2 words), A1, A2, A3 */
	u16 res[BCM4360_RF_CORES][5];	/* R */
	u16 iq[BCM4360_RF_CORES][2];	/* Q: IQ-only pass */
	u16 rx[BCM4360_RF_CORES][2];	/* RX IQ a, b */
	u16 gain[BCM4360_RF_CORES][5];	/* calibration TX gain record r0..r4 */
	bool ladder[BCM4360_RF_CORES];	/* gain ladder loaded */
	bool valid;
	u16 chanspec;			/* of the last valid calibration */
	bool play_saved;		/* playback gain words saved (tone) */
	u16 play_gain[BCM4360_RF_CORES];
	u8 rx_step[BCM4360_RF_CORES];	/* debug: gain search result */
	unsigned int runs;
};

struct bcm4360_dev {
	struct pci_dev *pdev;
	void __iomem *regs;
	u32 saved_win;
	u32 cur_win;
	struct bcm4360_core cores[BCM4360_MAX_CORES];
	int ncores;
	struct bcm4360_core *cc;
	struct bcm4360_core *d11;

	enum bcm4360_state state;
	u32 macctl;		/* last value written to MAC control */
	struct bcm4360_ring tx[BCM4360_TX_RINGS];
	struct bcm4360_ring rx;
	void *rxbuf[BCM4360_RX_BUFS];	/* rx.md */
	dma_addr_t rxbuf_dma[BCM4360_RX_BUFS];
	unsigned int rx_rd, rx_wr;	/* next slot to read / first not posted */
	spinlock_t io_lock;		/* BAR0 window and the access through it */
	struct ieee80211_hw *hw;	/* NULL unless registered (stage 16) */
	struct ieee80211_vif *sta_vif;	/* station interface, if any */
	u32 rx_filter;			/* MAC control filter bits (station.md) */
	unsigned int rx_ft[4];		/* debug: received frames per format (rx.md) */
	unsigned int rx_mcs[32], rx_ht40, rx_bad;	/* debug: HT frames by MCS, 40 MHz, bad FCS */
	u8 rx_htsig[4];		/* HT-SIG of the last aggregate's first subframe (rx.md) */
	struct {			/* debug: MAC counters (station.md "Counters") */
		u16 last[64];
		u32 acc[64];
		u32 ps_acc[64];		/* persec: acc at the last line */
		unsigned int ps_tick, ps_ft[4], ps_txs, ps_retry;
		struct wiphy_delayed_work work;
	} mst;
	struct bcm4360_txba {		/* ampdu.md "Transmit", per TID; win 0 = none */
		u8 win, max, density;
	} txba[16];			/* IEEE80211_NUM_TIDS */
	unsigned int lost_logged;	/* debug: unacknowledged unicast frames logged */
	unsigned int bar_sent;		/* debug: block-ack requests asked of mac80211 */
	unsigned int agg_hist[5];	/* debug: aggregates of 1/2-3/4-7/8-15/16+ MPDUs */
	struct {			/* debug (rxdbg): aggregation clues */
		unsigned int ht_data, same_t, bar, ba, retry;
		unsigned int retry_dup, retry_new, dup_noretry;
		unsigned int mcs_first[32], mcs_new[32];	/* per MCS: first sends, retries we missed */
		unsigned int pos_got[16], pos_miss[16];	/* by A-MPDU subframe position */
		unsigned int aggs, head_lost;	/* aggregates; ones whose HT-SIG subframe we lost */
		u16 last_sn, pos;
		bool have_sn;
		unsigned long seen[8][BITS_TO_LONGS(4096)];	/* per TID, by sequence number */
		u16 last_t;
		struct { u16 st1, st2, p0; unsigned int n; } h[8];
	} rxd;
	unsigned int fifo_bits[32];	/* debug: FIFO 0 status bits seen */
	int rx_batch_max;		/* debug: most frames in one poll */
	unsigned int bcn_seen;		/* debug: own network's beacons since association */
	s64 bcn_dmin, bcn_dmax;		/* debug: beacon timestamp - TSF register, µs */
	bool started;			/* mac80211 start() .. stop() */
	bool irq_on;
	struct bcm4360_txq txq[BCM4360_TX_RINGS];
	spinlock_t tx_lock;		/* txq */
	spinlock_t sched_lock;		/* mac80211 TXQ scheduling (mac80211.c) */
	bool txq_blocked;		/* a TXQ waits for ring space */
	unsigned int txq_waits;		/* debug: how often */
	unsigned int txs_logged;
	struct { u32 w2, w3, w4; bool acked; unsigned int n; } txs_hist[12];	/* debug */
	struct { u8 r0, r1; unsigned int n, tx0, tx1, acked; } rate_hist[32];	/* debug */
	struct {			/* debug, per band: queue-to-status delay */
		unsigned int n, lat[5], supr[16];	/* <1, <10, <100, <1000, >=1000 ms */
		s64 max_us;
	} txd[2];
	unsigned int txs_since_cs;	/* debug: TX status since channel set */
	u8 tx_cores;			/* transmit core mask (tx.md control 0) */
	bool tx_fixed;			/* fixed TX gain, power control off (tx.md) */
	bool tpc;			/* run the power control setup (txpower.md) */
	bool itssi;			/* measure idle TSSI before it (phy-init.md 7) */
	int tpc_cap;			/* target limit, qdBm per core */
	u8 tpc_target[BCM4360_RF_CORES];
	s8 tpc_saved[BCM4360_RF_CORES];	/* index saved at chanset 5.13, -1 none */
	s8 tpc_band_idx[2][BCM4360_RF_CORES];	/* last index per band, -1 none */
	bool tpc_g5;			/* band of tpc_saved */
	u16 idle_tssi[BCM4360_RF_CORES];	/* last measurement (phy-init.md 7) */

	u8 rc_bw;		/* RC calibration pass 0 (bring-up.md 9d) */
	u8 rc_cap;		/* RC calibration pass 2 */
	u16 chanspec;		/* current channel (chanspec.md) */
	u16 resp_blk[12];	/* tx.md "Response rates": initial entries */
	bool resp_blk_ok;
	bool short_slot;	/* 2.4 GHz: the network announced short slot */
	unsigned int crs_hold;	/* carrier-search hold count (chanset.md) */
	u8 tx_idx[BCM4360_RF_CORES];	/* TX gain index per core (chanset.md 5.12) */
	struct bcm4360_cal cal;		/* cal.md */
	bool aci_hw, aci_w2nb;	/* interference mode (chanset.md) */
	u16 mhf[2][BCM4360_MHF_WORDS];	/* host flags per band (chanset.md) */
	bool mhf_5g;		/* band whose host flags are in shared memory */
	bool mhf_live;		/* host flags written, changes go to shm */
	struct bcm4360_srom srom;
	struct bcm4360_wt_ent *wt;	/* NULL unless recording */
	unsigned int wt_n, wt_max;
};

void bcm4360_wt_start(struct bcm4360_dev *dev);
void bcm4360_wt_dump(struct bcm4360_dev *dev, const char *what);

/* cal.c */
#define BCM4360_CAL_TX		0x1
#define BCM4360_CAL_RX		0x2
#define BCM4360_CAL_RX_ZERO	0x4
#define BCM4360_CAL_DIFF	0x8	/* debug: log changes made by the TX passes */
#define BCM4360_CAL_TX_UNDO	0x10	/* debug: restore the TX slots afterwards */
#define BCM4360_CAL_UNDO_LIVE	0x20	/* debug: with 0x10, also the live coefficients */
#define BCM4360_CAL_UNDO_LO	0x40	/* debug: with 0x10, also the live LO words */
int bcm4360_calibrate(struct bcm4360_dev *dev, unsigned int parts);

/* srom.c */
int bcm4360_srom_read(struct bcm4360_dev *dev);

/* bus.c: backplane access through the BAR0 window, enumeration ROM */
void bcm4360_restore_window(struct bcm4360_dev *dev);
u32 bcm4360_read32(struct bcm4360_dev *dev, u32 addr);
u16 bcm4360_read16(struct bcm4360_dev *dev, u32 addr);
void bcm4360_write32(struct bcm4360_dev *dev, u32 addr, u32 val);
void bcm4360_write16(struct bcm4360_dev *dev, u32 addr, u16 val);
int bcm4360_scan_erom(struct bcm4360_dev *dev);
struct bcm4360_core *bcm4360_find_core(struct bcm4360_dev *dev, u16 id);
void bcm4360_report_chipcommon(struct bcm4360_dev *dev);

/* D11 core register shorthands */
static inline u32 d11_read32(struct bcm4360_dev *dev, u16 reg)
{
	return bcm4360_read32(dev, dev->d11->base + reg);
}

static inline u16 d11_read16(struct bcm4360_dev *dev, u16 reg)
{
	return bcm4360_read16(dev, dev->d11->base + reg);
}

static inline void d11_write32(struct bcm4360_dev *dev, u16 reg, u32 val)
{
	bcm4360_write32(dev, dev->d11->base + reg, val);
}

static inline void d11_write16(struct bcm4360_dev *dev, u16 reg, u16 val)
{
	bcm4360_write16(dev, dev->d11->base + reg, val);
}

/* d11.c: phases 5-8 except DMA */
bool bcm4360_d11_is_up(struct bcm4360_dev *dev);
int bcm4360_d11_enable(struct bcm4360_dev *dev);
void bcm4360_d11_disable(struct bcm4360_dev *dev);
void bcm4360_report_d11(struct bcm4360_dev *dev, bool radio_id);
void bcm4360_macctl_write(struct bcm4360_dev *dev, u32 val);
void bcm4360_macctl_mod(struct bcm4360_dev *dev, u32 mask, u32 val);
int bcm4360_rx_test(struct bcm4360_dev *dev, unsigned int ms);
int bcm4360_rx_ring_start(struct bcm4360_dev *dev);
int bcm4360_rx_poll(struct bcm4360_dev *dev,
		    void (*cb)(struct bcm4360_dev *dev, const u8 *buf, void *ctx),
		    void *ctx);
bool bcm4360_rx_frame(const u8 *buf, const u8 **frame, unsigned int *len);
void bcm4360_mac_enable(struct bcm4360_dev *dev);
int bcm4360_mac_suspend(struct bcm4360_dev *dev);
int bcm4360_mac80211_register(struct bcm4360_dev *dev);
int bcm4360_tx_ring_start(struct bcm4360_dev *dev, unsigned int fifo);
bool bcm4360_tx_full(struct bcm4360_dev *dev, unsigned int fifo);
int bcm4360_tx_queue(struct bcm4360_dev *dev, unsigned int fifo, void *cookie,
		     const u8 *frame, unsigned int len, const u8 *rates,
		     unsigned int nent, bool ack, unsigned int prot, u16 dur,
		     const struct bcm4360_txba *ba, u8 tid);
/* rate codes of bcm4360_tx_queue() @rates: legacy rate in 500 kbit/s, or */
#define BCM4360_RATE_HT		0x80	/* | MCS 0-7: HT, 20 MHz, long GI (tx.md "HT rates") */
#define BCM4360_RATE_HT40	0x40	/* with BCM4360_RATE_HT: 40 MHz */
/* bcm4360_tx_queue() @prot: protection rate in 500 kbit/s, 0 for none */
#define BCM4360_PROT_RATE	0xff
#define BCM4360_PROT_CTS_SELF	BIT(8)	/* CTS-to-self instead of RTS/CTS */
int bcm4360_tx_status(struct bcm4360_dev *dev,
		      void (*done)(struct bcm4360_dev *dev, void *cookie,
				   const struct bcm4360_txs *s));
void bcm4360_tx_flush(struct bcm4360_dev *dev,
		      void (*done)(struct bcm4360_dev *dev, void *cookie,
				   const struct bcm4360_txs *s));
void bcm4360_tx_power_fixed(struct bcm4360_dev *dev, u8 idx);
int bcm4360_freq_range(struct bcm4360_dev *dev);
void bcm4360_crs_hold(struct bcm4360_dev *dev);
void bcm4360_crs_release(struct bcm4360_dev *dev);
void bcm4360_reset_cca(struct bcm4360_dev *dev);
void bcm4360_idle_tssi(struct bcm4360_dev *dev);
void bcm4360_set_own_addr(struct bcm4360_dev *dev, const u8 *addr);
void bcm4360_set_bssid(struct bcm4360_dev *dev, const u8 *bssid, const u8 *own);
void bcm4360_set_peer(struct bcm4360_dev *dev, const u8 *addr);
void bcm4360_set_pretbtt(struct bcm4360_dev *dev, u16 us);
u64 bcm4360_tsf_read(struct bcm4360_dev *dev);
void bcm4360_tsf_adopt(struct bcm4360_dev *dev, u64 tsf, u16 bi);
void bcm4360_set_dtim(struct bcm4360_dev *dev, u8 period);
void bcm4360_txpwr_setup(struct bcm4360_dev *dev);
void bcm4360_txpwr_enable(struct bcm4360_dev *dev);
void bcm4360_txpwr_log(struct bcm4360_dev *dev, const char *what);
void bcm4360_txs_hist_log(struct bcm4360_dev *dev);
void bcm4360_set_edca(struct bcm4360_dev *dev, unsigned int q, u16 txop,
		      u16 cwmin, u16 cwmax, u8 aifs);
void bcm4360_mac80211_unregister(struct bcm4360_dev *dev);
u16 bcm4360_shm_read16(struct bcm4360_dev *dev, u16 routing, u16 off);
void bcm4360_shm_write16(struct bcm4360_dev *dev, u16 routing, u16 off, u16 val);
int bcm4360_ucode_start(struct bcm4360_dev *dev);
void bcm4360_psm_halt(struct bcm4360_dev *dev);
int bcm4360_mac_setup(struct bcm4360_dev *dev);
int bcm4360_mac_finish(struct bcm4360_dev *dev);
void bcm4360_mhf(struct bcm4360_dev *dev, unsigned int word, u16 mask, u16 val,
		 unsigned int bands);
int bcm4360_mac_band_init(struct bcm4360_dev *dev, bool g5, bool full);
void bcm4360_set_resp_rates(struct bcm4360_dev *dev, bool g5, u16 basic);
void bcm4360_set_slot(struct bcm4360_dev *dev, bool g5, bool short_slot);
void bcm4360_set_txcores(struct bcm4360_dev *dev);
#define BCM4360_RR_CCK(i)	BIT(i)		/* 1, 2, 5.5, 11 Mbit/s */
#define BCM4360_RR_OFDM(i)	BIT(4 + (i))	/* 6, 9, 12, 18, 24, 36, 48, 54 */
#define BCM4360_RR_MANDATORY	(0x000f | BIT(4) | BIT(6) | BIT(8))

/* dma.c: phase 8c */
int bcm4360_dma_init(struct bcm4360_dev *dev);
void bcm4360_dma_stop(struct bcm4360_dev *dev);

/* radio.c: PHY/radio access, phase 9 */
u16 bcm4360_phy_read(struct bcm4360_dev *dev, u16 reg);
void bcm4360_phy_write(struct bcm4360_dev *dev, u16 reg, u16 val);
void bcm4360_phy_mod(struct bcm4360_dev *dev, u16 reg, u16 mask, u16 val);
u16 bcm4360_radio_read(struct bcm4360_dev *dev, u16 reg);
void bcm4360_radio_write(struct bcm4360_dev *dev, u16 reg, u16 val);
void bcm4360_radio_mod(struct bcm4360_dev *dev, u16 reg, u16 mask, u16 val);
int bcm4360_radio_up(struct bcm4360_dev *dev);
void bcm4360_radio_down(struct bcm4360_dev *dev);

/* phy.c: PHY initialisation, PHY tables */
struct firmware;
struct acpt_rec;
int bcm4360_phy_init_early(struct bcm4360_dev *dev);
void bcm4360_phy_post_tune(struct bcm4360_dev *dev);
int bcm4360_acpt_index(const struct firmware *fw, const struct acpt_rec **recs,
		       u32 max, u32 *n);
void bcm4360_phy_table_write_rec(struct bcm4360_dev *dev, const struct acpt_rec *r);
u16 bcm4360_phy_table_read16(struct bcm4360_dev *dev, u16 id, u16 off);
void bcm4360_phy_table_write16(struct bcm4360_dev *dev, u16 id, u16 off, u16 val);

/* chanset.c: channel set (chanset.md) */
#define BCM4360_CS_5G_20(ch)	(0xd000 | (ch))	/* chanspec.md */
#define BCM4360_CS_2G_20(ch)	(0x1000 | (ch))
#define BCM4360_CS_5G_40(ch, sb) (0xd800 | (sb) << 8 | (ch))	/* centre ch */
int bcm4360_chanset(struct bcm4360_dev *dev, u16 cs, bool init);
void bcm4360_interference_on(struct bcm4360_dev *dev);
int bcm4360_set_channel(struct bcm4360_dev *dev, u16 cs);

#endif /* BCM4360_H */
