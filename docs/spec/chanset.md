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
   unless the init flag is set, program the MAC bandwidth (MAC side: todo).
   Then wait 2 µs.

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
2. With the init flag: **init-only PHY settings** (section below), then
   **analog filters and channel tables** (todo, step 5b).
3. If band changed: **band-dependent settings** (todo).
4. If bandwidth changed: **bandwidth-dependent settings** (todo).
5. Channel-dependent PHY setup from the tuning record (todo).
6. Further steps (todo, in this order): channel smoothing, RX/TX filter and
   spur setup, reset CCA and a band-specific fix, TX power per core,
   TSSI visibility threshold (written to `PHY[B|0x641]`, observed `0x7f18`
   on channel 1), RX core state, RX gain error.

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
| *board* | 1 if the board flags for ACI mitigation are set (1) |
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

## Open points

- Steps 5.2b–5.6 (analog filters, band and bandwidth settings, channel PHY
  setup, TX power, RX gain error).
- MAC bandwidth programming on a bandwidth change.
- Reset CCA variant for phyrev 2, 5, 6.
