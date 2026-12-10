# Firmware

The D11 MAC core runs microcode on its own processor (PSM). The hardware does
not work without it, and the microcode is Broadcom's copyrighted binary.

## What is needed for the BCM4360 (D11 revision 42)

| Image | Size | Use |
|---|---|---|
| Microcode | 43 400 bytes | Uploaded to microcode memory in bring-up phase 7 |
| Initial values | 4 888 bytes | Shared-memory/register defaults written after the microcode |
| Band-specific initial values | 592 bytes | Written on band changes |

The proprietary driver for this chip carries these images. The microcode
size was confirmed by the trace (10 850 32-bit words). Which initial-values
images belong to D11 revision 42, and their sizes, are inferred from the
image names in the driver and not yet confirmed.

## Policy for this project

- **No firmware in this repository**, not even in encoded form.
- The driver loads the images at runtime with `request_firmware()` from
  `/lib/firmware/bcm4360-open/`.
- Users extract the images from their own copy of Broadcom's driver with an
  extraction tool. This is the approach `b43` has used for years with
  `b43-fwcutter`. The tool itself contains only locations and checksums,
  no firmware.

## Todo

- Format of the initial-values images (entry layout).
- Extraction tool (`tools/`), with checksums of the supported driver
  version (broadcom-wl 6.30.223.271).
