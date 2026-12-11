# AC-PHY initialisation sequence

What the PHY init does on the BCM4360, in order. It runs after the MAC core
is up and the radio is powered ([bring-up.md](bring-up.md), phases 7–9), and ends with the PHY tuned to the
current channel.

Notation:

- `PHY[r]` is a PHY register, `radio[r]` a radio register
  (see [register-access.md](register-access.md)).
- `|=`, `&=` and "bits a–b = v" are read-modify-write.
- **phyrev** is the AC-PHY revision: low byte of the PHY version register
  (D11 offset `0x3e0`). The MacBookPro11,1 has **phyrev 1** (see
  [hardware.md](hardware.md)); branches for other revisions are kept for other
  BCM4360 boards.
- **cores** are the RF chains (up to 3 on the BCM4360). Per-core PHY registers
  sit at `0x6xx` (core 0), `0x8xx` (core 1) and `0xaxx` (core 2).

## Broadcast bit

On BCM4352/BCM4360 several registers are written with bit `0x1000` added
(`PHY[0x1725]` instead of `PHY[0x725]`), but read without it. Most likely the
bit writes all cores at once, with reads returning core 0. It is written as
`PHY[B|0x725]` below. **Confirmed** on hardware: a write to `PHY[0x1645]`
reads back from all three per-core registers.

## Sequence

### 1. Early fixes

1. If phyrev is 1 or 3 or > 5: set `PHY[0x1b0]` bit 15.
2. Read `PHY[0x000]`, low 4 bits = *v*. If *v* < 2, program the PMU regulator
   (PMU regulator control register 0, bits 20–24) with a board-specific
   voltage setting. Source and meaning of that value: todo.
3. ChipCommon GPIO control: clear the low 16 bits (all GPIOs driven by
   ChipCommon, none by other cores).
4. High-RSSI eLNA bypass: software state only, unless the board enables the
   feature (then a microcode shared-memory word is cleared; offset and details
   todo).

Observed on the MacBookPro11,1: step 1 leaves `PHY[0x1b0]` at `0xa6eb`
(bit 15 already set); step 2 writes 2 into PMU regulator control register 0
bits 20–24 (ChipCommon `0x658` = 0, `0x65c` = `0x00200000`); step 3 writes
ChipCommon `0x06c` = 0. Before step 2 the trace also shows shared memory
bytes `0x32` = `0x0032`, `0x180` = `0x0527`, `0x182` = `0x01f4`, `0x184` =
`0x0000` (source todo).

### 2. Register defaults

1. If phyrev ≠ 3: `PHY[0x410]` = `0x0077`.
2. If phyrev is 2, 5 or 6: `PHY[0x749]` = `0x0003`.
3. Write `0x0000` to `PHY[B|0x73e]`, `PHY[B|0x725]`, `PHY[B|0x722]`,
   `PHY[B|0x723]`, `PHY[B|0x724]`, `PHY[B|0x725]`, `PHY[B|0x726]`,
   `PHY[B|0x727]` and `PHY[B|0x750]`, in that order.
4. `PHY[B|0x728]` = `0x0080` (phyrev 3: `0x4080`).
5. `PHY[B|0x720]` = `0x0180` (phyrev 3: `0x0380`).
6. `PHY[B|0x729]` = `0x0000`.
7. `PHY[B|0x721]` = `0x5000`.
8. `PHY[B|0x73a]` = `PHY[0x73a] | 0x0100`.
9. `PHY[B|0x725]` = `PHY[0x725] | 0x0400`.

### 3. Initial PHY tables (first init after power-on only)

1. Remember `PHY[0x19e]` bit 1, then set it.
2. Load the revision-specific set of initial PHY tables with the table-write
   protocol (see register-access.md). Separate sets exist for phyrev 0/1,
   2/5, 3 and 6. The phyrev 0/1 set and its file format:
   [phy-tables.md](phy-tables.md).
