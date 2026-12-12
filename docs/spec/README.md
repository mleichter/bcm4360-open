# BCM4360 hardware specification

Work in progress. Each file documents one hardware area.

| File | Area | Status |
|---|---|---|
| [hardware.md](hardware.md) | Chip, core and PHY/radio revisions observed on hardware | measured |
| [bring-up.md](bring-up.md) | From PCI probe to PHY init: phases 1–9 | draft, verified on hardware |
| [firmware.md](firmware.md) | Microcode and initial values; firmware policy | draft |
| [srom.md](srom.md) | SPROM revision 11: access, CRC, field layout | draft |
| [chanspec.md](chanspec.md) | Channel specification word | draft |
| [radio-2069-tuning.md](radio-2069-tuning.md) | Tuning the 2069 radio to a channel | draft, partial |
| [chanset.md](chanset.md) | Channel-set sequence (AC-PHY) | draft, 20/40 MHz verified on hardware |
| [register-access.md](register-access.md) | PHY, radio and PHY-table access over MMIO | draft |
| [phy-init.md](phy-init.md) | AC-PHY initialisation sequence | draft |
| [phy-tables.md](phy-tables.md) | PHY table sets and their file format | draft, verified against trace |
| [rx.md](rx.md) | Receive path: RX DMA, descriptors, RX header, MAC control bits | draft, receiving verified on hardware |
| [txpower.md](txpower.md) | TX power control: estimated-power tables, setup, targets | draft, regulation verified on 2.4 and 5 GHz |
| [station.md](station.md) | Station mode: own address, address match table, BSSID, filters | draft |
| [tx.md](tx.md) | Transmit path: TX FIFOs, TX header, PHY TX control, PLCP, TX status, fixed TX power | draft, transmit verified on 2.4 and 5 GHz |
| [ampdu.md](ampdu.md) | A-MPDU: block-ack sessions, receive and transmit | draft, receive verified on hardware |
| [cal.md](cal.md) | TX IQ/LO and RX IQ calibration (phyrev 1) | draft, checked against trace |

Conventions: register numbers in hex. "PHY reg" means the AC-PHY register space,
"radio reg" the 2069 radio register space; both are reached indirectly (see
[register-access.md](register-access.md)).
