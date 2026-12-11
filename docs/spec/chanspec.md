# Channel specification word

The firmware-independent channel description is a 16-bit word:

| Bits | Meaning |
|---|---|
| 0–7 | Channel number (control or centre channel) |
| 8–10 (mask `0x0700`) | Control sideband: position of the 20 MHz control channel inside a 40 or 80 MHz channel, counted from the lowest 20 MHz part (40 MHz: `0` lower, `1` upper; 80 MHz: `0`–`3`); `0` for 20 MHz |
| 11–13 (mask `0x3800`) | Bandwidth: `0x1000` = 20 MHz, `0x1800` = 40 MHz, `0x2000` = 80 MHz |
| 14–15 (mask `0xc000`) | Band; `0` = 2.4 GHz, `0xc000` = 5 GHz (observed: channel 36, 20 MHz = `0xd024`; centre channel 38, 40 MHz, upper sideband = `0xd926`) |

On a band change the 5 GHz flag is mirrored into PHY reg `0x003` bit 8
(set for 5 GHz, clear for 2.4 GHz).
