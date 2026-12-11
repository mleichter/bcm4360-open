# Setting a channel (AC-PHY, radio 2069)

The channel-set sequence tunes radio and PHY to a chanspec
([chanspec.md](chanspec.md)). It runs once during PHY init
([phy-init.md](phy-init.md) step 5) with the **init flag** set, and again on
every channel change without it.

Notation as in [phy-init.md](phy-init.md). In addition:

- **band changed**: init flag set, or the band (2.4 GHz vs. 5 GHz) differs
  from the last channel set.
- **bandwidth changed**: init flag set, or bits `0x3800` of the chanspec
  differ from the last channel set.
- **nrx**: number of RF cores (3 on the BCM4360).
- Per-core PHY registers: core *c* adds `0x200 × c` to the core-0 register
  (`0x6d4`, `0x8d4`, `0xad4`). Per-core radio registers: core *c* adds
  `0x200 × c` (see register-access.md).
- **fgc on/off**: set/clear bit 1 ("force gated clock") of the D11 I/O
  control register (D11 wrapper offset `0x408`, see bring-up.md), with
  read-modify-write.

Only branches that apply to the BCM4360 (chip ID `0x4360`) with radio 2069
**major revision 0** are listed; the MacBookPro11,1 has phyrev 1 and radio
revision 4. Branches for other phy revisions are noted where they were seen.

## Helper sequences

### Reset CCA

phyrev 2, 5, 6 have a longer variant (todo). For all other revisions:

1. fgc on.
2. *v* = `PHY[0x001]`; `PHY[0x001]` = *v* `| 0x4000`.
3. Wait 1 µs.
4. `PHY[0x001]` = *v* `& ~0x4000`.
5. fgc off.
6. Wait 2 µs.

### Carrier-search hold and release

The hold nests: a counter (software, starts at 0) counts holds. Only the first
hold and the last release touch the hardware.

**Hold**:

1. If the counter is 0:
   1. `PHY[0x140]` bits 0–2 = `0b100` (classifier: only bit 2 enabled).
   2. Clear bit 4 of `PHY[0x2ed]`, `[0x2f1]`, `[0x2f5]`, `[0x2f9]` (OFDM
      carrier search off).
   3. For each core: set bit 14 of `PHY[0x6d4]` (+ core offset).
      (phyrev 0 instead writes `0xffff` to `PHY[0x6da]` per core.)
   4. `PHY[0x339]` = 0.
2. Counter + 1.
3. Reset CCA.

**Release**:

1. Counter − 1. If it is now 0:
   1. `PHY[0x140]` bits 0–2 = `0b111` on 2.4 GHz, `0b110` on 5 GHz.
   2. Set bit 4 of `PHY[0x2ed]`, `[0x2f1]`, `[0x2f5]`, `[0x2f9]`.
   3. For each core: clear bit 14 of `PHY[0x6d4]` (+ core offset).
      (phyrev 0: `PHY[0x6da]` per core = `0x404e`.)
   4. `PHY[0x339]` = `0x0fff`.

No reset CCA on release.

### Synthesiser restart (after the tuning writes)

Radio registers, core 0 only:

1. Clear bit 14 of `radio[0x8e5]`.
2. Clear bit 0 of `radio[0x8d0]`.
3. Clear bit 6 of `radio[0x8e8]`.
4. Clear bit 13 of `radio[0x8dc]`.
5. Wait 11 µs.
6. Set bit 0 of `radio[0x8d0]`.
7. Set bit 6 of `radio[0x8e8]`.
8. Wait 1 µs.
9. Set bit 13 of `radio[0x8dc]`.

## Sequence

Input: chanspec *cs*; channel number *ch* = *cs* bits 0–7.

### 1. Find the tuning record

Look up the record for *ch* in the radio's tuning records
([radio-2069-tuning.md](radio-2069-tuning.md)). If there is none, stop and
change nothing.

### 2. Band and bandwidth bookkeeping

1. phyrev 2, 3, 5, 6 with the init flag: set bit 9 of `PHY[0x40a]`.
2. Determine *band changed* and remember the new band.
3. Save *g* = `PHY[0x19e]`. Set bit 1, then bit 0 of `PHY[0x19e]`
   (two read-modify-writes).
4. Determine *bandwidth changed*; if so, remember the new bandwidth and,
   unless the init flag is set, program the MAC bandwidth: D11 wrapper I/O
   control bits 6–7 = 1 (20 MHz), 2 (40 MHz) or 3 (80 MHz) (bring-up sets
   1). Then wait 2 µs.

### 3. Prepare the PHY

1. `PHY[0x003]` bit 8 = 1 on 5 GHz, 0 on 2.4 GHz.
2. Reset the carrier-search hold counter to 0, then **hold** carrier search.
3. The new chanspec becomes the current one.
4. If band or bandwidth changed: set bit 8 of `PHY[0x728]`, wait 1 µs, clear
   it.

### 4. Tune the radio

1. Write the 50 radio registers of the tuning record, then the fixed
   adjustments and (5 GHz) the RF PLL 150 kHz setting
   ([radio-2069-tuning.md](radio-2069-tuning.md)).
2. Synthesiser restart (above).

### 5. Restore and PHY channel setup

1. Restore bits 1 and 0 of `PHY[0x19e]` from *g* (bit 1 first).
2. With the init flag: **init-only PHY settings**, then **analog filters
   and channel tables** (sections below).
3. If band changed: **band-dependent settings** (section below).
4. If bandwidth changed: **bandwidth-dependent settings** (section below).
5. If band or bandwidth changed (or init): **eLNA bypass microcode
   parameters** (below).
6. **Channel-dependent PHY setup** (section below).
7. Software-only bookkeeping (calibration cache per channel, desense
   state); reads the TSF timer (D11 `0x180`/`0x184`). No register writes.
8. **RX gain stages** (section below).
9. **Clip detectors** (section below).
10. **Desense defaults** (section below).
11. **Only on init or bandwidth change:** Reset CCA, wait 1 µs, then the
    radio calibration poll (section below).
12. **TX gain by index** for every core (section below).
13. Disable hardware TX power control: `PHY[0x070]` bits 13–15 = 0 (if
    they were all set before, first save each core's current index
    `PHY[0x640]` (+core offset) bits 8–14).
14. `PHY[B|0x641]` = `0x7f00` + *v*, *v* = TSSI visibility threshold:
    phyrev < 2: `0x26` on boards whose FEM type is `0x203`; BCM4360 boards
    of type `0x137`/`0x117`: `0x14`; of type `0x134`/`0x112` on channels
    above 148: `0x16`; otherwise `0x18` (MacBookPro11,1: `0x18`). phyrev
    3: `0x1c`; later revisions `0x80`.
15. Restore the TX power control mode in effect before step 13 (wl:
    hardware control on): `PHY[0x070]` bits 13–15 = 7; for each core with
    a saved index from step 13, `PHY[0x644]` (+core offset) bits 0–6 =
    that index.
16. If the RX core mask differs from `(1 << (PHY[0x00b] & 7)) − 1` or
    from the TX core mask: set the RX core state (todo; not on this board
    with all three cores).
17. Reset CCA.
18. (Software only: RX gain error per core, from the SROM RX gain error
    value and split(*c*, `0x45`, 0) of step 5.9.)

### 6. Release

1. phyrev 2, 5, 6: clear bit 0 of `PHY[0x400]`.
2. **Release** carrier search.

## Init-only PHY settings (step 5.2, first part)

For phyrev 0 and 1 (the branches for phyrev 2, 3, 5 and 6 add more and are
not specified here):

