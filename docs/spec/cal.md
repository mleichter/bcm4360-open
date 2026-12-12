# Calibration (AC-PHY, phyrev 1)

Status: draft. TX IQ/LO: command sequence, `PHY[0x381]`/`0x382`/`0x383`
values, operational slot writes and LO compensation tables checked
against an mmiotrace of the proprietary driver (one calibration at
40 MHz on 5 GHz). RX IQ: gain search, estimator settings and the
resulting coefficients checked against the same trace. **Not yet run on
hardware by the open driver.**
Covers the TX IQ imbalance and LO leakage calibration and the RX IQ
calibration for phyrev 1 with radio 2069 major revision 0, radio
revision 4 (the MacBookPro11,1); other revisions take other branches,
which are only mentioned here.

## Calibration sequence (single-phase)

The trace shows the proprietary driver running this once, while joining
a network. When else it calibrates (channel change, periodically,
temperature) is not specified yet.

1. **Prepare**: `shm[0x0b8]` (16 bit) = 29000 (expected duration in µs);
   suspend the MAC ([bring-up.md](bring-up.md)); keep the microcode
   awake (MAC control bit `0x04000000`, [rx.md](rx.md); the open driver
   keeps it set anyway); switch TX power control off (`PHY[0x070]` bits
   13–15 = 0, saving each core's current power index as in
   [chanset.md](chanset.md) step 5.13). Remember whether TX power
   control was on.
2. **Core state**: set the RX and TX core masks to the board's full masks
   (7 on the MacBookPro11,1) with "Set core state" below, remembering the
   previous masks.
3. *refine* (see TX IQ/LO) = 1 only if the caller asks for it, a previous
   calibration is valid and it was made on the current chanspec;
   otherwise 0.
4. Remember the current chanspec as the calibration chanspec.
5. If an idle TSSI measurement is pending (the first calibration after a
   channel change), run it ([phy-init.md](phy-init.md) step 7).
6. Choose the calibration TX gain ("Calibration TX gain").
7. TX IQ/LO calibration, IQ/LO pass; then the IQ-only pass.
8. RX IQ calibration.
9. Table `0x0c` entry `0x5f` = `0xacdc` (marker: calibration done).
   Clear the idle TSSI pending flag.
10. Optional: keep a copy of the results per chanspec (operational slots
    O0/O1, radio registers `0x002`–`0x005` of each core, `PHY[0x6a0]`
    and `PHY[0x6a1]`) to restore them after a scan instead of
    recalibrating.
11. **Finish**: if TX power control was on, switch it on again
    ([txpower.md](txpower.md): `PHY[0x070]` bits 13–15 = 7 and the
    saved indices); enable the MAC; restore the core masks with "Set
    core state".

Observed: SHM write, MAC control `0x44020403` → `0x44020402`,
`PHY[0x070]` = `0x0500`, `PHY[0x401]` = `0x7777`, idle TSSI, … , table
`0x0c` entry `0x5f` = `0xacdc`, `PHY[0x070]` = `0xe500`, MAC control
`0x44020403`.

### Set core state

