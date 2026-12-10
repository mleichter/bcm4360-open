# AC-PHY tables

PHY tables are written and read through PHY registers (protocol in
[register-access.md](register-access.md#phy-tables)). This page lists which
tables the PHY initialisation loads and defines the file the driver loads
them from. The table **contents** are not part of this repository: like the
microcode they are extracted from the user's own copy of the proprietary
driver by `tools/bcm4360-fwcutter.py` ([firmware.md](firmware.md)).

## Initial table set, phyrev 0 and 1

Loaded in step 3 of the PHY initialisation ([phy-init.md](phy-init.md)), in
this order, each from start offset 0. "Source" is the symbol the extraction
tool reads; per-core tables exist three times with table IDs `0x40` apart
(core 0, 1, 2).

| # | Table ID | Width | Entries | Source (proprietary driver) |
|---|---|---|---|---|
| 1 | `0x01` | 16 | 128 | `acphy_mcs_tbl_rev0` |
| 2 | `0x02` | 8 | 38 | `acphy_tx_evm_tbl_rev0` |
| 3 | `0x04` | 8 | 256 | `acphy_rx_evm_shaping_tbl_rev0` |
| 4 | `0x03` | 32 | 256 | `acphy_noise_shaping_tbl_rev0` |
| 5 | `0x05` | 32 | 22 | `acphy_phasetrack_tbl_rev0` |
| 6–8 | `0x40`/`0x60`/`0x80` | 16 | 128 | `acphy_est_pwr_lut_core{0,1,2}_rev0` |
| 9–11 | `0x41`/`0x61`/`0x81` | 32 | 128 | `acphy_iq_lut_core{0,0,2}_rev0` (see note) |
| 12–14 | `0x42`/`0x62`/`0x82` | 16 | 128 | `acphy_loft_lut_core{0,1,2}_rev0` |
| 15–17 | `0x40`/`0x60`/`0x80` | 16 | 128 | `acphy_papd_comp_rfpwr_tbl_core{0,1,2}_rev0` |
| 18–20 | `0x47`/`0x67`/`0x87` | 32 | 64 | `acphy_papd_comp_epsilon_tbl_core{0,1,2}_rev0` |
| 21–23 | `0x48`/`0x68`/`0x88` | 32 | 64 | `acphy_papd_cal_scalars_tbl_core{0,1,2}_rev0` |

Notes:

- Entries 6–8 and 15–17 write the same table IDs; the second write wins.
  Both are kept so that the write sequence matches the trace.
- Entry 10 (core 1) uses the core 0 data in the proprietary driver's list.
  Reproduced as is.
- 8-bit entries are written as 16-bit values to `PHY[0x00f]`.

**Verified:** all 23 tables of the extracted file match the table writes in
the trace value for value, in this order. On hardware, read-back through
`PHY[0x00f]` matches for all 8/16-bit tables except `0x01`, which reads
`0xffff` throughout.

Separate table lists exist for phyrev 2/5, 3 and 6; they are not needed for
the BCM4360 in the MacBookPro11,1 and not extracted yet.

## File format `acphy-tables-rev0.bin`

Little-endian throughout.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `0x54504341` (`"ACPT"`) |
| 4 | 4 | number of tables *n* |
| 8 | … | *n* table records |

Table record:

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | table ID |
| 2 | 2 | entry width in bits (8, 16 or 32) |
| 4 | 4 | start offset (entry index) |
| 8 | 4 | number of entries *m* |
| 12 | *m* × width/8 | entries |
| … | 0–3 | zero padding to a multiple of 4 bytes |

The driver must check the magic, that every record lies inside the file,
that widths are 8/16/32 and that table IDs fit in 16 bits.

## Channel tuning records `chan-tuning-2069r4.bin`

77 records of 58 little-endian 16-bit words, format in
[radio-2069-tuning.md](radio-2069-tuning.md#per-channel-tuning-record).
Order: channels 184–216 (4.9 GHz, 13 records), 34–165 (5 GHz, 50 records),
1–14 (2.4 GHz, 14 records). **Verified:** the record for channel 1 matches
all 50 radio writes of the traced channel set.

## Channel-set constants `acphy-chanset-rev0.bin`

Same format as the initial table set, 24 records (C0–C23), written at the
points listed in [chanset.md](chanset.md#analog-filters-and-channel-tables-step-52-second-part):

| Record | Table | Width | Offset | Entries |
|---|---|---|---|---|
| C0 | `0x0a` | 8 | `0x020` | 32 |
| C1 | `0x07` | 16 | `0x020` | 16 |
| C2 | `0x07` | 16 | `0x090` | 16 |
| C3 | `0x07` | 16 | `0x121` | 2 |
| C4 | `0x07` | 16 | `0x131` | 2 |
| C5 | `0x07` | 16 | `0x124` | 2 |
| C6 | `0x07` | 16 | `0x137` | 2 |
| C7 | `0x07` | 16 | `0x000` | 16 |
| C8 | `0x10` | 32 | `0x4c4` | 243 |
| C9–C14 | `0x07` | 16 | `0x030`, `0x0a0`, `0x040`, `0x0b0`, `0x050`, `0x0c0` | 8 each (20/40 MHz) |
| C15–C20 | `0x07` | 16 | same offsets | 8 each (80 MHz) |
| C21 | `0x07` | 16 | `0x010` | 16 |
| C22 | `0x07` | 16 | `0x080` | 16 |
| C23 | `0x11` | 48 | `0x000` | 12 |

**Verified:** all records except C15–C20 match the traced writes of the
channel set (C15–C20 are for 80 MHz, not traced yet).
C0 is the front-end control map for femctrl 2, sub 1 (MacBookPro11,1).

## TX gain tables `acphy-txgain-2069r4.bin`

Same format, two records of table `0x20` with **48-bit** entries (three
little-endian 16-bit words each, written as described in
[register-access.md](register-access.md#phy-tables)), 128 entries from
offset 0:

| Record | Use |
|---|---|
| T0 | 2.4 GHz, radio revision 4, external PA |
| T1 | 5 GHz, radio revision 4, external PA |

**Verified:** T0 matches all 384 traced words of the channel set on
channel 1. T1 is not traced yet.
