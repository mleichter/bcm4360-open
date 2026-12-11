# SPROM (revision 11)

Board-specific settings: IDs, board flags, antenna and calibration values,
TX power limits and the MAC address. The BCM4360 uses SPROM **revision 11**.

## Access

ChipCommon mirrors the SPROM in a read-only shadow at ChipCommon offset
`0x800` (BAR0 `0x3800` with the fixed ChipCommon window, see
[bring-up.md](bring-up.md)). Read it with 16-bit accesses; word *n* is at
`0x800` + 2*n*. Revision 11 has **234 words** (`0x000`–`0x0e9`).

Word `0x0e9`: bits 0–7 = SPROM revision (11), bits 8–15 = CRC byte.

### CRC

CRC-8, reflected (shift right), polynomial `0xab` in reflected form
(equivalently `0xd5` in normal form), initial value `0xff`, no final XOR.
Run it over all 234 words, each word as two bytes, low byte first; the CRC
byte stored in word `0x0e9` is included. The content is valid if the
result is `0x9f`. (Equivalent: the stored byte is the one's complement of
the CRC over the first 467 bytes.)

## Field notation

*w*[*n*] is word *n*. A field is (word, mask); its value is
(*w*[*n*] & mask) >> (position of the lowest mask bit). 32-bit fields
take the low half from the first word and the high half from the next.
"Absent" for fields marked *opt* means all mask bits set; the driver then
uses the default given.

## Board fields

