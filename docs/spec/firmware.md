# Firmware

The D11 MAC core runs microcode on its own processor (PSM). The hardware does
not work without it, and the microcode is Broadcom's copyrighted binary.

## What is needed for the BCM4360 (D11 revision 42)

| Image | Size | Use |
|---|---|---|
| Microcode | 43 400 bytes | Uploaded to microcode memory in bring-up phase 7 |
| Initial values | 4 888 bytes | Shared-memory/register defaults written after the microcode |
| Band-specific initial values | 592 bytes | Written on band changes |

The proprietary driver for this chip carries these images. All three were
confirmed byte for byte against the mmiotrace: the microcode upload
(10 850 32-bit words), all 610 initial-values entries and all 73
band-specific entries appear in the trace in image order.

## Initial-values format

A list of 8-byte little-endian entries, terminated by an entry with offset
`0xffff`:

| Bytes | Field |
|---|---|
| 0–1 | D11 register offset |
| 2–3 | access width in bytes (2 or 4) |
| 4–7 | value (for width 2, the low 16 bits) |

Each entry is one write to the D11 core's MMIO registers, in list order.
Offsets stay below `0x1000` and are aligned to their width. The image for
revision 42 does not touch MAC control, the clock register or the DMA
engines; it programs shared memory indirectly (416 of 610 entries go to the
shared-memory control/data registers) and fills the template RAM.

## Policy for this project

- **No firmware in this repository**, not even in encoded form.
- The driver loads the images at runtime with `request_firmware()` from
  `/lib/firmware/bcm4360-open/`.
- Users extract the images from their own copy of Broadcom's driver with an
  extraction tool. This is the approach `b43` has used for years with
  `b43-fwcutter`. The tool itself contains only locations and checksums,
  no firmware.

## Extraction

`tools/bcm4360-fwcutter.py` reads the images from `wlc_hybrid.o_shipped`
(broadcom-wl 6.30.223.271) or an uncompressed `wl.ko` built from it, verifies
their SHA-256 checksums and writes `ucode42.bin`, `initvals42.bin` and
`bsinitvals42.bin`:

```sh
tools/bcm4360-fwcutter.py -o firmware
sudo install -Dm644 -t /lib/firmware/bcm4360-open firmware/*.bin
```

The microcode is uploaded as-is in 32-bit little-endian words (bring-up
phase 7).