1. Set bits 6–8 of `PHY[0x19e]`.
2. 2.4 GHz only: `PHY[0x3c4]` = `0x0668`.
3. Set bit 9 of `PHY[0x19e]`.
4. `PHY[0x19e]` bits 2–5 = `0b0100`.
5. `PHY[0x1f2]` = `0x00c8`.
6. phyrev < 2: `PHY[0x026]` = `0x0092`.
7. `PHY[0x1ed]` = `0x0050`; `PHY[0x025]` = `0x0030`.
8. Set bit 4 of the D11 I/O control register (core flag; already set after
   bring-up on the MacBookPro11,1).
9. Clear bit 9 of `PHY[0x40f]`.
10. Clear bit 5 of `PHY[0x2f1]`, `[0x2ed]`, `[0x2f9]`, `[0x2f5]`, in that
    order.
11. Bits 0–7 of `PHY[0x2ef]`, `[0x2eb]`, `[0x2f7]`, `[0x2f3]` = `0x55`
    (not on phyrev 3).
12. `PHY[0x400]` = 0.
13. Clear bit 12 of `PHY[0x1ca]` (phyrev 2, 3, 5, 6: set it).
14. Reset CCA.
15. Set bit 2 of `PHY[0x072]`.
16. Clear bit 5 of `PHY[0x1b0]`; set bit 12 of `PHY[0x1b1]`; clear bit 15 of
    `PHY[0x1b6]`.
17. For each core: set bit 9, then bit 10 of `PHY[0x690]` (+ core offset).
18. `PHY[0x1e6]` = `0x0030`.
19. **Hardware ACI detector setup** (below).
20. `PHY[0x358]` = `0xc07f`.

### Hardware ACI detector setup

Parameters (software defaults; the values in brackets are those observed on
the MacBookPro11,1):

| Name | Value |
|---|---|
| *enable* | 0 |
| *board* | 1: program the detector thresholds (steps 2–3); 1 at init, 0 in the band settings |
| *e* | 1 |
| *w0* | 0 |
| *w1* | 0 |
| *w2* | 0 |
| *s0* | 15 |
| *s1* | 15 |
| *n* | 1 |
| *t1* | 1000 |
| *t2* | 500 |
| *period* | 300 |

1. For each core: `PHY[0x728]` (+ core offset) bits 11–13 = *enable*
   (so bit 11 = *enable*, bits 12–13 cleared); set bit 14 of `PHY[0x721]`
   (+ core offset).
2. If *board*: for each core *c*:
   1. `radio[0x045]` (+ core offset) bit 7 = *e*.
   2. Clear bits 13–15, bits 11–12 and bit 10 of `radio[0x049]`
      (three separate read-modify-writes).
   3. `radio[0x049]` bits 8–9 = *w0*, bit 6 = *w1*, bit 7 = *w2*
      (three read-modify-writes).
3. If *board*, with base *b* = `0x550` (phyrev < 2) or `0x5a0` (otherwise):
   1. `PHY[b]`: bits 0–3 = `0xd`, bits 4–7 = *s0*, bits 8–11 = *s0*
      (other bits kept).
   2. `PHY[b+1]`: bits 0–3 and bits 4–7 = *s1* (bits 8–15 kept).
   3. `PHY[b+2]` = `PHY[b+3]` = *n*.
   4. `PHY[b+4]` = `PHY[b+5]` = *t1*.
   5. `PHY[b+6]` = `PHY[b+7]` = *t2*.
   6. *p* = *period* × 10000 / 8; `PHY[b+8]` = low 16 bits of *p*,
      `PHY[b+9]` = high bits.

Observed: `PHY[0x550]` `0x022c` → `0x0ffd`, `PHY[0x551]` `0x0011` → `0x00ff`,
`PHY[0x558]` = `0xb8d8`, `PHY[0x559]` = `0x0005`.

## Analog filters and channel tables (step 5.2, second part)

Uses the RC calibration results of phase 9d ([bring-up.md](bring-up.md)):
*bw* = pass 0 result (observed 164; default `0x80` if the calibration did
not run) and *cap* = pass 2 result (observed 15; default `0x0c`).

The constant tables are not part of this specification. They come from
`acphy-chanset-rev0.bin`, extracted from the user's own copy of the
proprietary driver. That file has the same format as the initial table set
([phy-tables.md](phy-tables.md)); its records are numbered **C0**–**C8**
below. A record is written with the table-write protocol: its table ID,
width and start offset, then all its entries.

1. Save *g2* = `PHY[0x19e]`; set bit 1.
2. **Front-end control** (below).
3. **TX filter**: for each core *c* and *i* = 0…8: *lo* = table 7 entry
   `0x142 + 0x10·c + i`, *hi* = entry `0x362 + 0x10·c + i`. Read both
   (16-bit reads), form *v* = *hi* << 16 | *lo*, set bits 9–16 of *v* to
   *bw* and bits 17–24 to *bw*, write *lo* = bits 0–15 back first, then
   *hi* = bits 16–24.
4. **DAC buffer**: for each core *c* with base *t* = `0x3f0`, `0x060`,
   `0x0d0` (cores 0, 1, 2), for each pair (offset, shift) in this order:
   (`0xb`, 0), (`0xb`, 6), (`0xc`, 0), (`0xc`, 6), (`0xe`, 0), (`0xe`, 6),
   (`0xf`, 0), (`0xf`, 6), (`0xa`, 0): read table 7 entry *t* + offset as *v*;
   *f* = ((*v* >> shift) `& 0x20`) `|` *cap*; write back
   (*v* `& 0xfc0`) `|` *f* for shift 0, or (*v* `& 0x3f`) `|` *f* << 6 for
   shift 6.
5. **RX filter**: *x* = *bw* × `0xdd` >> 8 for mode 0 and *bw* × `0xd7` >> 8
   for modes 1 and 2 (phyrev < 2; phyrev ≥ 2: *x* = *bw* for all). For each
   mode, then each core *c*:

   | Mode | *lo* entry | *hi* entry |
   |---|---|---|
   | 0 | `0x140 + 0x10·c` | `0x360 + 0x10·c` |
   | 1 | `0x141 + 0x10·c` | `0x361 + 0x10·c` |
   | 2 | `0x441 + 2·c` | `0x440 + 2·c` |

   Read both, *v* = *hi* << 16 | *lo*; bits 6–13 = *x*, bits 17–24 = *bw*;
   write *lo*, then *hi* (bits 16–24).

   Steps 3, 4 and each of the three modes of step 5 are separate
   sub-steps that each save `PHY[0x19e]`, set its bit 1 and restore it
   afterwards (no effect here, bit 1 is already set).
6. Write records C1–C6 (table 7).
7. phyrev 2, 5, 6 differ (todo). phyrev 0/1: write record C7.
8. Table 7 entries `0x3c6`, `0x3c7`, `0x3d6`, `0x3d7`, `0x3e6`, `0x3e7` =
   `0x0020` (one 16-bit write each).
9. If a board flag (todo: which; clear on the MacBookPro11,1) is set:
   2.4 GHz writes table 7 entry `0x080` = `0x0078`; 5 GHz uses another flag.
10. phyrev < 2: write record C8.
11. Restore bit 1 of `PHY[0x19e]` from *g2*.

Observed on channel 1 (first entry each): table 7 `0x142` `0x00db`/`0x0101`
→ `0x48db`/`0x0149`; `0x06b` → `0x0b2f`, then `0x0bef`; `0x441`/`0x440` →
`0x2252`/`0x0148`.

### Front-end control

Selected by two board settings: *femctrl* (SPROM/NVRAM variable) and the
low three bits of *boardflags3*, here called *sub*. The MacBookPro11,1 uses
**femctrl 2, sub 1** (deduced from the trace; fields in [srom.md](srom.md)). Only
that combination is specified:

1. Write table `0x0a`, 8-bit entries, 32 entries at offset `0x00`: all 0
   except entries 2, 6, 18, 22 = 4, entry 9 = 1, entry 25 = 2.