3. Restore `PHY[0x19e]` bit 1.

### 4. TSSI-related defaults

1. `PHY[B|0x645]` = `0x025c`.
2. If phyrev is 2, 3, 5 or 6 and the board option for an extra TX power
   detector is set: `PHY[B|0x64c]` = `0x025c`.
3. With that same board option: set bit `0x0080` in MAC host-flags word 1
   for both bands (MAC side: todo).

### 5. Tune to the current channel

Run the channel-set sequence (see [radio-2069-tuning.md](radio-2069-tuning.md))
for the current chanspec, with an "initialising" flag set so that band and
bandwidth are always treated as changed.

### 6. Post-tune defaults

1. Two values depend on phyrev:

   | | phyrev < 2 | phyrev ≥ 2 |
   |---|---|---|
   | *a* | `0x043f` | `0x0415` |
   | *b* | `0x03c0` | `0x0395` |

2. Write *a* to `PHY[0x33a]`, `[0x33b]`, `[0x33e]`, `[0x33f]`, `[0x342]`,
   `[0x343]`, `[0x346]`, `[0x347]`.
3. Write *b* to `PHY[0x33c]`, `[0x33d]`, `[0x340]`, `[0x341]`, `[0x344]`,
   `[0x345]`, `[0x348]`, `[0x349]`.
4. If phyrev < 2: `PHY[0x16e]` = `0x0013`, `PHY[0x16f]` = `PHY[0x170]` =
   `0x07d0` (2000).

### 7. Idle TSSI measurement

The idle TSSI is the power-detector reading of a core while it transmits
nothing; power control ([txpower.md](txpower.md)) subtracts it from every
reading. wl measures it at init and after band changes (observed: channel
1 `0x270`/`0x25c`/`0x264`, 5 GHz `0x27a`/`0x26f`/`0x258`; the reset value
is `0x25c`). Skipped while calibration or scan is in progress (exact flags
todo). Prerequisite: the detector path of the channel set
([chanset.md](chanset.md) step 5, "TSSI detector path"), which wl repeats
here.

1. Hold the PHY in carrier search ([chanset.md](chanset.md)).
2. Save `PHY[0x401]`. Set its bits 0–2 and bits 12–14 to the TX chain mask
   (bit *n* = core *n* in use).
3. For each core *c* in the TX chain mask: measure (below) and store the
   result in bits 0–9 of the core's register `0x645` / `0x845` / `0xa45`.
   With the extra-detector board option (and phyrev 2, 3, 5 or 6), also
   store it in bits 0–9 of `0x64c` (core 0) / `0x84c` (core 1).
4. Restore `PHY[0x401]` and release carrier search.

Register offsets of core *k* add `0x200` × *k*; radio offsets add
`0x200` × *k*. Table `0x0c` holds per core *k* a TX gain word at entry
`0x63` + 4*k* and `0x73` + 4*k*.

Measurement for core *c* (all cores of the chain mask are prepared, only
*c* is sampled):

1. Save `PHY[0x19e]` bit 1 (*g*), `PHY[0x40f]` bit 9 (then clear it) and
   `PHY[0x394]`. Set `PHY[0x19e]` bit 1.
2. For each core *k*: save table `0x0c` entry `0x63` + 4*k* and PHY
   `0x722`, `0x732`, `0x733`, `0x734`, `0x747`.
3. For each core *k*: `PHY[0x732]` = `PHY[0x733]` = `PHY[0x747]` = 0;
   `PHY[0x734]` bits 3–5 = 0; `PHY[0x722]` bits 0 and 3 = 1; table `0x0c`
   entries `0x63` + 4*k* and `0x73` + 4*k* = 0. Save radio `0x04e` and
   `0x166`; radio `0x04e` bits 9–11 = bits 0–2 of table `0x07` entry
   `0x17e` + `0x10` × *k*; radio `0x166` bit 1 = 1.
