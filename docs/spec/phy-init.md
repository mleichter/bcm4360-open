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

Skipped while calibration or scan is in progress (exact flags todo).

1. Hold the PHY in carrier search.
2. Preparation steps: todo.
3. Save `PHY[0x401]`. Set its bits 0–2 and bits 12–14 to the TX chain mask
   (bit *n* = core *n* in use).
4. For each core in the TX chain mask: measure the idle TSSI value (method
   todo) and store it in bits 0–9 of the core's register `0x645` / `0x845` /
   `0xa45`. With the extra-detector board option (and phyrev 2, 3, 5 or 6),
   also store it in bits 0–9 of `0x64c` (core 0) / `0x84c` (core 1).
5. Restore `PHY[0x401]` and release carrier search.

## Open points

- What "carrier search hold" does at register level.
- Idle TSSI measurement method and the two preparation steps.
- MAC host flags and microcode shared memory (belong to a MAC spec).