2. Write record C0 (table `0x0a`, offset `0x20`).
3. Write the 32 entries of step 1 again, at offset `0x40`.
4. Set bit 8 of `PHY[0x40a]`; `PHY[0x414]` = `0x0555`.
5. ChipCommon chip control (`0x028`): set bit 3.
6. `PHY[0x418]` bits 2–5 = 4 (*sub* = 0: 0).
7. phyrev ≠ 0: set bit 9 of `PHY[0x40a]`.
8. ChipCommon GPIOs 5 and 7 (mask `0x00a0`): output value 0 (`0x064`),
   output enable 1 (`0x068`), control 0 (`0x06c`), each read-modify-write.
   (*sub* = 0 also does the same with GPIO 4 as output 0, enable 1,
   control 0.)
9. If bit 0 of *boardflags2* is set (set on the MacBookPro11,1), phyrev 1:
   ChipCommon chip control bit 24 set (phyrev 0: bit 2).

Observed: `PHY[0x40a]` `0x0290` → `0x0390`, `PHY[0x418]` stays `0x0010`,
chip control `0x0` → `0x8` → `0x01000008`, GPIO output enable stays
`0xa7`.

## Band-dependent settings (step 5.3)

For radio 2069, phyrev 0/1, chip `0x4360`. *txmask* is the TX core mask
(bit *n* = core *n*; 7 on the MacBookPro11,1).

1. Save *g3* = `PHY[0x19e]`; set bit 1.
2. Band registers:

   | | 2.4 GHz | 5 GHz |
   |---|---|---|
   | `PHY[0x1ec]` | `0x0002` | `0x9c40` (40000) |
   | `PHY[0x2e4]` bits 8–13 | `0x0f` | `0x08` |

3. **TX gain table**: write table `0x20`, 48-bit entries, 128 entries from
   offset 0. The table depends on band, PA type and radio revision; it is
   not part of this specification. For radio revision 4 with external PAs
   (board setting *extpagain* ≠ 2 for the band; the MacBookPro11,1 has
   external PAs) and *boardflags3* bits 4–6 = 0, the driver uses records
   T0 (2.4 GHz) and T1 (5 GHz) of `acphy-txgain-2069r4.bin`
   ([phy-tables.md](phy-tables.md)). Internal PAs and other revisions use
   other tables (todo).
4. If *pdgain5g* is 9 or 16: table 7 entry `0x18e` = `0x0049` on 5 GHz,
   `0x0000` on 2.4 GHz (16-bit write).
5. For each core: set bit 2 of `PHY[0x727]`, clear bit 4 of `PHY[0x73c]`
   (+ core offset).
6. **TSSI detector path**:
   1. Set bit 0 of `radio[0x548]`; `radio[0x549]` = `radio[0x54a]` =
      `radio[0x54b]` = `radio[0x54c]` = 0.
   2. Clear bit 0 of `radio[0x40b]`.
   3. For each core *c* in *txmask* (per-core radio registers add
      `0x200 × c`):
      1. `radio[0x01a]` bits 4–7 = 1 (radio major revision ≠ 0 on 5 GHz:
         3); set bit 2 of `radio[0x01a]`.
      2. Core 0: `radio[0x54b]` bits 8–15 = 1. Core 1: `radio[0x54b]` bits
         0–7 = 1. Core 2: `radio[0x54c]` bits 8–15 = 1. (Not per-core
         registers.)
      3. `radio[0x01a]` bits 8–9 = 0; clear bit 1 of `radio[0x017]`.
      4. Radio major revision 0: clear bit 2 of `radio[0x01f]`; set bit 8
         of `radio[0x170]`.
7. Hardware ACI detector setup (see above) with *enable* = *aci* and
   *board* = 0, so only its step 1 runs.
