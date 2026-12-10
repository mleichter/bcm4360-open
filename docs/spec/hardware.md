# Hardware facts (MacBookPro11,1)

Observed with `mmiotrace` while the proprietary driver loaded and associated
(2026-12-10). Raw traces are not published: they contain the MAC address and
possibly key material.

## PCI

| Item | Value |
|---|---|
| PCI ID | `14e4:43a0` (subsystem `106b:0112`, Apple) |
| BAR0 | 32 KiB; the driver maps 16 KiB of it. All register traffic goes here |
| BAR2 | 2 MiB; mapped but not accessed during load and association |

BAR0 layout as used: `0x0000–0x0fff` core window (selected through PCI config
space, not visible in the trace), `0x1000`, `0x2000` and `0x3000` other windows
(rarely used, contents todo).

## Chip and cores

Read through the core window right after load:

| Item | Value |
|---|---|
| ChipCommon chip ID register | `0x15034360`: chip `0x4360`, chip revision 3 |

Cores from the enumeration ROM, as listed by the open driver's probe
(manufacturer `0x4bf` = Broadcom, `0x43b` = ARM):

| Core | Manuf | ID | Rev | Registers | Wrapper |
|---|---|---|---|---|---|
| ChipCommon | `0x4bf` | `0x800` | 43 | `0x18000000` | `0x18100000` |
| 802.11 MAC (D11) | `0x4bf` | `0x812` | 42 | `0x18001000` | `0x18101000` |
| ARM Cortex-R4 | `0x4bf` | `0x83e` | 2 | `0x18002000` | `0x18102000` |
| PCIe Gen2 | `0x4bf` | `0x83c` | 1 | `0x18003000` | `0x18103000` |
| unknown | `0x4bf` | `0x81a` | 17 | `0x18004000` | `0x18104000` |
| bus infrastructure | `0x43b` | `0x135`, `0x367`, `0x366`, `0x301`, `0xfff` | 0 | | |

State after the proprietary driver is unloaded: the D11 core is in reset
with its clock off (wrapper I/O control `0x0`, reset control `0x1`). A
driver must run the core enable sequence before touching D11 registers.

D11 revision 42 means radio registers are reached through `0x3d8`/`0x3da`
(confirmed in the trace).

## PHY and radio

| Item | Value |
|---|---|
| PHY version register (D11 offset `0x3e0`), also `PHY[0x000]` | `0xcb01`: PHY type 11 (AC-PHY), **phyrev 1** |
| `radio[0x001]` | `0x2069`: radio 2069 |
| `radio[0x000]` | `0x0004`: **radio revision 4** |

Radio revision 4 is confirmed independently: all 40 channel tunings in the
trace (channels 1–13, 36–64, 100–140, 149–161 and 38) wrote exactly the values
of the revision-4 tuning record set.

## Confirmed spec items

- PHY write as one 32-bit write to `0x3fc`; reads via `0x3fc`/`0x3fe`.
- Broadcast bit: a write to `PHY[0x1645]` reads back identically from
  `PHY[0x645]`, `[0x845]` and `[0xa45]`.
- PHY init, register defaults (phy-init.md section 2) for phyrev 1: order and
  values match.
- Post-tune values for phyrev < 2 (`PHY[0x33a]` = `0x043f`, …) match.
- 5 GHz RF PLL 150 kHz override and `radio[0x723]` = `0x83e0` match.
- Posted-write flushing reads offset `0x3e0` (PHY version) between writes.

## Reproduced by the open driver

The probe stage of `driver/` (2026-12-10) independently reproduced, on this
hardware:

- enumeration (phase 1), ChipCommon/PMU capabilities and SPROM (phases 2–3);
- the D11 enable sequence (phase 5): afterwards wrapper I/O control `0x5`,
  I/O status `0x100c`, reset control `0x0`; D11 clock control/status
  `0x030b0042` after the force-HT request (HT available, backplane on HT);
- PHY version `0xcb01` and radio ID `0x2069` revision 4 (phase 6).
- the microcode upload and start (phase 7, steps 1–11): the PSM reported
  "MAC suspended" about 120 µs after the start (proprietary driver: about
  150 µs). The ChipCommon/PMU writes the proprietary driver interleaves were
  **not** needed for this. Scratch word 9 read `0x005f` right after the start
  (proprietary driver: `0x5778`, read later, after clearing the receive
  address match table).
- the post-start stage (phase 7): receive address match table cleared and all
  610 initial values written. Read-back matches the image: shared word 5 =
  `0x000000b4` (the image writes it twice, `0x002a0000` first), template
  word 0 = `0x94`. Afterwards MAC control reads `0x84020402`: bit 31 (G-mode
  in `b43` naming) was set by the running microcode, since the initial values
  do not write MAC control.
- phases 8 and 9 (`stage=9`): TX buffer size read as 1536 units; buffer
  table busy bit clears immediately for all 42 entries; DMA control and ring
  address registers read back as written (the RX pointer register keeps only
  the low 16 bits); shared memory byte `0x92` = `0x0acc` as in the trace;
  band initial values (73 entries) written. MAC control reads `0xc4020402`
  after the 8b write of `0x44020402` (bit 31 set again by the microcode).
  Radio regulator ready on the first poll (`radio[0x40b]` = `0x0189`). RC
  calibration: pass 0 → 165 (trace 164, one count of measurement noise),
  pass 1 → 10, pass 2 → 15, matching the proprietary driver. Teardown
  (radio off, DMA off, PSM halted, core reset) leaves the card usable by
  `wl` again.
- PHY init steps 1–4 (`stage=10`): all 23 initial tables written. Read-back
  of the 8/16-bit tables: 8 of 9 tables (1 062 entries) match exactly; table
  `0x01` reads `0xffff` for every entry (not readable through `PHY[0x00f]`,
  or needs another read protocol; todo). TSSI default reads back
  `0x025c` on all three cores (broadcast write confirmed again).