| Name | Word | Mask | Notes |
|---|---|---|---|
| boardtype | `0x002` | `0xffff` | Board type (equals the PCI subsystem device ID on Apple boards) |
| subvendor | `0x003` | `0xffff` | |
| boardrev | `0x041` | `0xffff` | |
| boardflags | `0x042`, `0x043` | 32 bit | see below |
| ledbh0, ledbh1 | `0x04d` | `0x00ff`, `0xff00` | LED behaviour of GPIO 0, 1 (bit 7 = active low) |
| ledbh2, ledbh3 | `0x04e` | `0x00ff`, `0xff00` | LED behaviour of GPIO 2, 3 |
| pdoffset2g40ma0/1/2 | `0x064` | `0x000f`, `0x00f0`, `0x0f00` | 4-bit signed detector offsets, 2.4 GHz 40 MHz ([txpower.md](txpower.md)) |
| pdoffset2g40mvalid | `0x064` | `0x8000` | |
| pdoffset40ma0/1/2 | `0x065`–`0x067` | `0xffff` | one word per core, 4 bits per 5 GHz range |
| pdoffset80ma0/1/2 | `0x068`–`0x06a` | `0xffff` | as above, 80 MHz |
| boardflags2 | `0x044`, `0x045` | 32 bit | see below |
| boardflags3 | `0x046`, `0x047` | 32 bit | see below |
| MAC address | `0x048`–`0x04a` | 3 words | |
| boardnum | `0x04a` | `0xffff` | |
| ccode | `0x04b` | `0xffff` | two ASCII characters, high byte first |
| regrev | `0x04c` | `0x00ff` | |
| aa2g / aa5g | `0x050` | `0x00ff` / `0xff00` | antenna availability |
| agbg0 / agbg1 | `0x051` | `0xff00` / `0x00ff` | antenna gain of core 0 / 1, 2.4 GHz (format below) |
| agbg2 / aga0 | `0x052` | `0xff00` / `0x00ff` | antenna gain of core 2, 2.4 GHz / core 0, 5 GHz |
| aga1 / aga2 | `0x053` | `0xff00` / `0x00ff` | antenna gain of core 1 / 2, 5 GHz |
| txchain | `0x054` | `0x000f` | *opt*, TX core mask |
| rxchain | `0x054` | `0x00f0` | *opt*, RX core mask |
| antswitch | `0x054` | `0xff00` | *opt* |
| tssiposslope2g | `0x055` | `0x0001` | |
| epagain2g | `0x055` | `0x000e` | external PA gain (the PHY's *extpagain*, 2.4 GHz) |
| pdgain2g | `0x055` | `0x01f0` | power detector gain type, 2.4 GHz |
| tworangetssi2g | `0x055` | `0x0200` | |
| papdcap2g | `0x055` | `0x0400` | |
| femctrl | `0x055` | `0xf800` | front-end control type |
| tssiposslope5g, epagain5g, pdgain5g, tworangetssi5g, papdcap5g | `0x056` | as for 2.4 GHz | |
| gainctrlsph | `0x056` | `0xf800` | |
| tempoffset / tempthresh | `0x057` | `0x00ff` / `0xff00` | |
| rawtempsense / measpower | `0x058` | `0x01ff` / `0xfe00` | |
| tempsense_slope / tempsense_option / tempcorrx | `0x059` | `0x00ff` / `0x0300` / `0xfc00` | |
| xtalfreq | `0x05a` | `0xffff` | |
| phycal_tempdelta / temps_period / temps_hysteresis | `0x05c` | `0x00ff` / `0x0f00` / `0xf000` | |
| measpower1 / measpower2 | `0x05d` | `0x007f` / `0x3f80` | |
| tssifloor2g | `0x05f` | `0x03ff` | |
| tssifloor5g | `0x060`–`0x063` | `0x03ff` | one per 5 GHz range |
| pdoffset2g40ma0/1/2, …valid | `0x064` | `0x000f`, `0x00f0`, `0x0f00`, `0x8000` | |
| pdoffset40ma0…2 | `0x065`–`0x067` | `0xffff` | |
| pdoffset80ma0…2 | `0x068`–`0x06a` | `0xffff` | |
| subband5gver | `0x06b` | `0xffff` | 5 GHz range layout, see [chanset.md](chanset.md) "Frequency ranges" |
| rpcal2g | `0x0b6` | `0xffff` | reciprocity calibration, see [chanset.md](chanset.md) |
| rpcal5gb0 / b1 / b2 / b3 | `0x0b7` / `0x0be` / `0x0bf` / `0x0c6` | `0xffff` | 5 GHz ranges 1–4 |
| txidxcap2g / txidxcap5g | `0x0d4` / `0x0d6` | `0x0ff0` | |
| sar2g / sar5g | `0x0dd` | `0x00ff` / `0xff00` | |
| noiselvl2ga0/1/2 | `0x0de` | `0x001f`, `0x03e0`, `0x7c00` | |
| noiselvl5ga0/1/2 | `0x0df`–`0x0e2` | as for 2.4 GHz | one word per 5 GHz range |
| rxgainerr2ga0 / a1 / a2 | `0x0e3` | `0x003f` / `0x07c0` / `0xf800` | |
| rxgainerr5ga0 / a1 / a2 | `0x0e4`–`0x0e7` | as for 2.4 GHz | one word per 5 GHz range |

TX power offsets (`0x0a8`–`0x0da`, the *…po* fields) are not listed here
yet; they belong to TX power control.

### Board flag bits used by the PHY

The PHY driver reads these bits (names are descriptive, not Broadcom's):

| Word | Bit | Meaning | Used in |
|---|---|---|---|
| boardflags | 0 | (PHY attach; meaning todo) | — |
| boardflags | 1 | radio: set `radio[0x8ea]` bit 8 | [bring-up.md](bring-up.md) phase 9 step 5 |
| boardflags | 12 | external LNA, 2.4 GHz | chanset steps 5.8, 5.9 |
| boardflags | 28 | external LNA, 5 GHz | chanset steps 5.8, 5.9 |
| boardflags | 29 | (PHY attach; meaning todo) | — |
| boardflags2 | 0 | (chanset step 5.2) | [chanset.md](chanset.md) |
| boardflags2 | 1 | (PHY attach; meaning todo) | — |
| boardflags3 | 0–2 | FEM control sub-type (*sub*) | chanset step 5.2 |
| boardflags3 | 4–6 | TX gain table variant | chanset step 5.3 |
| boardflags3 | 8, 9, 10 | (PHY attach; meaning todo) | — |

(The assignment of the PHY's flag words to boardflags / boardflags2 was
derived from the PHY code and confirmed with the MacBookPro11,1 SPROM, see
below.)

## Per-path fields

Three paths (RF cores) *p* = 0, 1, 2; path *p* starts at word
`0x06c` + `0x14` × *p*. Offsets are relative to the path start.

| Name (suffix *p*) | Offset | Mask | Notes |
|---|---|---|---|
| maxp2ga | `0x00` | `0x00ff` | max TX power, 2.4 GHz |
| pa2ga | `0x01`–`0x03` | `0xffff` | PA parameters *w0*, *w1*, *w2* (signed; [txpower.md](txpower.md)) |
| rxgains5gmelnagaina / trisoa / trelnabypa | `0x04` | `0x0007` / `0x0078` / `0x0080` | 5 GHz mid range |
| rxgains5ghelnagaina / trisoa / trelnabypa | `0x04` | `0x0700` / `0x7800` / `0x8000` | 5 GHz high range |
| rxgains2gelnagaina / trisoa / trelnabypa | `0x05` | `0x0007` / `0x0078` / `0x0080` | 2.4 GHz |
| rxgains5gelnagaina / trisoa / trelnabypa | `0x05` | `0x0700` / `0x7800` / `0x8000` | 5 GHz low range |
| maxp5ga | `0x06`–`0x07` | 4 bytes, low byte first | one per 5 GHz range |
| pa5ga | `0x08`–`0x13` | `0xffff` | 12 words (*w0*, *w1*, *w2* per 5 GHz range 1–4) |

The PHY uses the RX gain fields as: *elna* = 2 × elnagain + 6 (only with an
external LNA), *triso* = 2 × trisoa + 8, *byp* = trelnabypa (see
[chanset.md](chanset.md) "RX gain stages" and "Clip detectors").

## Settings not in the SPROM

The PHY driver also reads the NVRAM-only variable *cckdigfilttype*; it is
absent on the MacBookPro11,1 and defaults to **1** (chanset step 5.6.9).

## MacBookPro11,1

Parsed on hardware (2026-12-10): revision 11, CRC residue `0x9f`. The
values the channel set needs match those deduced earlier from the trace,
except pdgain2g:

| Field | SPROM | Deduced from trace |
|---|---|---|
| boardtype / subvendor | `0x0112` / `0x106b` | |
| boardflags / boardflags2 / boardflags3 | `0x10401001` / `0x00000002` / `0x00000001` | |
| txchain / rxchain | 7 / 7 | 7 / 7 |
| femctrl / boardflags3 bits 0–2 | 2 / 1 | 2 / 1 |
| epagain2g | 0 (external PA) | external PA |
| pdgain2g | 16 | 9 (same 2.4 GHz bias entry, so the trace could not tell) |
| rpcal2g | `0x137c` | `0x137c` |
| rxgains2gelnagaina0/1/2 | 4 / 3 / 4 | 4 / 3 / 4 |
| rxgains2gtrisoa0/1/2 | 7 / 6 / 7 | 7 / 6 / 7 |
| rxgains2gtrelnabypa0/1/2 | 1 / 1 / 1 | 1 / 1 / 1 |
| external 2.4 GHz LNA | boardflags bit 12 set (boardflags2 bit 12 clear) | yes |
| radio flag (boardflags bit 1) | clear | clear |

This confirms that the PHY's external-LNA bits are in *boardflags*, not
*boardflags2*.

## Antenna gain

Each antenna gain byte *b* holds whole dB in bits 0–5 and quarter dB in
bits 6–7: gain in qdB = 4 · (*b* & `0x3f`) + (*b* >> 6). wl takes, per
band, the largest of the three cores' gains ([txpower.md](txpower.md)
"Target"). It uses 2 dB (8 qdB) instead when its stored legacy antenna
gain value for the band is `0xff` (inferred: unprogrammed).
