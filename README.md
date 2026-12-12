# bcm4360-open

An open-source Linux driver for the Broadcom BCM4360 802.11ac WLAN chip
(PCI ID `14e4:43a0`), as found in the MacBookPro11,1 and other machines.

**Status: experimental, but usable in station mode.** On the author's
MacBookPro11,1 the driver connects to WPA2 networks on 2.4 and 5 GHz, roams
between access points, and has reached about 160 Mbit/s receive and
90-100 Mbit/s transmit (5 GHz, HT, 40 MHz). On 2.4 GHz, receive is still
well below `wl` (about 15 against 50 Mbit/s). Not yet supported: VHT
(802.11ac rates, 80 MHz), more than one transmit stream, power save, AP
mode. Broadcom's proprietary `wl` remains the reference.

## Why

- Neither of the open drivers (`b43`, `brcmsmac`/`brcmfmac`) supports the BCM4360.
  `b43` has a stub for the AC-PHY that is marked BROKEN.
- `wl` is unmaintained, closed, and loses the connection when roaming between
  access points.

## Approach

- A **SoftMAC driver on top of mac80211**, written in C, in the style of `b43`
  and `brcmsmac`.
- **Clean-room process.** The hardware behaviour is documented in `docs/spec/`
  in our own words: registers, values, sequences. The driver is written from
  that specification only. No code, decompiler output or binary data from
  Broadcom's driver enters this repository. See [docs/clean-room.md](docs/clean-room.md).

## Layout

| Path | Content |
|---|---|
| `docs/spec/` | Hardware specification (the only input for driver code) |
| `docs/clean-room.md` | Rules for contributions |
| `driver/` | Kernel module (out-of-tree for now) |
| `tools/` | Firmware extractor, mmiotrace decoder |

## Firmware

The chip needs Broadcom's microcode, which cannot be distributed here. Extract
it from your own copy of the `wl` driver:

```sh
tools/bcm4360-fwcutter.py -o firmware
sudo install -Dm644 -t /lib/firmware/bcm4360-open firmware/*.bin
```

See [docs/spec/firmware.md](docs/spec/firmware.md).

## Building

```sh
make -C driver
```

## Using it

Never load the module while `wl` drives the card. To switch (as root):

```sh
rmmod wl
modprobe mac80211
insmod driver/bcm4360.ko
```

The interface appears as a normal mac80211 station device; NetworkManager or
`wpa_supplicant` connect as usual. To go back: `rmmod bcm4360; modprobe wl`.

The defaults are the configuration verified on hardware: HT with 40 MHz
channels and three receive streams, transmit aggregation with RTS/CTS,
hardware transmit power control, and calibration at association. `modinfo
driver/bcm4360.ko` lists all parameters; the ones marked "Debug" are for
development only.

For development, the `stage` parameter stops the bring-up early (see the
comment at the top of `driver/main.c` and
[docs/spec/bring-up.md](docs/spec/bring-up.md)); `tools/hwtest.sh` swaps such
a stage in for `wl` for a few seconds and records the kernel log, and
`tools/sttest.sh` runs a full station test (connect, ping, optional download
and iperf3 test, roaming) and swaps `wl` back.

## License

GPL-2.0-only, see [LICENSE](LICENSE).
