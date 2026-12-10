# Channel specification word

The firmware-independent channel description is a 16-bit word:

| Bits | Meaning |
|---|---|
| 0–7 | Channel number (control or centre channel) |
| 11–13 (mask `0x3800`) | Bandwidth; `0x2000` = 80 MHz (20 and 40 MHz values: to be confirmed) |
| 14–15 (mask `0xc000`) | Band; `0` = 2.4 GHz, non-zero = 5 GHz |

On a band change the 5 GHz flag is mirrored into PHY reg `0x003` bit 8
(set for 5 GHz, clear for 2.4 GHz).