4. `PHY[0x19e]` bit 1 = *g*.
5. On 2.4 GHz: BT coexistence override on: D11 `0x6b4` (16 bit) bits 0–1 =
   3; `0x6b8` bits 6–7 = 0; write 1 to `0x6f0` and read `0x6f2`; set
   `0x6b8` bit 7; wait until `0x6b6` bit 0 is 0 (at most 50 ms, 100 µs
   steps); set `0x6b8` bits 6–7.
6. Wait 100 µs. Start an idle playback (a tone of amplitude 0, no sample
   table): table `0x0c` entries `0x63` + 4*k* and `0x73` + 4*k* = 0 for
   every core; with carrier search held: `PHY[0x471]` bit 0 = 0;
   `PHY[0x463]` = 0 (one sample); `PHY[0x461]` = `0xffff`; `PHY[0x462]` =
   `0x3c`; save `PHY[0x400]` and set its bit 0; `PHY[0x460]` bits 2 and 0
   = 0; `PHY[0x382]` bits 14–15 = 0; `PHY[0x460]` bit 0 = 1; wait until
   `PHY[0x403]` bit 0 is 0 (at most about 1 ms, 10 µs steps); restore
   `PHY[0x400]`.
7. Wait 100 µs. Pulse: for each core set `PHY[0x739]` bit 7,
   `PHY[0x73a]` bit 7, `PHY[0x725]` bits 2 and 9; wait 1 µs; restore the
   three registers of every core (in reverse order); wait 1 µs, then
   100 µs.
8. Sample 2^*n* times (wl: *n* = 8 for an 80 MHz channel, else 0):
   `PHY[0x392]` = `PHY[0x393]` = 0; D11 `0x120` (32 bit) bits 14–15 = 0;
   D11 `0x49e` (16 bit) = 0; `PHY[0x394]` = `0x100` | (`0x10` + *c*);
   `PHY[0x392]` = `PHY[0x393]` = `0xffff`; read `PHY[0x013]`, then
   `PHY[0x012]`. *t* = `PHY[0x012]` >> 2 as a signed 10-bit value (subtract
   `0x400` if *t* ≥ `0x200`). The result is the sum of *t* shifted right by
   *n*, stored as its low 10 bits. The open driver uses *n* = 2 (four
   samples) on every channel width.
9. Stop playback: if `PHY[0x464]` bit 0 is set, set `PHY[0x460]` bit 1,
   else if its bit 1 is set, clear `PHY[0x382]` bit 15; clear `PHY[0x460]`
   bit 2; restore table `0x0c` entries `0x63`/`0x73` + 4*k* as they were at
   the start of step 6; reset CCA.
10. On 2.4 GHz: BT coexistence override off: D11 `0x6b4` bits 0–1 = 3,
    `0x6b8` bits 6–7 = 0.
11. Set `PHY[0x19e]` bit 1; for each core *k* restore PHY `0x732`, `0x733`,
    `0x747`, `0x722`, `0x734`, table `0x0c` entries `0x63` + 4*k* and
    `0x73` + 4*k* (both from the value saved for `0x63` + 4*k*), radio
    `0x04e` and `0x166`. Then restore `PHY[0x394]`, `PHY[0x40f]` bit 9 and
    `PHY[0x19e]` bit 1 = *g*.

Verification (wl, channel 1, core 0): `PHY[0x012]` read `0x09c0`, stored
`0x270` = `0x9c0` >> 2.

On hardware with the open driver (2026-12-11, four samples): channel 1
`0x272`/`0x25c`/`0x265` (wl `0x270`/`0x25c`/`0x264`), channel 44
`0x275`/`0x269`/`0x24f` (wl on 5 GHz `0x27a`/`0x26f`/`0x258`).

## Open points

- What "carrier search hold" does at register level.
- Purpose of the BT coexistence override registers and of the step 7 pulse.
- MAC host flags and microcode shared memory (belong to a MAC spec).