With RX mask *r* and TX mask *t*, only when the hardware is up: suspend
the MAC; save `PHY[0x401]` and `PHY[0x400]`; `PHY[0x160]` bits 0–2 =
*r*; `PHY[0x401]` bits 4–6 = *r*, bits 12–14 = 7, bits 0–2 = 0; set bit
0 of `PHY[0x400]`; force RF sequence 0, then 1 (see "Force RF
sequence"); `PHY[0x401]` bits 0–2 = *t*, bits 12–14 = the saved value;
restore `PHY[0x400]`; enable the MAC. (Observed with *r* = *t* = 7:
`PHY[0x160]` = `0x007f`, `PHY[0x401]` = `0x7777`, `0x7777`, `0x7770`,
then `0x7777`.)

Notation: *c* = RF core (0–2). "+ core offset" means `0x200` × *c*, for
PHY registers and radio registers alike. *bw* = 0 for 20 MHz, 1 for 40 MHz,
2 for 80 MHz (chanspec bits 11–13 = 2, 3, 4). Every PHY table access in
this file is done with bit 1 of `PHY[0x19e]` set; the bit is restored
afterwards ([register-access.md](register-access.md#phy-tables)).

## Overview

The calibration plays a single tone on every core and lets a hardware
calibration engine loop the TX output back to measure and minimise IQ
imbalance and LO leakage. The engine is driven by command words written
to `PHY[0x380]`. Each command searches for one kind of coefficient on one
core. Software then copies each result into the "applied" coefficient
slots and, when all commands are done, into the operational slots that
normal transmission uses.

A full calibration runs the procedure in this file twice: first as an
**IQ/LO pass** (6 commands per core), then as an **IQ-only pass** (2
commands per core). RX IQ calibration follows both passes. The proprietary
driver can also split the IQ/LO pass into phases of two commands each,
spread over several calls (multi-phase calibration). This document
describes single-phase calibration only; the multi-phase differences are
listed at the end.

## Coefficient slots

All coefficients are 16-bit words in PHY table `0x0c`. Per core *c*:

| Slot | Words | Table `0x0c` entry | Use |
|---|---|---|---|
| A0 | 2 | `0x40` + 8*c* | applied IQ coefficients (two words) |
| A1 | 1 | `0x43` + 8*c* | applied LO coefficient 1 |
| A2 | 1 | `0x44` + 8*c* | applied LO coefficient 2 |
| A3 | 1 | `0x45` + 8*c* | applied LO coefficient 3 |
| E0 | 2 | `0x80` + 7*c* | engine result, IQ |
| E1 | 1 | `0x83` + 7*c* | engine result for A1 |
| E2 | 1 | `0x84` + 7*c* | engine result for A2 |
| E3 | 1 | `0x85` + 7*c* | engine result for A3 |
| O0 | 2 | `0x60` + 4*c* | operational IQ coefficients, copy 1 |
| O1 | 1 | `0x62` + 4*c* | operational LO coefficient, copy 1 |
| P0 | 2 | `0x70` + 4*c* | operational IQ coefficients, copy 2 |
| P1 | 1 | `0x72` + 4*c* | operational LO coefficient, copy 2 |

What "LO coefficient 1–3" mean physically (for example coarse and fine,
I and Q) is not known yet. The names A/E/O/P are this document's.

Software keeps three sets per core, plus a validity flag and the chanspec
the results belong to:

- **start values** S*c*: 5 words (A0 two words, A1, A2, A3);
- **results** R*c*: 5 words, same layout;
- **IQ-only results** Q*c*: 2 words.

## Calibration TX gain

Before the passes, a TX gain is chosen for each core:

1. Gain index *g*: 20 for core 0, 30 for cores 1 and 2. If the channel's
   frequency range ([chanset.md](chanset.md), "Frequency ranges") is 4,
   *g* = 20, 30, 20 for cores 0, 1, 2.
2. Read entry *g* of TX gain table `0x20` (48-bit entries, bytes *b0*…*b5*
   from least significant; [phy-tables.md](phy-tables.md)). The gain
   record of the core is five words:
   *r0* = *b1* | *b2* << 8, *r1* = *b3* | *b4* << 8, *r2* = *b5*,
   *r3* not used, *r4* = *b0* (baseband multiplier).
3. Mark the gain ladder of every core as not yet loaded (see "Gain
   ladders").

## Procedure (one pass)

Input: *mode* = IQ/LO pass or IQ-only pass; *refine* = 0 (search from
zero) or 1 (start from the previous results R). *refine* is 1 only when a
valid previous calibration exists.

### 1. Save and set up

1. Hold the PHY in carrier search ([chanset.md](chanset.md)).
2. Save `PHY[0x140]`. Set its bits 0–2 to `0b100` (classifier: only bit 2
   enabled).
3. **Radio**, for each core (radio registers + core offset): save
   `0x01a`, `0x01b`, `0x01c`, `0x01e`, `0x01f`, `0x024` and `0x170`. Then:
   - 5 GHz: `0x01a` bits 4–7 = `0xb`; set bit 2 of `0x01f`; set bit 8 of
     `0x170`, clear bit 14 of `0x170`; clear bit 2 of `0x01e`.
   - 2.4 GHz: `0x01a` bits 4–7 = 8; clear bit 2 of `0x01f`; clear bit 8
     of `0x170`, set bit 14 of `0x170`; set bit 2 of `0x01e`.
   - Both bands: `0x01a` bits 8–9 = 0.

   (With radio major revision 1, register `0x184` takes the place of
   `0x170`, and `0x024` bits 1–5 are cleared as well.)
4. Save `PHY[0x19e]` and `PHY[0x40f]` (both whole). Set bit 1 of
   `PHY[0x19e]`, remembering its old value of bit 1.
5. Clear bit 9 of `PHY[0x40f]`.
6. *u* = `0xd5eb` (20 MHz), `0x45ea` (40 MHz), `0x07f8` (80 MHz). In the
   unspecified 5310 MHz / 40 MHz special case of
   [chanset.md](chanset.md) step 5.6, *u* = `0x43e9`.
7. **RF control overrides**, for each core *c* (PHY registers + core
   offset):
   1. Save `0x73e`, then write it 0. Clear bits 4–7, set bits 12 and 10.
   2. Save `0x725`, `0x739`, `0x73a`, `0x721`, `0x729`, `0x720`, `0x728`,
      `0x724`, `0x736`, `0x723`, `0x735`, `0x737`, `0x738`, `0x727`,
      `0x73c`.
   3. In this order (read-modify-write each):

      | Register | Change |
      |---|---|
      | `0x720` | set bit 1 |
      | `0x728` | clear bit 1 |
      | `0x721` / `0x729` | set bit 6 / clear bit 6 |
      | `0x721` / `0x729` | set bit 7 / clear bit 7 |
      | `0x721` / `0x729` | set bit 5 / clear bit 5 |
      | `0x721` / `0x729` | set bit 13 / clear bits 13–15 |
      | `0x721` / `0x729` | set bit 11 / clear bit 11 |
      | `0x721` / `0x729` | set bit 10 / clear bit 10 |
      | `0x721` / `0x728` | set bit 14 / clear bits 11–13 |
      | `0x721` / `0x729` | set bit 12 / clear bit 12 |
      | `0x720` / `0x728` | set bit 5 / set bit 5 |
      | `0x720` / `0x728` | set bit 6 / set bit 6 |
      | `0x720` / `0x728` | set bit 4 / set bit 4 |
      | `0x721` / `0x729` | set bit 8 / set bit 8 |
      | `0x727` / `0x73c` | set bit 2 / set bit 4 |
      | `0x724` | write `0x03ff` |
      | `0x736` | write `0x0152` (IQ/LO pass) or `0x022a` (IQ-only pass) |
      | `0x73a` | bits 0–2 = *u* & 7 |
      | `0x725` | set bit 5 |
      | `0x739` | bits 1–6 = bits 1–6 of (*u* >> 2) |
      | `0x725` | set bit 1 |
      | `0x73a` | bit 3 = bit 9 of *u* |
      | `0x725` | set bit 6 |
      | `0x73a` | bit 4 = bit 10 of *u* |
      | `0x725` | set bit 7 |
      | `0x73a` | bits 5–6 = bits 11–12 of *u* |
      | `0x725` | set bit 8 |
      | `0x723` | set bits 3, 4 and 11 (three steps) |
      | `0x735` | bits 8–10 = *bw* + 3 |
      | `0x735` | bits 11–13 = *bw* + 3 |
      | `0x738` | bits 0–2 = *bw* + 3 |
      | `0x723` / `0x735` | set bit 0 / clear bit 0 |
      | `0x723` / `0x735` | set bit 5 / clear bit 14 |
      | `0x723` / `0x735` | set bit 1 / bits 1–4 = 4 |
      | `0x727` / `0x73c` | set bit 1 / bits 1–3 = 2 |
      | `0x727` / `0x73c` | set bit 0 / set bit 0 |

      (phyrev 2, 3, 5 and 6 differ in the `0x735`/`0x738` rows and add
      steps; not specified.)
8. Set bits 6, 7 and 8 of `PHY[0x19e]`.
9. Override pulse: the same pulse as step 7 of the idle TSSI measurement
   ([phy-init.md](phy-init.md)): for each core set bit 7 of `PHY[0x739]`,
   bit 7 of `PHY[0x73a]` and bits 2 and 9 of `PHY[0x725]`; wait 1 µs;
   restore the three registers of every core in reverse order; wait 1 µs.
10. Restore bit 1 of `PHY[0x19e]` to the value remembered in step 4.
11. **Calibration TX gain**, for each core: save table 7 entries
    `0x100` + *c*, `0x103` + *c*, `0x106` + *c* and table `0x0c` entry
    `0x63` + 4*c*; then write *r0*, *r1*, *r2* of the core's gain record
    to the three table 7 entries and *r4* to table `0x0c` entries
    `0x63` + 4*c* and `0x73` + 4*c*.
12. `PHY[0x382]` = `0x8a09`.

### 2. Start values

1. If *refine* = 0, S*c* = 0 (all five words) for every core; if
   *refine* = 1, S*c* = R*c*.
2. For each core write S*c* words 0–1 to A0. In the IQ/LO pass also write
   word 2 to A1, word 3 to A2, word 4 to A3.

### 3. Command list

Per core, in this order:

| Pass | *refine* = 0 | *refine* = 1 |
|---|---|---|
| IQ/LO | `0x434`, `0x334`, `0x084`, `0x267`, `0x056`, `0x234` | `0x423`, `0x334`, `0x073`, `0x267`, `0x045`, `0x234` |
| IQ-only | `0x084`, `0x056` | `0x073`, `0x045` |

The command's **type** is bits 8–11 (0, 2, 3 or 4). The meaning of the
low byte is not known.

### 4. Tone

1. Generate a tone of frequency *f* = 1000 kHz (20 MHz), 2000 kHz
   (40 MHz) or 4000 kHz (80 MHz) and amplitude *A* = 250 (see "Tone
   generation"). The calibration starts the playback through
   `PHY[0x382]` bit 15 and does not touch the playback gain words.
2. Wait 5 µs.
3. For each core: clear bit 8 of `PHY[0x73a]`, set bit 10 of `PHY[0x725]`
   (+ core offset).

If the tone cannot be generated, skip to step 7.

### 5. Commands

For each core *c* = 0, 1, 2 and, within a core, for each command *k* of
the list (*n* commands, index *i* = *c*·*n* + *k*):

1. If the gain ladder of core *c* has not been loaded during this
   calibration, load it with *p* = *r4* of the core's gain record (see
   "Gain ladders") and mark it loaded.
2. `PHY[0x381]` = `0x7976` (20 MHz), `0x7987` (40 MHz), `0x7998`
   (80 MHz).
3. Type 3: write 0 to A1. Type 4: write 0 to A1 and to A2.
4. For *s* in `0x3d`, `0x1e`, `0x0f`, `0x07`, `0x03`, `0x01`:
   1. `PHY[0x383]` = *s*.
   2. `PHY[0x380]` = command | `0x8000` | *c* << 12.
   3. Wait until bits 14–15 of `PHY[0x380]` are 0 (poll every 10 µs, at
      most 2000 times).
   4. If bit 2 of radio register `0x144` (+ core offset) is 0, leave the
      loop.
   5. Otherwise set and then clear bit 8 of `PHY[0x73a]` (+ core offset)
      and continue with the next *s*. After the last *s* the result is
      used anyway.
5. Copy the result:

   | Type | Read | Write to |
   |---|---|---|
   | 0 | E0 (2 words) | A0, and S*c* words 0–1 |
   | 2 | E1 | A1, and S*c* word 2 |
   | 3 | E2 | A2, and S*c* word 3 |
   | 4 | E3 | A3, and S*c* word 4 |

6. phyrev 1, IQ/LO pass: after the sixth command of a core (`0x234`),
   keep the word read in step 5 as *L*c* for the LO compensation table.

### 6. Store the results

- IQ/LO pass: for each core, R*c* = S*c*; O0 = P0 = S*c* words 0–1;
  O1 = P1 = S*c* word 2. (S*c* words 3 and 4 go only into R*c*.)
- IQ-only pass: for each core, Q*c* = S*c* words 0–1.

Then mark the calibration valid and remember the current chanspec.
Stop playback ([phy-init.md](phy-init.md), step 9, including the restore
of the playback gain words saved by the tone generation) and write
`PHY[0x382]` = 0.

### 7. Restore

1. phyrev 1: fill the LO compensation tables with *L*0…*L*2 (see "LO
   compensation table"). The proprietary driver does this even when the
   pass did not produce new values; then *L* are 0.
2. Restore the table 7 and table `0x0c` entries saved in step 1.11; the
   saved `0x63` + 4*c* value goes to both `0x63` + 4*c* and
   `0x73` + 4*c*.
3. Restore the RF control overrides of every core: `0x73e`, `0x721`,
   `0x729`, `0x720`, `0x728`, `0x724`, `0x736`, `0x723`, `0x735`,
   `0x737`, `0x738`, `0x727`, `0x73c`, `0x725`, `0x739`, `0x73a`, in this
   order. Then restore `PHY[0x19e]` and `PHY[0x40f]` (whole). Reset CCA.
4. Restore the radio registers of step 1.3.
5. Restore `PHY[0x140]`. Release carrier search.

## Gain ladders

Two ladders of 18 entries each are written to table `0x0c`: ladder 1 to
entries `0x00`–`0x11`, ladder 2 to entries `0x20`–`0x31`. Each source
entry is a byte pair (*a*, *x*). The word written is
((*a* · *p*) / 100) << 8 | *x*, with integer division and *p* being the
percentage from step 5.1.

The amplitudes are 3 dB steps: *A*ⱼ = ⌊100 · 2^(−(10−*j*)/2) + 0.5⌋ for
*j* = 0…10, that is 3, 4, 6, 9, 13, 18, 25, 35, 50, 71, 100.

| Ladder | Entries 0… | then | then |
|---|---|---|---|
| 1 | 0–6: (*A*₀…*A*₆, 0) | 7–13: (*A*₆, 1…7) | 14–17: (*A*₇…*A*₁₀, 7) |
| 2 | 0–10: (*A*₀…*A*₁₀, 0) | 11–17: (*A*₁₀, 1…7) | — |

This rule reproduces the proprietary driver's two 36-byte arrays
exactly.

## Tone generation

Sample count *N* = 40, 80 or 160 (20, 40, 80 MHz). Phase step
Δ = ((*f* · 36 / *W*) << 16) / 100 in degrees as 16.16 fixed point, *f*
in kHz, *W* = 20, 40 or 80, integer division throughout.

For sample *j* = 0…*N*−1 with phase θ = *j*·Δ: compute cos θ and sin θ
as 16.16 fixed point with a standard CORDIC rotation (angle in degrees
reduced to ±180, rotated into ±90 with a sign flip, 18 iterations,
starting vector (0.60725 · 2^16, 0)). Scale each component *v*:
*v'* = round(*A* · *v* / 2^16), rounding halves away from zero. The
32-bit sample word is (cos' & `0x3ff`) << 10 | (sin' & `0x3ff`).

Write the *N* words to table `0x0e` from entry 0 (32 bit). Unless they
are already saved, save table `0x0c` entry `0x63` + 4*c* for every core
(playback gain words; stop playback writes them back to `0x63` + 4*c* and
`0x73` + 4*c* and forgets them; the calibration does not change them
here). Start
the playback, without holding carrier search again: clear bit 0 of
`PHY[0x471]`; `PHY[0x463]` = *N* − 1; `PHY[0x461]` = `0xffff`;
`PHY[0x462]` = `0x3c`; save `PHY[0x400]` and set its bit 0; clear bits 2
and 0 of `PHY[0x460]`; clear bits 14–15 of `PHY[0x382]`; set bit 15 of
`PHY[0x382]`; wait until bit 0 of `PHY[0x403]` is 0 (at most about 1 ms,
10 µs steps); restore `PHY[0x400]`.

## LO compensation table (phyrev 1)

Per core *c*, table `0x42` + `0x20`·*c* (`0x42`, `0x62`, `0x82`; 16-bit)
entries 0–127, one per TX gain index *g*:

- Core 0: every entry = *L*0.
- Cores 1 and 2 on 2.4 GHz: every entry = *L*c.
- Cores 1 and 2 on 5 GHz: *L*c with a signed offset added to each byte
  separately (8-bit wrap-around), depending on the channel number *ch*
  and on *g*:

  | Core | Channel | *g* | High byte | Low byte |
  |---|---|---|---|---|
  | 1 | *ch* < 149 | any | +0 | +0 |
  | 1 | *ch* ≥ 149 | ≤ 26 | −10 | −5 |
  | 1 | *ch* ≥ 149 | > 26 | −20 | +0 |
  | 2 | *ch* < 100 | ≤ 32 | −8 | −4 |
  | 2 | *ch* < 100 | > 32 | −10 | −14 |
  | 2 | *ch* ≥ 100 | ≤ 28 | −6 | −5 |
  | 2 | *ch* ≥ 100 | > 28 | −10 | −10 |

## RX IQ calibration

Runs after both TX IQ/LO passes. The TX path plays tones that are looped
back into the receiver; the I/Q power and correlation of the received
tone give the receiver's phase and gain imbalance per core, which is
corrected by two coefficients per core.

*M* (second measurement) is 1 on 2.4 GHz and 0 on 5 GHz. *mask* is the
board's core mask (7 on the MacBookPro11,1).

### RX IQ coefficients

`PHY[0x6a0]` and `PHY[0x6a1]` (+ core offset) hold the coefficients *a*
and *b* (10-bit two's complement each). With phase error φ and gain
ratio *g* (1.0 = 1024): *a* = round(*g* · sin φ), *b* = round(*g* · cos φ)
− 1024, both taken modulo 1024 (see step 6). Zero in both means no
correction.

A frequency-dependent correction filter (enable: bit 0 of `PHY[0x211]`)
is used only at 80 MHz with this PHY and is not specified here; the
calibration switches it off at the start.

### Force RF sequence

Sequence *k* = 0…5 uses bit *m* = `0x01`, `0x02`, `0x20`, `0x04`,
`0x08`, `0x10`. Save `PHY[0x400]` and `PHY[0x19e]`; set bits 1 and 0 of
`PHY[0x19e]`; set bits 0 and 1 of `PHY[0x400]`; set *m* in `PHY[0x402]`;
wait until *m* is clear in `PHY[0x403]` (poll every 10 µs, at most
20000 times); restore `PHY[0x400]` and `PHY[0x19e]`.

### IQ estimator

1. Override pulse (as in step 1.9 of the TX IQ/LO calibration).
2. `PHY[0x272]` = number of samples *N*; `PHY[0x271]` bits 0–7 = `0x20`;
   clear bit 1 of `PHY[0x270]`.
3. Start and wait:
   - **All cores at once** (gain search): set bit 0 of `PHY[0x270]`;
     wait until it is 0 (poll every 10 µs, at most 1000 times).
   - **One core at a time** (tone measurements, as observed on the
     MacBookPro11,1; what selects this mode is not known): for each core
     *m*: for every other core *o* in *mask*, save `PHY[0x720]`,
     `[0x728]`, `[0x721]`, `[0x729]` (+ offset of *o*), set bit 0 of
     `0x720`, clear bit 0 of `0x728`, set bit 2 of `0x721`, clear bit 1
     of `0x729`; wait 1 µs; set bit 0 of `PHY[0x270]` and wait as above;
     restore the saved registers in reverse order; then read the results
     of core *m* only.
4. If bit 0 of `PHY[0x270]` is 0, the results per core (+ core offset)
   are 32-bit values, high word first:
   *IQ* = `PHY[0x6c1]`:`[0x6c0]`, *I* = `PHY[0x6c3]`:`[0x6c2]`,
   *Q* = `PHY[0x6c5]`:`[0x6c4]` (*IQ* signed, *I* and *Q* unsigned).

### Phase and gain from one estimate

From (*IQ*, *I*, *Q*):

- sin φ = −*IQ* / √(*I* · *Q*), as 16.16 fixed point;
- φ = asin of that, in degrees as 16.16 fixed point (the proprietary
  driver computes cos φ = √(1 − sin²φ) and uses an inverse CORDIC);
- *g* = √(*Q* / *I*) with 1.0 = 1024; *g* = 1024 if *I* = 0.

The proprietary driver normalises the operands with shifts so that all
intermediate values fit in 32 bits; any implementation with at least
that precision is suitable.

### Loopback radio setup

**Enter**, for each core (radio registers + core offset): save `0x020`,
`0x021`, `0x022`, `0x023`, `0x03a`, `0x03d`. Write the six registers as:

| Register | 2.4 GHz | 5 GHz |
|---|---|---|
| `0x020` | `0x0004` | `0x0000` |
| `0x021` | `0x0000` | `0x0004` |
| `0x022` | `0x0280` | `0x0000` |
| `0x023` | `0x0000` | `0x0201` |
| `0x03a` | `0x0000` | `0x0000` |
| `0x03d` | `0x0000` | `0x0000` |

(These are the results of the proprietary driver's sequence of
read-modify-writes after zeroing the registers, for radio revisions 2–4.)

**Leave**: restore the six registers of every core.

### Procedure

#### 1. Save and set up

1. Hold carrier search. Force RF sequence 2 (see "Force RF sequence").
2. For each core: `PHY[0x6a0]` = `PHY[0x6a1]` = 0 (+ core offset). Clear
   bit 0 of `PHY[0x211]`.
3. For each core in *mask*: save slot O0 (TX IQ/LO calibration) and
   write the IQ-only results Q*c* into it.
4. Save `PHY[0x19e]`, set its bit 1. *u* as in step 1.6 of the TX IQ/LO
   calibration. Save `PHY[0x40f]`, clear its bit 9.
5. For each core save (+ core offset): `PHY[0x720]`–`[0x729]`,
   `[0x730]`–`[0x73e]`, `[0x747]`, `[0x678]`; table `0x0c` entry
   `0x63` + 4*c*; table 7 entries `0x100` + *c*, `0x103` + *c*,
   `0x106` + *c*; and the core's current TX gain index.
6. Save `PHY[0x401]`. Bits 0–2 = *mask*, bits 12–14 = 0.
7. **RF control overrides**, for each core (read-modify-write each, in
   this order):

   | Register | Change |
   |---|---|
   | `0x73e` | clear bits 4 and 5, set bit 12 |
   | `0x721` / `0x729` | set bit 0 / set bit 0 |
   | `0x73a`, `0x725`, `0x739` | the ten steps from `0x73a` bits 0–2 to `0x725` bit 8 of the TX IQ/LO table, with the same *u* |
   | `0x729` / `0x721` | clear bit 5 / set bit 5 |
   | `0x729` / `0x721` | clear bit 6 / set bit 6 |
   | `0x729` / `0x721` | clear bit 11 / set bit 11 |
   | `0x729` / `0x721` | clear bit 12 / set bit 12 |
   | `0x729` / `0x721` | clear bits 13–15 / set bit 13 |
   | `0x728` / `0x721` | clear bits 11–13 / set bit 14 |
   | `0x728` | clear bit 1 (radio revisions 2–4, 8, 18, 24, 26, 34; others set it) |
   | `0x720` | set bit 1 |
   | `0x729` | 5 GHz only: set bit 5 |
   | `0x729` / `0x721` | set bit 9 / set bit 9 |
   | `0x736` / `0x724` | clear bit 7 / set bit 7 |
   | `0x736` / `0x724` | clear bit 2 / set bit 2 |
   | `0x736` / `0x724` | clear bit 1 / set bit 1 |
   | `0x736` / `0x724` | clear bit 6 / set bit 6 |
   | `0x736` / `0x724` | clear bit 8 / set bit 8 |
   | `0x736` / `0x724` | clear bit 4 / set bit 4 |
   | `0x736` / `0x724` | set bit 9 / set bit 9 |
   | `0x736` / `0x724` | set bit 5 / set bit 5 |
   | `0x736` / `0x724` | set bit 3 / set bit 3 |
   | `0x736` / `0x724` | set bit 0 / set bit 0 |

   Then read the RX gain word *w* from table 7, entry
   `0x140` + `0x10`·*c* + *bw* (20 and 40 MHz) or `0x441` + 2*c*
   (80 MHz), and continue:

   | Register | Change |
   |---|---|
   | `0x735` / `0x723` | bits 8–10 = *w* & 7 / set bit 3 |
   | `0x735` / `0x723` | bits 11–13 = (*w* >> 3) & 7 / set bit 4 |
   | `0x737` / `0x723` | bits 0–7 = (*w* >> 6) & `0xff` / set bit 9 |
   | `0x735` / `0x723` | clear bit 14 / set bit 5 |
   | `0x735` / `0x723` | set bit 0 / set bit 0 |
   | `0x729` / `0x721` | set bit 8 / set bit 8 |
   | `0x678` | clear bit 0 |

8. Restore bit 1 of `PHY[0x19e]`.
9. Enter the loopback radio setup.

#### 2. Loopback gain search

A ladder of 11 steps (index *s* = 0…10) gives two gain fields (*h*, *l*)
and a TX gain index *t*:

- 5 GHz: *s* ≤ 4: (*s*, 0); 5 ≤ *s* ≤ 9: (4, *s* − 4); *s* = 10: (5, 5);
  *t* = 0.
- 2.4 GHz: *s* ≤ 5: (*s*, 0); *s* ≥ 6: (5, *s* − 5); *t* = 10.

Per core: *s* = 4 on 5 GHz, 0 on 2.4 GHz; state "start"; not done.
*n* = bits 7–10 of `PHY[0x6dc]` (+ core offset), read once.

Repeat:

1. For each core that is not done (+ core offset): `PHY[0x730]` =
   *n* << 6 | *k* << 3 with *k* = 6 on 5 GHz, 0 on 2.4 GHz;
   `PHY[0x731]` = 4 on 5 GHz, 0 on 2.4 GHz; `PHY[0x734]` = *h* | *l* << 3
   of step *s*; set bits 1, 2 and 3 of `PHY[0x722]`; set the TX gain of
   the core by index *t* ([chanset.md](chanset.md), "TX gain by index").
2. Play a tone of 1000 kHz (20 MHz), 2000 kHz (40 MHz) or 4000 kHz
   (80 MHz), amplitude 181, started through `PHY[0x460]` bit 0 (as in
   [phy-init.md](phy-init.md) step 6, with the sample table of "Tone
   generation"). Run the IQ estimator for all cores at once with
   *N* = `0x400`. Stop playback.
3. For each core that is not done: *P* = ((*I* + 512) >> 10) +
   ((*Q* + 512) >> 10).
   - State "start": if *P* ≥ 5790: state "down"; then, while *s* ≥ 2
     and *P* ≥ 5790: *P* = *P* >> 1, *s* = *s* − 1 (at least once if
     *s* ≥ 2). Else if *P* ≥ 2903: done. Else: state "up"; if *P* > 0:
     while *s* ≤ 7: *P* = 2*P*, *s* = *s* + 1, until *P* ≥ 2903.
   - State "up": if *P* < 2904, *s* = *s* + 1; else done.
   - State "down": if *P* < 5790, done; else *s* = *s* − 1.
   - If *s* > 10: done.
4. Stop when every core is done.

#### 3. Tone measurements

Tone offsets *F* = +*f*, −*f* with *f* = 1000 kHz (20 MHz), 2000 kHz
(40 MHz), 4000 kHz (80 MHz). (At 80 MHz the proprietary driver adds
tones for the frequency-dependent filter; not specified.)

For each tone:

1. Play the tone (*F*, amplitude 181) as in step 2.2.
2. Run the IQ estimator one core at a time, *N* = `0x4000` → estimate
   *E1*.
3. If *M* = 1: leave the loopback radio setup; estimate again (*N* =
   `0x4000`) → *E2*; enter the loopback radio setup again.
4. Stop playback.
5. For each core: (φ1, *g*1, sin φ1) from *E1*. If *M* = 1:
   (sin φ2) from *E2*; *P1* = *I* + *Q* of *E1*, *P2* = *I* + *Q* of
   *E2*; *r* = √(*P2* / *P1*) with 1.0 = 1024. If *P1* > 0 and *r* ≥ 42:
   sin φ = sin φ1 + *r* · (sin φ1 − sin φ2) / 1024, φ = asin(sin φ);
   otherwise φ = φ1. Keep φ and *g*1 for this tone and core.

#### 4. Coefficients

For each core, with *T* = 2 tones: φ̄ = Σφ / *T*, *ḡ* = Σ*g* / *T*
(rounded to nearest). (cos φ̄, sin φ̄) by CORDIC as in "Tone generation"
(16.16). *a* = round(*ḡ* · sin φ̄ / 2^16) & `0x3ff`,
*b* = round(*ḡ* · cos φ̄ / 2^16) & `0x3ff` (round half up). Write *a* to
`PHY[0x6a0]` and *b* to `PHY[0x6a1]` (+ core offset).

Because *ḡ* ≈ 1024, the low ten bits of *b* hold *ḡ* · cos φ̄ − 1024.

#### 5. Restore

1. Leave the loopback radio setup.
2. Restore `PHY[0x401]`; for each core: table 7 entries, the TX gain by
   the saved index, table `0x0c` entry `0x63` + 4*c* (to `0x63` + 4*c*
   and `0x73` + 4*c*), then the PHY registers in this order: `0x73e`,
   `0x678`, `0x720`, `0x721`, `0x722`, `0x723`, `0x724`, `0x725`,
   `0x727`, `0x726`, `0x728`, `0x729`, `0x732`, `0x733`, `0x730`,
   `0x731`, `0x734`, `0x735`, `0x737`, `0x738`, `0x736`, `0x739`,
   `0x73a`, `0x73b`, `0x73c`, `0x73d`, `0x747`. Restore `PHY[0x40f]`.
   Force RF sequence 2. Restore bit 1 of `PHY[0x19e]`.
3. For each core in *mask*: restore slot O0.
4. Release carrier search.

Observed (trace, 40 MHz, 5 GHz): gain search from step 4 to step 3
(`PHY[0x734]` = 4, then 3; `PHY[0x730]` = `0x00b0`); result on core 0
*a* = `0x00f`, *b* = `0x051`.

## Multi-phase calibration (not used by the open driver)

With phases, each call runs only command indices 2·*φ* − 4 and
2·*φ* − 3 (IQ/LO pass) or 2·*φ* − 28 and 2·*φ* − 27 (IQ-only pass), *φ*
being the phase number, clipped to the end of the list. Step 2 sets S
from zero or R only while *φ* < 3; later phases continue from S. Step 6
runs only in the phase that ends the pass (*φ* = 12 for IQ/LO, 16 for
IQ-only).

## Open points

- Meaning of the command low bytes, of `PHY[0x381]`, `PHY[0x383]` and of
  the three LO coefficients.
- Radio register `0x144` bit 2 is assumed to be a clip indicator.
- The IQ-only pass (which runs second) never sets *L* and so fills the
  LO compensation tables with *L* = 0 plus the 5 GHz offsets, overwriting
  what the IQ/LO pass wrote. The proprietary driver really does this
  (trace, 5 GHz channel below 100: tables `0x42`/`0x62` all `0x0000`,
  `0x82` = `0xf8fc` for *g* ≤ 32 and `0xf6f2` above). Whether the IQ/LO
  pass values matter at all is therefore open.
- Gain ladders are given by a rule (see "Gain ladders"); no extraction needed.
- Verification on hardware: compare O0/O1/P0/P1 and the LO compensation
  tables with an mmiotrace of the proprietary driver on the same channel.