8. **w2nb setup** with *w2nb*: for each core: `PHY[0x729]` bit 12 =
   *w2nb*; set bit 12 of `PHY[0x721]` (+ core offset); if *w2nb*: radio
   `0x033` (core *c*) bits 12–15 = 4.

   *aci* and *w2nb* are the interference mode (see "Interference
   mitigation"): both 0 during the first channel set, 1 afterwards.
9. **Clear TX IQ/LO coefficients**: for each core *c*: table `0x0c`
   entries `0x60 + 4c` and `0x61 + 4c` = 0, entry `0x62 + 4c` = 0;
   `radio[0x002]`…`radio[0x005]` (+ core offset) = 0;
   `PHY[0x6a0]` = `PHY[0x6a1]` = 0 (+ core offset).
10. phyrev < 2: with *f* = a software flag (0 here):

    | | *f* = 0 | *f* ≠ 0 |
    |---|---|---|
    | `PHY[0x2d1]` bits 4–7 | 4 | 2 |
    | `PHY[0x2d1]` bits 8–11 | 4 | 0 |
    | `PHY[0x2d2]` bits 4–7 | 4 | 2 |
    | `PHY[0x2d2]` bits 8–11 | 4 | 2 |

11. Restore bit 1 of `PHY[0x19e]` from *g3*.

Observed: `PHY[0x2e4]` `0x0420` → `0x0f20`; `radio[0x01a]`
`0x0004` → `0x0014`; `radio[0x54b]` → `0x0101`, `radio[0x54c]` → `0x0100`;
`PHY[0x2d1]` `0x2024` → `0x2444`, `PHY[0x2d2]` `0x2224` → `0x2444`.

## Bandwidth-dependent settings (step 5.4)

For phyrev 0, 1 (and 3 where noted). Bandwidth from chanspec bits
`0x3800`: `0x1000` = 20 MHz, `0x1800` = 40 MHz, `0x2000` = 80 MHz.

1. Save *g4* = `PHY[0x19e]`; set bit 1.
2. Read-modify-write the following fields:

   | Register | Bits | 20 MHz | 40 MHz | 80 MHz |
   |---|---|---|---|---|
   | `PHY[0x076]` | 0–2 | 1 | 2 | 3 |
   | `PHY[0x140]` | 11 | 1 | 0 | 0 |
   | `PHY[0x164]` | 4 | 1 | 0 | 0 |
   | `PHY[0x180]` | 0–4 | `0x15` | `0x0b` | `0x05` |
   | `PHY[0x181]` | 0–10 | `0x146` | `0x181` | `0x17a` |
   | `PHY[0x182]` | 0–10 | `0x088` | `0x05a` | `0x09e` |
   | `PHY[0x183]` | 0–10 | `0x146` | `0x181` | `0x17a` |
   | `PHY[0x184]` | 0–10 | `0x76e` | `0x793` | `0x7ca` |
   | `PHY[0x185]` | 0–10 | `0x1a8` | `0x1b7` | `0x1b2` |
   | `PHY[0x186]` | 0–10 | `0x0a3` | `0x0c1` | `0x0bd` |
   | `PHY[0x187]` | 0–10 | `0x0f4` | `0x102` | `0x114` |
   | `PHY[0x188]` | 0–10 | `0x0a3` | `0x0c1` | `0x0bd` |
   | `PHY[0x189]` | 0–10 | `0x684` | `0x6c0` | `0x6d6` |
   | `PHY[0x18a]` | 0–10 | `0x0ad` | `0x0a9` | `0x0a2` |
   | `PHY[0x18b]` | 0–10 | `0x0e5` | `0x162` | `0x16c` |
   | `PHY[0x18c]` | 0–10 | `0x068` | `0x042` | `0x06f` |
   | `PHY[0x18d]` | 0–10 | `0x0e5` | `0x162` | `0x16c` |
   | `PHY[0x18e]` | 0–10 | `0x6be` | `0x75c` | `0x793` |
   | `PHY[0x18f]` | 0–10 | `0x19e` | `0x1b3` | `0x1b2` |
   | `PHY[0x190]` | 0–10 | `0x073` | `0x0b1` | `0x0b6` |
   | `PHY[0x191]` | 0–10 | `0x0b2` | `0x0ed` | `0x0ff` |
   | `PHY[0x192]` | 0–10 | `0x073` | `0x0b1` | `0x0b6` |
   | `PHY[0x193]` | 0–10 | `0x5fe` | `0x692` | `0x6b4` |
   | `PHY[0x194]` | 0–10 | `0x0cc` | `0x0af` | `0x0a8` |
   | `PHY[0x1b5]` | 0–7 | `0x97` | `0x8b` | `0x97` |

   In this order. 5 GHz only, then:

   | Register | Bits | 20 MHz | 40/80 MHz |
   |---|---|---|---|
   | `PHY[0x250]` | 0–7 | `0x19` | `0x32` |
   | `PHY[0x261]` | 0–11 | `0x014` | `0x028` |
   | `PHY[0x262]` | 0–11 | `0x0c8` | `0x190` |
   | `PHY[0x263]` | 0–11 | `0x019` | `0x032` |

   Then, all bands:

   | Register | Bits | 20 MHz | 40 MHz | 80 MHz |
   |---|---|---|---|---|
   | `PHY[0x312]` | 0–7 | `0x13` | `0x13` | `0x09` |
   | `PHY[0x313]` | 8–15 | `0x13` | `0x13` | `0x09` |

3. For each core (+ core offset):

   | Register | Bits | 20 MHz | 40 MHz | 80 MHz |
   |---|---|---|---|---|
   | `PHY[0x6ed]` | 0–7 | `0x0a` | `0x14` | `0x14` |
   | `PHY[0x6ef]` | 0–7 | `0x17` | `0x2a` | `0x54` |
   | `PHY[0x6ef]` | 8–15 | `0x0e` | `0x16` | `0x2c` |

4. For each core: `PHY[0x6ef]` bits 0–7 = `0x0f` / `0x1e` / `0x3c` (20 / 40 /
   80 MHz). (phyrev 2, 5, 6 depend on a board flag; todo.)
5. TX filter entry 8 only: as in the TX filter step above, but for *i* = 8
   alone and setting bits 3–5 and 6–8 of *v* (both) to *q*, leaving the
   other fields: *q* = 3 / 4 / 5 for phyrev < 2, 5 / 5 / 6 otherwise
   (20 / 40 / 80 MHz).
6. phyrev 0 only: `PHY[B|0x6d4]` = `0x0cc0` (80 MHz) or `0x0c60`.
7. phyrev < 2 or 3: table 4, 8-bit entries: at offset 1 write
   (8, 6, 4) and at offset `0x3d` write (4, 6, 8) for 20 MHz; for 40 and
   80 MHz write (0, 0, 0) at both offsets.
8. For each core: `PHY[0x73a]` bit 7 = 1 (phyrev 0 and not 80 MHz: 0);
   set bit 9 of `PHY[0x725]` (+ core offset).
9. 80 MHz only: table `0x14`, 48-bit entries `0x30`, `0x31`, `0x32` =
   words (`0x0fd2`, `0x0096`, 0), (`0x0fc2`, `0x0086`, 0),
   (`0x0fd2`, `0x0086`, 0).
10. Write records C9–C14 (20 and 40 MHz) or C15–C20 (80 MHz) of
    `acphy-chanset-rev0.bin`.
11. Table `0x14`, 48-bit entry `0x33` = words (*w0*, *w1*, *w2*): 20 MHz
    (`0xe800`, `0x0084`), 40 MHz (`0x4800`, `0x0084`), 80 MHz (`0x0800`,
    `0x0086`). The proprietary driver leaves *w2* uninitialised (observed
    `0xca33`, stack contents); this specification writes 0.
12. Write records C21 and C22.
13. phyrev 2, 5, 6: `PHY[0x171]`, `PHY[0x16e]` (todo). All others:
    `PHY[0x197]` = `0x0014`, `PHY[0x198]` = `0x0010` (20 MHz), or `0x001e`
    and `0x0014`.
14. Restore bit 1 of `PHY[0x19e]` from *g4*.

40 MHz verified on hardware (2026-12-11; channel 1 / 20 MHz → centre
channel 38 / 40 MHz, upper sideband, band and bandwidth change together,
compared write by write with wl): 2571 of 2654 writes equal, including the
MAC bandwidth bits and the 40 MHz values of this section; the rest are the
differences listed under "Band init sequence" and table `0x14` entry
`0x33` word 2 (step 5.3). 80 MHz (step 9, records C15–C20 and the 80 MHz
columns) is not verified: the reference trace has no 80 MHz channel.
The 40 MHz filter entries (table 7 `0x14a`/`0x36a` and the following
cores) follow the RC calibration result and vary by one step between runs.

## eLNA bypass microcode parameters (step 5.5)

Applies when the board supports high-RSSI eLNA bypass (it does on the
MacBookPro11,1, phyrev < 2). With bypass disabled for the current band (the
case observed), write microcode shared memory (see bring-up.md):
`shm[0x032]` = `0x0032`, `shm[0x180]` = `0x0527`, `shm[0x182]` = `0x01f4`.
The enabled case uses band-specific thresholds (todo).

## Channel-dependent PHY setup (step 5.6)

Input: the tuning record of the channel (word 1 = frequency in MHz,
words 52–57).

1. phyrev < 2:
   1. Clear bit 3 and bits 7–9 of `PHY[0x410]` (two read-modify-writes).
   2. For each core (+ core offset), in this order: clear bit 3 of
      `PHY[0x73a]`, bit 6 of `PHY[0x725]`, bit 4 of `PHY[0x73a]`, bit 7 of
      `PHY[0x725]`, bits 0–2 of `PHY[0x73a]`, bit 5 of `PHY[0x725]`.
2. **Farrow resampler**: the files `rx-farrow.bin` and `tx-farrow-dac1.bin`
   each hold three blocks (20, 40, 80 MHz) of 123 entries of 12 bytes:
   byte 0 channel number, bytes 2–3 frequency, then four 16-bit words
   *w0*…*w3* at bytes 4–11 (little-endian). Find the entry for the channel
   in the block for the current bandwidth of `rx-farrow.bin`; if there is
   none, skip to step 4. With the RX entry:
   `PHY[0x19a]` = *w0*, `PHY[0x19b]` = *w1*, `PHY[0x19c]` = *w2*,
   `PHY[0x199]` = *w3*, then the same four values to `PHY[0x1a1]`,
   `[0x1a2]`, `[0x1a3]`, `[0x1a0]`.
   With the entry at the same position in `tx-farrow-dac1.bin` (DAC mode 1;
   modes 2 and 3 use other tables, todo): `PHY[B|0x603]` = *w0*,
   `PHY[B|0x602]` = *w1*, `PHY[B|0x607]` = *w2*, `PHY[B|0x606]` = *w3*.
3. `PHY[B|0x601]` = `PHY[0x601]`. (A special case for 5310 MHz at 40 MHz
   with a software flag is not specified.)
4. **TSSI detector bias**: *t* = the board's *pdgain* setting for the band
   (SROM variables pdgain2g / pdgain5g; 16 on the MacBookPro11,1 for
   2.4 GHz, whose range-0 entry equals that of 9), *r* = frequency range (see "Frequency ranges"; pdgain5g is 16 on
   the MacBookPro11,1).
   `acphy-pdgain-bias.bin` holds 20 × 5 entries of 6 bytes; the entry at
   byte offset 30·*t* + 6·*r* is (*a0*, *a1*, *a2*, *b0*, *b1*, *b2*).
   Save `PHY[0x19e]`, set bit 1; for each core *c* in *txmask*: table 7
   entry `0x3cd + 0x10·c` = (*ac* `& 7`) `|` *bc* << 3 (written whole);
   restore bit 1 of `PHY[0x19e]`. The proprietary driver reads the entry
   first but does not use the value.
5. `PHY[0x371]`…`PHY[0x376]` = tuning record words 52–57.
6. Sideband (chanspec bits 8–10) dependent fields:
   - 20 MHz: clear bit 4 of `PHY[0x164]`; `PHY[0x30f]` bits 14–15 = 0.
   - 40 MHz: if chanspec bits 8–13 = `0x19` (upper sideband): set bit 4 of
     `PHY[0x164]`, `PHY[0x30f]` bits 14–15 = 1; otherwise clear bit 4,
     bits 14–15 = 0.
   - 80 MHz: `PHY[0x30f]` bits 14–15 = chanspec bits 8–10 (0–3).
7. `PHY[0x31c]`, `[0x31d]`, `[0x31e]`, `[0x31f]` = `0x00ff` on 2.4 GHz
   (phyrev 2, 3, 5, 6: `0x0080`); on 5 GHz `0x0100` for 80 MHz with
   phyrev < 2, else `0x00bf`.
8. **CRS minimum power**: per core and frequency range, the driver keeps an
   offset *o* (signed, initial −30 for phyrev < 2). For each core:
   *k* = *o* + `0x22` (20 MHz), *o* + 3 + `0x21` (40 MHz), *o* + 7 + `0x1e`
   (80 MHz); if *k* > 14 as unsigned: *k* = 0 if negative, else 14.
   *m*[core] = row *k* of:

   | *k* | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 |
   |---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
   | 20 MHz | `2d` | `30` | `33` | `35` | `36` | `39` | `3c` | `3f` | `42` | `44` | `46` | `48` | `4b` | `4e` | `50` |
   | 40 MHz | `2c` | `2e` | `30` | `32` | `34` | `36` | `38` | `3a` | `3c` | `3f` | `42` | `45` | `47` | `4a` | `4c` |
   | 80 MHz | `2d` | `2f` | `31` | `33` | `35` | `36` | `37` | `39` | `3a` | `3b` | `3c` | `3d` | `3f` | `41` | `43` |

   With *d1* = *m*[1] − *m*[0], *d2* = *m*[2] − *m*[0] (8-bit), and *m0* =
   *m*[0], under MAC suspend:
   - low byte of `PHY[0x324]`, `[0x330]`, `[0x321]`, `[0x32d]`, `[0x32a]`,
     `[0x336]`, `[0x327]`, `[0x333]` = *m0* (phyrev < 2; other revisions
     scale the second, fourth, … values, todo);
   - both bytes of `PHY[0x910]`, `[0x912]`, `[0x911]`, `[0x913]` = *d1*;
   - both bytes of `PHY[0xb10]`, `[0xb12]`, `[0xb11]`, `[0xb13]` = *d2*.

   Observed with the initial offsets on channel 1: *m0* = `0x36`, *d1* =
   *d2* = 0.
9. phyrev < 2 (and 2, 3, 5, 6), *f* = a board setting (1 on the
   MacBookPro11,1, read from SROM, default 1):
   - Channel 14 (2484 MHz): `PHY[0x3a9]` bits 0–6 = its bits 0–5 (bit 6
     cleared), set bit 11, and use *s* = 0 below.
   - Otherwise: bits 0–6 = bits 0–5 `|` (*f* bit 1) << 6; bit 11 = *f* bit
     2; *s* = *f* bit 0.

   Then (phyrev 0, 1, 3, 4, 7): *s* = 1: `PHY[0x0ec]`…`PHY[0x0f5]` =
   `0x0b54`, `0x0290`, `0x0004`, `0x0a40`, `0x0290`, `0x0005`, `0x0a06`,
   `0x0240`, `0x0005`, `0x0080`; *s* = 0: `0x0a94`, `0x0373`, `0x0005`,
   `0x0a93`, `0x0298`, `0x0004`, `0x0a52`, `0x021d`, `0x0004`, `0x0080`.
10. phyrev < 2 or 3: **reciprocity coefficients** (below).

### Reciprocity coefficients

Only if the board has more than one RX core. *v* = the board's 16-bit
reciprocity calibration value for the frequency range (SROM variable
rpcal2g on 2.4 GHz, rpcal5gb0…rpcal5gb3 for 5 GHz ranges 1–4). The
MacBookPro11,1 has rpcal2g = `0x137c` (deduced: the only value that
reproduces the traced writes).

Let *T*[*i*] = round(512 · sin(*i* · π / 128)) for *i* = 0…63 (0, 13, 25,
…, 511, 512). For each 8-bit code *k* (*k0* = low byte of *v*, *k1* = high
byte), with *i* = *k* bits 0–5 and *q* = bits 6–7, *S* = *T*[*i*],
*C* = *T*[63 − *i*]:

| *q* | re | im |
|---|---|---|
| 0 | *C* | −*S* |
| 1 | −*S* | −*C* |
| 2 | −*C* | *S* |
| 3 | *S* | *C* |

coef(*k*) = (re `& 0x7ff`) `|` (im `& 0x7ff`) << 11 `|` 1 << 22 (11-bit
two's complement fields, 24-bit value).

phyrev < 2, with `PHY[0x19e]` bit 1 set for the duration (saved and
restored):

1. Write record C23 of `acphy-chanset-rev0.bin` (table `0x11`, entries
   0–11, 48-bit).
2. Table `0x11` entries 12…`0x1cb` (448 entries, 48-bit) = coef(*k0*) `|`
   coef(*k1*) << 24.
3. Entries `0x1cc`…`0x1cf` = 0.

(phyrev 3 writes 64 32-bit entries of table `0x1e` instead; todo.)

Observed on channel 1: entries 12…`0x1cb` = words (`0xd602`, `0xc47e`,
`0x78d1`).

## Verified on hardware

Stage 11 of the open driver (2026-12-10) on the MacBookPro11,1, channel 1,
init flag set: all checked registers of steps 3–5.6 read back exactly as in
the trace of the proprietary driver: `radio[0x8e0/0x723/0x645]`,
`PHY[0x140/0x339/0x550/0x558]`, `PHY[0x2e4/0x2d1/0x2d2]`,
`radio[0x01a/0x54b/0x54c]`, `PHY[0x181/0x194/0x6ef]`,
`PHY[0x19a/0x1603/0x371/0x324/0x0ec]`, table 7 `0x06b`, `0x3cd`. Filter
entries (table 7 `0x142`/`0x362`, `0x441`) differ only by the RC
calibration result (165 on this run, 164 in the trace), as expected.
Table 7 entries `0x440`, `0x442`, `0x444` read back as 0 after being
written; the proprietary driver also reads 0 there, so they are probably
write-only.

Second run (2026-12-10, whole sequence through step 6): the checked values
of steps 5.8–5.17 match the trace as well: `PHY[0x6f9/0x8f9/0xaf9/0x16c]`,
gain tables `0x44`, `0x64`, `0x0b`, `PHY[0x6dc/0x8dd/0x6df/0x6e1/0x6e5/0x6ee]`,
table 7 `0xfa`, radio `0x245`/`0x22c`, `PHY[0x304/0x324/0x299]`, table 7
`0x100/0x103/0x106`, table `0x0c` `0x73`, `PHY[0x070]` = `0xe100`,
`PHY[0x641]` = `0x7f18`; the radio calibration poll completes on the first
poll on all cores.

## RX gain stages (step 5.8)

Board values per core *c* (SROM; 2.4 GHz):

- *elna*[c] = 2 × rxgains2gelnagaina*c* + 6, only if the board has an
  external 2.4 GHz LNA (*boardflags* bit 12, [srom.md](srom.md)), else 0;
- *triso*[c] = 2 × rxgains2gtrisoa*c* + 8;
- *byp*[c] = rxgains2gtrelnabypa*c* if the board has the external LNA,
  else 0.

On 5 GHz there are three sets, each (*elna*, *triso*, *byp*) per core,
with *x5* = external 5 GHz LNA (*boardflags* bit 28):

- **low** from rxgains5g…*c*: as on 2.4 GHz with *x5*.
- **mid** from rxgains5gm…*c*: let *e*, *t*, *b* be the raw fields, with
  *e* = *b* = 0 if not *x5*. If (*e*, *t*, *b*) = (0, 0, 0) or (7, 15, 1)
  (unprogrammed), mid = low. Otherwise *elna* = 2*e* + 6, *triso* =
  2*t* + 8, *byp* = *b*.
- **high** from rxgains5gh…*c*: likewise, falling back to mid.

Channels below 100 use the low set, channels 100 and up the high set (the
mid set is not used by these steps).

MacBookPro11,1: *elna* = 14, 12, 14 and *triso* = 22, 20, 22 for cores 0,
1, 2 on 2.4 GHz; external 2.4 and 5 GHz LNAs present.

Per-core gain tables: core 0 uses tables `0x44` (gain) and `0x45` (index),
core 1 `0x64`/`0x65`, core 2 `0x84`/`0x85`. All entries are 8 bit.
Stage counts: 2 eLNA entries, 6 LNA1 entries, 7 LNA2 entries, 10 entries
at offset `0x20`.

1. Save *g8* = `PHY[0x19e]`, set bit 1. Save *h* = `PHY[0x16c]`, set its
   bit 6.
2. **LNA1** (desense 0): gain list *G1* (2.4 GHz: `0xff`, `0x06`, `0x0c`,
   `0x12`, `0x19`; 5 GHz all bandwidths: `0xfe`, `0x04`, `0x0a`, `0x10`,
   `0x17`). Gain entries: *G1*[0], *G1*[0], *G1*[1], …, *G1*[4]; index
   entries: 1, 1, 2, 3, 4, 5. Write both lists (6 entries) at offset `0x08`
   of every core's gain and index table.
3. Table `0x0b`, 6 entries at offset `0x08` = `0x0b`, `0x0c`, `0x0e`,
   `0x20`, `0x24`, `0x28`.
4. **LNA2**: *n* = 4 on 2.4 GHz if the board has an external 2.4 GHz LNA
   and *elna*[0] ≥ 10, 5 if it has one and *elna*[0] < 10, otherwise
   (5 GHz, no external LNA, or desense flag set) 6.
   Gain list *G2*: 2.4 GHz `0xf8`, `0xfc`, `0xff`, `0x02`, `0x05`, `0x09`
   (with a high-RSSI desense flag: `0xfa`, `0xfe`, `0x01`, `0x04`, `0x07`,
   `0x0b`); 5 GHz `0xf8`, `0xfb`, `0xfe`, `0x02`, `0x05`, `0x09`. For
   *i* = 0…6: gain = *G2*[0] for *i* = 0, *G2*[*i* − 1] for 1 ≤ *i* ≤ *n*,
   else *G2*[*n* − 1]; index = 1 for *i* = 0, *i* for *i* ≤ *n*, else *n*.
   Write both 7-entry lists at offset `0x10` of every core's tables.
5. Table `0x0b`, 7 entries at offset `0x10` = 0, 0, 0, 3, 3, 3, 3.
   (Desense replaces trailing entries of both `0x0b` lists by `0x7f`;
   todo.)
6. For each core *c*:
   1. If the board supports eLNA bypass: `PHY[0x73e]` (+ core offset)
      `&= 0xfb3f`.
   2. `PHY[0x6f9]` (+ core offset; phyrev 0 core 0 uses `0x289`) bits 8–14
      = *triso*[c] + 2, bits 0–6 = 2 (phyrev < 2 or 3).
   3. Gain table of the core, offset 0: two entries *elna*[c], *elna*[c].
   4. If band or bandwidth changed (or init): on 2.4 GHz `PHY[B|0x73b]` =
      `0x0018` (desense flag set: `0x001c`), on 5 GHz `0x002c`;
      `PHY[B|0x726]` = `0x000c`; gain table offset `0x20`: 10 × 3, index
      table offset `0x20`: 10 × 2 (2.4 GHz; 5 GHz: 10 × `0x10` and 10 × 5,
      or 10 × 7 and 10 × 2 with an external 5 GHz LNA).
7. `PHY[0x16c]` = *h*; restore bit 1 of `PHY[0x19e]` from *g8*.

Observed: `PHY[0x6f9]` `0x1b02` → `0x1802` (cores 0, 2), `PHY[0x8f9]` →
`0x1602`; `PHY[0x16c]` reads 0 before and is written back as 0 at the end
(bit 6 only set during the step).

## Clip detectors (step 5.9)

Uses the RX gain stages of step 5.8. Per core, the six stages are, with
their entry counts and table offsets in the core's gain table (gain *g*,
signed 8 bit) and index table (index *x*):

| *s* | stage | entries | offset |
|---|---|---|---|
| 0 | eLNA | 2 | `0x00` |
| 1 | LNA1 | 6 | `0x08` |
| 2 | LNA2 | 7 | `0x10` |
| 3 | TIA | 10 | `0x20` |
| 4 | BiQuad 0 | 8 | `0x60` |
| 5 | BiQuad 1 | 8 | `0x70` |

Stages 4 and 5 are not written by the channel set; read them back from the
tables (observed: gains 0, 3, 6, …, 21, indices 0…7). Stage 0 indices are
not used except entry 0 (read back; observed 0).

Stage limits *L* (dB): 2.4 GHz 43, 43, 43, 52, 52, 100; 5 GHz 47, 47, 47,
52, 52, 100.

**Gain split** split(*c*, *t*, *e*) — distribute target gain *t* over the
stages of core *c*; *e* = "count the external LNA" flag. *o* = *triso*[c]
if *e*, else 0. Work with a 16-bit unsigned remaining gain *r* = *o* + *t*
and a running sum *a* = 0. For *s* = 0…5:

1. *rest* = Σ *g*[*j*][0] for *j* = *s* + 1…5 (8-bit signed).
2. Search *i* downward from the stage's last entry: accept the first *i*
   with *x*[*s*][*i*] = *x*[*s*][0], or with *g*[*s*][*i*] ≤ (*r* − *rest*,
   as signed 8 bit) and *a* + *g*[*s*][*i*] ≤ *L*[*s*] + *o*.
3. Result index *n*[*s*] = *x*[*s*][*i*]; *a* += *g*[*s*][*i*];
   *r* −= *g*[*s*][*i*].
4. After stage 3: if *r* mod 3 = 2, *r* += 1; then *r* = min(*r*, 30).

Returns the indices *n*[0…5] and the achieved gain *a* − *o* (signed 8 bit).

**Gain words** for indices *n* and flag *e*:

- *A* = *n*[3] << 7 | *n*[2] << 4 | *n*[1] << 1;
- *B* = *n*[5] << 8 | *n*[4] << 4 | (*e* ? `0x8` : `0x4`);
- *P* = *n*[5] << 13 | *n*[4] << 10 | *n*[3] << 6 | *n*[2] << 3 | *n*[1].

Procedure, with `PHY[0x19e]` bit 1 set (restored afterwards). Flags:
*x* = board has an external LNA for the band (2.4 GHz: *boardflags*
bit 12; 5 GHz: bit 28); *h* = high-RSSI desense flag of step 5.8 (0 here);
*e1* = *x* and *h*; *e2* = *x*; *t3* = 15; *t4* = 15 if *x*, else 25.

For every enabled RX core *c* (core offset +0x200·c):

1. split(*c*, `0x45`, *e1*): `PHY[0x6dc]` = *A*, `PHY[0x6dd]` = *B*,
   table 7 entry `0xf9` + *c* (16 bit) = *P*. This is the initial gain.
2. *a1* = split(*c*, `0x30`, *e1*) → `PHY[0x6de]` = *A*, `PHY[0x6df]` = *B*.
3. *a2* = split(*c*, `0x23`, *e2*) → `PHY[0x6e0]`/`[0x6e1]`.
4. split(*c*, *t4*, *e2*) → `PHY[0x6e4]`/`[0x6e5]`.
5. *a3* = split(*c*, *t3*, 1) → `PHY[0x6e2]`/`[0x6e3]`.
6. Let *G0* = *g*[0][`PHY[0x6dc]` bit 0] (eLNA gain at the initial gain)
   and floor(*p*, *e*) = −66 (20 MHz), −63 (40 MHz), −60 (80 MHz), plus,
   if *e*, *triso*[c] − *G0* × *byp*[c] (*byp* from the band's set above;
   MacBookPro11,1 2.4 GHz: 1 on all cores).
   thr(*p*, *e*) = max(floor(*e*), −(*k* + *p*)) with *k* = 25, 22, 19 for
   20, 40, 80 MHz.
7. *m1* = min((*e1* ? *triso*[c] : 0) − 16 − *G0*, 23 − *a1*);
   *m2* = min((*e2* ? *triso*[c] : 0) − 16 − *G0*, 23 − *a2*).
8. 20 MHz: *lo* = ⌊(*m1* + thr(*a2*, *e2*)) / 2⌋,
   *hi* = ⌊(*m2* + thr(*a3*, 1)) / 2⌋. 40/80 MHz:
   *lo* = −⌊(−39 *m1* − 26 thr(*a2*, *e2*)) / 64⌋, likewise *hi* with
   *m2* and thr(*a3*, 1). (Some boards use the weighted form on 20 MHz too;
   not this one.)
9. **Low clip detector** from *lo*: *v* = 10 × (*lo* + *G0* +
   *g*[1][*n*1] + *g*[2][*n*2] + *g*[3][*n*3] + *g*[4][*n*4]), with
   *n*1…*n*4 from step 1 (minus 10 × *triso*[c] if *h*). Thresholds
   *T* = −40, −5, 20, 40, 55, 80, 100, 116. Level *j* = 0 if *v* < *T*[0];
   7 if *v* > *T*[7]; else the nearest of the two thresholds around *v*
   (ties go up). `PHY[0x6ee]` bits 0–1 = 0, 0, 1, 1, 1, 1, 2, 2 for
   *j* = 0…7; radio `0x045` (core *c*): level 0, 1 bit 7 = (1, 0)[*j*];
   levels 2–5 bits 8–9 = (1, 2, 0, 3)[*j* − 2]; levels 6, 7 bit 6 =
   (1, 0)[*j* − 6]. (If *v* > *T*[7] + 20 and *n*4 > 0 and *n*5 < 7, the
   gain moves one step from BiQuad 0 to BiQuad 1 in `PHY[0x6dd]`.)
10. **High clip detector** from *hi*: *w* = 10 × (*hi* + *g*[0][0] −
    (*g*[1][5] − *g*[1][*n*1])) (minus 10 × *triso*[c] if *h*). Base list
    *U* = 0, 19, 35, 49, 60, 70, 80, 88, 95, 102, 109, 115; ranges
    R0 = *U* − 340, R1 = *U* − 280, R2 = *V* − 220 with *V* = 0, 19, 35,
    49, 60, 70, 80, 92, 105, 120, 130, 140 (2.4 GHz) or 0, 19, 35, 49, 60,
    70, 80, 96, 113, 130, 155, 180 (5 GHz). If *w* ≤ R0[0]: range 0,
    level 0. If *w* ≥ R2[11]: range 2, level 11. Else range 2 if
    *w* > R1[11], 0 if *w* < R1[0], else 1; level = nearest threshold in
    that range as above. `PHY[0x6ee]` bits 2–3 = range; radio `0x02c`
    (5 GHz: `0x033`) bits 4–7 = level + 4.

Observed on channel 1 (cores 0/1/2): `PHY[0x6dc]` `0x014a`, `PHY[0x6dd]`
`0x0624`/`0x0634`/`0x0624`, table 7 `0xc8a5`/`0xcca5`/`0xc8a5`,
`PHY[0x6df]` `0x0014`/`0x0024`/`0x0014`, `PHY[0x6e1]` `0x0048`,
`PHY[0x6e2…0x6e5]` `0x011a`, `0x0018`, `0x011a`, `0x0018`; `PHY[0x6ee]`
`0x0009`; radio `0x045` `0x70bf`/`0x73bf`/`0x70bf`, radio `0x02c`
`0x60c1`/`0x60a1`/`0x60c1`.

## Desense defaults (step 5.10)

Without desense (the normal case; MAC suspended, `PHY[0x19e]` bit 1 set
and restored):

1. `PHY[0x324]`, `[0x330]`, `[0x321]`, `[0x32d]`, `[0x32a]`, `[0x336]`,
   `[0x327]`, `[0x333]` bits 8–15 = `0x36`.
2. `PHY[0x304]`, `[0x307]`, `[0x30a]`, `[0x30d]` = `0x4e51` (with
   desense: `0x5f62`).
3. 2.4 GHz only: `PHY[0x299]` = `0x4477`, `PHY[0x3c1]` = `0x0010`.

## Radio calibration poll (step 5.11)

Purpose unknown; Broadcom runs it after every bandwidth change.

1. Radio `0x8ea` bit 7 = 1.
2. For each core *c* (core offset +0x200·c for PHY, radio core *c*):
   1. Save `PHY[0x739]`, `PHY[0x73a]`, `PHY[0x725]`.
   2. `PHY[0x739]` bit 7 = 1; `PHY[0x725]` bit 2 = 1.
   3. Radio `0x121` bit 12 = 0; wait 100 µs; bit 12 = 1.
   4. *r* = radio `0x122`; radio `0x122` = *r* `| 0x000f`.
   5. Up to 10 times: wait 10 µs, stop when radio `0x144` bits 0 and 1
      are both set.
   6. Radio `0x122` = *r* `& 0xfff0`; restore `PHY[0x725]`, `PHY[0x739]`,
      `PHY[0x73a]`.
3. Radio `0x8ea` bit 7 = 0.
4. Radio revision < 4 only (not the MacBookPro11,1, rev 4): radio
   `0x8ea` bit 7 = 1; per core set radio `0x15f` bits 4 and 5, then copy
   the inverted values of radio `0x136…0x143` to `0x128…0x135` (same
   order); radio `0x8ea` bit 7 = 0.

Observed: radio `0x121` `0x2000` → `0x3000`, radio `0x122` `0x5830` (bits
4–11 are hardware state, never written by wl: `0x5030` on a later channel,
`0x5800` with our driver), radio
`0x144` reads `0x0003` on the first poll.

## TX gain by index (step 5.12)

Each core keeps a current TX gain index *i*[c] (wl's value on the first
channel set: 64). With `PHY[0x19e]` bit 1 set (restored afterwards), for
each core *c*:

1. Read entry *i*[c] of table `0x20` (48 bit, words *w0*, *w1*, *w2*;
   written in step 5.3).
2. Table 7 (16 bit): entry `0x100` + *c* = (*w1* & `0xff`) << 8 | *w0* >> 8;
   entry `0x103` + *c* = (*w2* & `0xff`) << 8 | *w1* >> 8; entry `0x106` +
   *c* = *w2* >> 8.
3. Table `0x0c` (16 bit): entries `0x63` + 4*c* and `0x73` + 4*c* =
   *w0* & `0xff` (baseband multiplier).

Observed on channel 1, index 64: words (`0x003f`, `0xcfff`, `0xa707`) →
table 7 `0xff00`, `0x07cf`, `0x00a7`; table `0x0c` `0x003f`.

## Interference mitigation

A software setting of the driver, not a board value. wl enables it right
after the first channel set (channel 1, 2.4 GHz) and keeps it for both
bands:

1. Hardware ACI detector setup with *enable* = 1 and *board* = 1.
2. w2nb setup (band settings step 8) with *w2nb* = 1.

From then on the band settings use *aci* = *w2nb* = 1. Observed: `PHY[0x728]`
`0x0080` → `0x0880` per core, `PHY[0x729]` = `0x1000`, radio `0x033` =
`0x4060` (2.4 GHz); after the band change to 5 GHz, `0x0880`, `0x1000`,
`0x4161`.

## Frequency ranges

Several steps index per-range board values. Range 0 is 2.4 GHz (channel
< 15). On 5 GHz, with *f* = 5000 + 5 × channel (MHz) and *v* = SROM
*subband5gver* (4 if absent):

| *v* | range 1 | range 2 | range 3 | range 4 |
|---|---|---|---|---|
| 4 | 5170 ≤ *f* < 5250 | 5250 ≤ *f* < 5500 | 5500 ≤ *f* ≤ 5744 | otherwise |
| 0 | 5170 ≤ *f* < 5500 | 5500 ≤ *f* ≤ 5744 | otherwise | — |
| 1 | 5170 ≤ *f* < 5250 | 5250 ≤ *f* ≤ 5744 | otherwise | — |
| other | 4900 ≤ *f* < 5100 | 5100 ≤ *f* ≤ 5499 | otherwise | — |

Range *r* selects rpcal2g (0) or rpcal5gb(*r* − 1) for the reciprocity
coefficients and column *r* of the TSSI bias table.

Observed on channel 36 (range 1): reciprocity entries (`0x27ce`, `0xc970`,
`0x7929`), i.e. rpcal5gb0 = `0x1244`; TSSI bias table 7 `0x3cd`/`0x3dd`/
`0x3ed` = `0x02d3`/`0x05d0`/`0x02d3` (pdgain5g 16, column 1).

## MAC band init

### Host flags

The microcode reads five 16-bit option words, the *host flags*, at shared
memory bytes `0x5e`, `0x60`, `0x62`, `0x78`, `0xd4` (words 0–4). The driver
keeps one set per band. A change names the bands it applies to (2.4 GHz,
5 GHz, both, or the current band): it updates the named sets, and when the
current band's word changes while the MAC is up, writes that word to shared
memory at once. "Both" always includes the current band.

Initial sets (written at bring-up phase 8d for 2.4 GHz):

| Word | Byte | 2.4 GHz | 5 GHz |
|---|---|---|---|
| 0 | `0x5e` | `0x0110` | `0x0100` |
| 1 | `0x60` | `0x0000` | `0x0000` |
| 2 | `0x62` | `0x1140` | `0x0040` |
| 3 | `0x78` | `0x0000` | `0x0000` |
| 4 | `0xd4` | `0x0081` | `0x0080` |

The bits only 2.4 GHz has (word 0 `0x0010`, word 2 `0x1000` and `0x0100`,
word 4 `0x0001`) belong to Bluetooth coexistence, which is enabled on this
board and only applies to 2.4 GHz. Word 4 bit 3 (`0x0008`) is set by the
band init below.

wl sets further bits in both bands at runtime, all for features this driver
does not have yet (word 1 `0x0010` and `0x0400` during scans, word 3
`0x0020` and `0x0040`, word 4 `0x8000` for probe-request reporting); before
its band change 13 → 36 the 2.4 GHz set was `0x0110`/`0x0410`/`0x1140`/
`0x0060`/`0x8081` and the 5 GHz set `0x0100`/`0x0410`/`0x0040`/`0x0060`/
`0x8080`.

### Band init sequence

On a band change, before the PHY channel set and with the MAC suspended:

1. D11 wrapper I/O control bit 13 (`0x2000`, the PHY's "G mode") = 1 for
   2.4 GHz, 0 for 5 GHz.
2. Write the new band's five host-flag words (words 0–4 in order).
3. Write the band-specific initial values (`bsinitvals42.bin`) again, as
   in bring-up phase 8d. They are the same for both bands.

Then, on a band change and also once at init after the first channel set
(where steps 1–3 were done by bring-up):

4. Contention window: scratch word 3 = 15 (minimum), scratch word 4 = 1023
   (maximum).
5. Slot time: 5 GHz always short: `0x684` = `0x0207`, shared memory byte
   `0x10` = 9. 2.4 GHz uses the BSS's slot setting, long until known:
   `0x684` = `0x0212`, byte `0x10` = 20 (the bsinitvals value).
6. Shared memory byte `0x52` = PHY type (`0x3e0` bits 8–11, 11 here),
   byte `0x50` = PHY revision (`0x3e0` bits 0–7, 1 here).
7. With Bluetooth coexistence enabled: shared memory byte `0x22` bits 6–9
   = 1, or 2 if boardflags2 bit 23 is set (read-modify-write; this board:
   `0x0040`). wl also re-writes the PHY-control word of the eight OFDM
   rate-table entries here, which leaves them unchanged for this PHY type.
8. Shared memory byte `0x94` = `0x0200` (PHY-type constant).
9. Host flags, both bands: word 4 bit 3 = 1 on 5 GHz, 0 on 2.4 GHz.
10. Shared memory byte `0x64` = `0x0480`.

The new chanspec then goes to shared memory byte `0xa0`, followed by the
PHY channel set. At init, wl's order is: bring-up, first channel set,
interference mitigation, then steps 4–10.

Verified on hardware (2026-12-11; band change channel 2 → 36, 20 MHz,
compared write by write with wl's change channel 13 → 36 from the G-mode
bit on): 2402 of 2483 writes equal. Back to 2.4 GHz (channel 36 → 1,
compared with wl's change channel 40 → 1): 2384 of 2465 writes equal, with
the same kinds of differences; wl writes host-flag word 4 first with bit 3
still set (`0x8089`), then clears it in step 9, as described above. The rest: the host-flag bits wl sets at
runtime (see above); wl's interrupt-mask save/restore and HT-clock request
around the sequence (the driver keeps the HT clock forced from bring-up);
the unchanged OFDM rate-table rewrites of step 7; repeated or byte-wise
writes of the same values; and `PHY[0x070]` / the TX power indices at
`0x644`, which are wl's runtime power-control state.

## Channel change at runtime

Compared in the trace: the first channel set (channel 1, init flag) and the
change to channel 2 that follows (same band and bandwidth, no init flag).
The channel-2 sequence is the channel-1 sequence minus the parts this
document makes conditional (init-only settings, analog filters, band and
bandwidth settings, eLNA bypass parameters, the `PHY[0x728]` pulse, the
gain tables at offset `0x20` and `PHY[0x73b]`/`[0x726]` of step 5.8, the
radio calibration poll); everything else differs only in values.

MAC side, before the channel set:

1. Force the HT clock: D11 clock control (`0x1e0`) bit 1 = 1 (wl releases
   it again after its periodic calibrations; a driver that keeps it set from
   bring-up does nothing here).
2. Shared memory byte `0x0a0` = the new chanspec (the same word that
   bring-up phase 9a sets to `0x1001`).

With hardware TX power control running (the normal case after the first
channel set; `PHY[0x070]` bits 13–15 all set), step 5.13 saves the current
per-core indices (observed `0x14`, `0x14`, `0x14` from `PHY[0x640]`,
`[0x840]`, `[0xa40]`) and step 5.15 writes them back to `PHY[0x644]` etc.

Verified on hardware (stage 12, 2026-12-10): after channel 1 → channel 2
all 45 logged values equal wl's state after its channel-2 set, except
values that wl changes between the two channel sets and the open driver
does not do yet: `PHY[0x070]` bit 10 (TX power control setup) and radio
`0x22c` bit 8 of core 1 (calibration), plus the known RC calibration and
radio `0x122` differences.

## Open points

- Board values come from the SPROM ([srom.md](srom.md)); only the
  MacBookPro11,1 variant (femctrl 2, sub 1, external PAs and LNAs) is
  specified.
- 5 GHz: only channel 36 (range 1, 20 MHz) compared with the trace;
  reception works on channels 44 and 104 ([rx.md](rx.md)).
- MAC bandwidth programming on a bandwidth change.
- Reset CCA variant for phyrev 2, 5, 6.
