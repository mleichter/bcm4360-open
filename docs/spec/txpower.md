# TX power control (AC-PHY)

Status: draft, from the proprietary driver's PHY code and the mmiotrace;
the estimated-power tables reproduce the trace exactly and the loop holds
its target on hardware (see "Verification").

The PHY regulates the output power per core in a closed loop: after each
transmission it reads the TSSI power detector, converts the reading into
an estimated output power with a per-core table, and moves the core's TX
gain index (in the TX gain table, [chanset.md](chanset.md) "TX gain by
index") so that the estimate approaches the core's target. Powers are in
units of 0.25 dBm (qdBm).

## Registers

Core *c* register offsets add `0x200` × *c* (`0x64x`, `0x84x`, `0xa4x`).

| Register | Bits | Meaning |
|---|---|---|
| `PHY[0x070]` | 13–15 | power control mode: 0 = off (fixed gain), 7 = hardware control (chanset.md steps 5.13/5.15) |
| `PHY[0x070]` | 10 | set by the setup below (wl: always) |
| `PHY[0x070]` | 11 | cleared by the setup |
| `PHY[0x071]` | 0–7 | detector setting, by the band's *pdgain*: < 4 → `0x96`, 4 → `0xdc`, ≥ 5 → `0xc8` |
| `PHY[0x071]` | 8–10 | 4 |
| `PHY[0x072]` | 0, 14 | set by the setup |
| `PHY[0x640]`+ | 8–14 | current gain index of the core (read-only) |
| `PHY[0x642]`+ | 0–7, 8 | estimated output power of the last transmission (signed qdBm), valid if bit 8 is set |
| `PHY[0x644]`+ | 0–6 | base (starting) gain index |
| `PHY[0x645]`+ | 0–9 | idle TSSI of the core ([phy-init.md](phy-init.md) step 7) |
| `PHY[0x646]`+ | 0–7 | target power of the core (qdBm) |

## Setup (after every channel set)

wl runs this after the channel set ([chanset.md](chanset.md) steps 5.13 to
5.15 included), then switches hardware control on. With *pa*[*c*] the PA
parameters (*w0*, *w1*, *w2*) of core *c* for the channel's frequency
range *r* ([chanset.md](chanset.md) "Frequency ranges"): range 0 =
pa2ga*c*, range *r* ≥ 1 = words 3(*r* − 1) … 3(*r* − 1) + 2 of pa5ga*c*
([srom.md](srom.md)). If *w0* of a core is 0, wl uses the defaults
(−183, 4825, −615), (−172, 4626, −631), (−173, 4535, −576) for cores 0,
1, 2.

1. Save `PHY[0x19e]`; set its bit 1.
2. `PHY[0x072]` bit 0 = 1.
3. `PHY[0x070]` bit 15 = 0; bit 8 = 1.
4. `PHY[0x072]` bit 14 = 1.
5. Base index: `PHY[0x644]`+ bits 0–6 = 20 for every core (wl uses 50 on
   other radio variants; 20 observed here).
6. `PHY[0x071]` bits 0–7 by *pdgain* (table above), bits 8–10 = 4.
7. `PHY[0x070]` bit 11 = 0, bit 10 = 1.
8. Targets: `PHY[0x646]`+ bits 0–7 = the core's target (section "Target").
9. Estimated-power tables: table `0x40` (core 0), `0x60` (core 1),
   `0x80` (core 2), 128 entries of 16 bit, entry *n* (the TSSI reading) =
   *e*(*n*) & `0xff` with, in C integer arithmetic (division truncating
   towards 0),

   ```
   den = 32768 + w0 * n
   num = 512 * w1 + 32 * w2 * n
   e   = (den / 2 + num) / den,  clamped to -8 … 127
   ```

10. Table `0x21`, 24 entries of 32 bit: per-core detector offsets packed as
    one signed byte per core (byte *c* = core *c*). 2.4 GHz: all 0, except
    entry 5 when *pdoffset2g40mvalid* is not 1: byte *c* = the 4-bit
    signed field *pdoffset2g40ma*c*. 5 GHz: entries 1, 5 and 6 from
    *pdoffset40ma*c*, entry 10 from *pdoffset80ma*c*, all others 0; the
    4-bit signed field of range *r* is bits 4(*r* − 1) … 4(*r* − 1) + 3 of
    the word. (These entries serve 40/80 MHz transmissions.)
11. Restore `PHY[0x19e]` bit 1.

Then enable hardware control: `PHY[0x070]` bits 13–15 = 7; for each core
whose index was saved when control was last switched off (chanset step
5.13), `PHY[0x644]`+ bits 0–6 = that index.

## Start index (open driver)

wl restores the indices saved at chanset step 5.13 also after a band
change, so the loop starts on the new band from the old band's index
(observed on hardware: from index 21 on channel 1 to 34 after 20 frames
on channel 44, still about 4 dB above target). The open driver keeps the
last index per band and core: after a band change it starts from the new
band's last index, or from 64 if the band was not used yet.

## Target

wl computes per core the highest power any rate may use on the channel:
the minimum of the regulatory limit (its own country tables) and the
SPROM limits (*maxp2ga*c* / *maxp5ga*c* for the range, minus per-rate
offsets), minus antenna gain; the per-rate differences to that maximum
are applied per frame through PHY TX control 1 ([tx.md](tx.md)). The
target written in step 8 is that maximum, at least 4 qdBm.

Observed in the trace (wl, country tables of the test system):
`0x30` (12 dBm) on 2.4 GHz channels, `0x19` (6.25 dBm) on 5 GHz.

The antenna gain wl subtracts is the band's largest per-core gain from
the SPROM ([srom.md](srom.md) "Antenna gain").

The open driver has no country tables. It uses per core the minimum of
the SPROM maximum for the band and range, the regulatory limit known to
the kernel for the channel (EIRP) reduced by the band's antenna gain and
by 10·log10 of the number of transmit cores, and a configurable cap; the per-rate offsets are not
applied yet (all frames use control-1 offset 0).

## Readback

After transmissions: `PHY[0x640]`+ bit 15 set → bits 8–14 hold the
current gain index; `PHY[0x642]`+ bit 8 set → bits 0–7 hold the estimated
output power of the core in qdBm (signed).

A channel set clears both valid bits; they are set again by the next
transmission. Read after a channel set without transmissions (for
example when the interface goes down, which follows a channel change),
the readback is invalid. Observed in a station session on channel 44
after 699 frames: index 41/25/39, estimated 47/48/48 qdBm.

## Verification

Estimated-power tables of wl's first channel set (channel 1): the formula reproduces all 128 entries of each table with
exactly one parameter set per core: (−202, 6001, −748), (−211, 5587,
−704), (−200, 5940, −741). Table `0x21` is 0 on 2.4 GHz; on 5 GHz
entries 1, 5, 6 and 10 hold per-core values such as `0x00030203`.

The MacBookPro11,1 SPROM holds exactly these pa2ga values. On hardware
(2026-12-11, `tx=1 txpc=1`, core 0, target 48 qdBm, 20 probe requests):
channel 1: index 21, estimated power 48 qdBm (= target), two access
points answered (best with a fixed index: one, at index 24); channel 44
right after channel 1: index 34, estimated 65 qdBm, still converging from
channel 1's index (see "Start index"). With the per-band start index and 60 probe
requests per channel: channel 1 index 21, estimated 48 qdBm; channel 44
(started at 64) index 43, estimated 48 qdBm, two access points answered
on each channel. Cores 1 and 2 also read back estimates near 48 qdBm
although only core 0 was selected in PHY TX control 0 (not explained). With the
measured idle TSSI ([phy-init.md](phy-init.md) step 7) instead of the
reset value: channel 1 index 19 (was 21), channel 44 index 41 (was 43),
both at the 48 qdBm target.

## Open points

- Per-rate power offsets (SPROM *…po* fields) and PHY TX control 1.
- Antenna gain.
