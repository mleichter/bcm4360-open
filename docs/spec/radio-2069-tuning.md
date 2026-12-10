# Tuning the 2069 radio

The BCM4360 pairs the AC-PHY with a radio identified as 2069. Several radio
revisions exist; the MacBookPro11,1 carries **revision 4** (read from
`radio[0x000]`, confirmed by matching all traced tunings; see
[hardware.md](hardware.md)). The radio ID `0x2069` is in `radio[0x001]`.

## Per-channel tuning record

For radio revisions 3 to 8, tuning a channel writes a fixed set of 50 radio
registers. Each channel has a record of 58 16-bit words:

- word 0: channel number
- word 1: centre frequency in MHz
- words 2–51: values for the radio registers below, written in this order
- words 52–57: written to PHY registers `0x371`–`0x376` during the channel
  set ([chanset.md](chanset.md), step 5.6)

| Word | Radio reg | Word | Radio reg | Word | Radio reg | Word | Radio reg |
|---|---|---|---|---|---|---|---|
| 2 | 0x8e0 | 15 | 0x8da | 28 | 0x894 | 41 | 0x11a |
| 3 | 0x8e1 | 16 | 0x8d7 | 29 | 0x895 | 42 | 0x11b |
| 4 | 0x8dd | 17 | 0x885 | 30 | 0x896 | 43 | 0x719 |
| 5 | 0x8dc | 18 | 0x886 | 31 | 0x897 | 44 | 0x630 |
| 6 | 0x8e6 | 19 | 0x887 | 32 | 0x899 | 45 | 0x65c |
| 7 | 0x8e7 | 20 | 0x8d9 | 33 | 0x89a | 46 | 0x662 |
| 8 | 0x8c4 | 21 | 0x8d8 | 34 | 0x89b | 47 | 0x66d |
| 9 | 0x8c5 | 22 | 0x8c9 | 35 | 0x89c | 48 | 0x893 |
| 10 | 0x8e5 | 23 | 0x8ca | 36 | 0x112 | 49 | 0x145 |
| 11 | 0x8eb | 24 | 0x8cc | 37 | 0x629 | 50 | 0x146 |
| 12 | 0x8d6 | 25 | 0x8c7 | 38 | 0x65b | 51 | 0x723 |
| 13 | 0x113 | 26 | 0x8c8 | 39 | 0x65e | | |
| 14 | 0x8db | 27 | 0x892 | 40 | 0x668 | | |

Register numbers with bit `0x800` set address a second register bank (meaning
of the bit to be confirmed).

The per-channel values are not part of this specification. The driver
loads them from `chan-tuning-2069r4.bin`, extracted from the user's own copy
of the proprietary driver ([firmware.md](firmware.md),
[phy-tables.md](phy-tables.md#channel-tuning-records-chan-tuning-2069r4bin)).

## Fixed adjustments after the tuning record (radio revisions 3–8)

Applied right after the 50 record writes, in this order. "Channel" is the
channel number from the chanspec being set.

1. Radio revision < 4 only:
   - radio reg `0x323` = `0x03e9`
   - radio reg `0x523` = `0x03e9`
   - radio reg `0x892`: bits 8–15 = `0xa0` (other bits kept)
2. Channel 4 only:
   - radio reg `0x8d6` = `0x0ce4` (overrides record word 12)
   - radio reg `0x8ec`: bits 4–6 = `0b101` (other bits kept)
3. Always: radio reg `0x645`: bits 12–14 set.
4. 5 GHz band only: **RF PLL loop set to 150 kHz** (next section).
5. Radio revision > 3: radio reg `0x723` = `0x83e0` (overrides record word 51).

## RF PLL 150 kHz loop setting (5 GHz)

Overrides five of the PLL registers loaded from the tuning record (words
22–26). The name suggests it sets the PLL loop bandwidth to 150 kHz;
the meaning of the individual fields is not yet known.

| Step | Radio reg | Operation |
|---|---|---|
| 1 | `0x8c9` | bits 8–15 = `0x00` |
| 2 | `0x8c9` | bits 0–7 = `0x02` |
| 3 | `0x8ca` | write `0x0002` |
| 4 | `0x8cc` | bits 0–7 = `0x02` |
| 5 | `0x8cc` | bits 8–15 = `0xff` |
| 6 | `0x8c7` | write `0xffff` |
| 7 | `0x8c8` | write `0xffff` |

So in the 5 GHz band, record words 22–26 are effectively replaced by:
`0x8c9` = `0x0002`, `0x8ca` = `0x0002`, `0x8cc` = `0xff02`, `0x8c7` = `0xffff`,
`0x8c8` = `0xffff`.

## Sequence around tuning

Now specified in full detail in [chanset.md](chanset.md); the outline below
is kept for orientation.

1. Detect band and bandwidth changes; on a bandwidth change, reprogram the MAC
   bandwidth and wait 2 µs.
2. Set PHY reg `0x003` bit 8 according to band (see chanspec.md).
3. Hold the PHY in carrier search.
4. Pulse PHY reg `0x728` bit 8 (set, wait 1 µs, clear) when band or bandwidth
   changed.
5. Write the 50 radio registers from the tuning record.
6. Fixed adjustments and, on 5 GHz, the 150 kHz PLL loop setting (above).
7. Channel-dependent PHY setup, TX power control re-init, RX core setup
   (details todo).
8. Release carrier search.
