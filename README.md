# AirPrint server for a Samsung M2070 on an Arduino GIGA R1

Print and scan over Wi-Fi with a USB-only Samsung Xpress M2070, tested from an
iPhone and a Mac.

## Screenshots

The printer added on macOS (driverless, no Samsung driver):

<img src="images/macos-printer.png" alt="macOS printer settings showing M2070 AirPrint, idle, IPP Everywhere" width="420">

Scanning over the network with Image Capture:

<img src="images/macos-scan.png" alt="Image Capture previewing a scanned test page from the m2070 scanner" width="720">

## Hardware

Developed and tested on:

| Item | Used |
|---|---|
| Board | Arduino GIGA R1 WiFi (STM32H747XI, Cortex-M7 core) |
| Zephyr board target | `arduino_giga_r1/stm32h747xx/m7` |
| Wi-Fi | On-board Murata 1DX (CYW4343W), 2.4 GHz, WPA2 |
| Memory | App in internal flash, scan buffers in the on-board SDRAM |
| Debug probe | SEGGER J-Link EDU Mini on the SWD (JTAG) header |
| Host computer | macOS, Zephyr SDK 1.0.1 |

- Arduino GIGA R1 WiFi with its antenna, powered over USB-C
- Samsung Xpress M2070 (USB ID `04e8:3469`) connected to the GIGA's USB-A port.
  Never connect that port to a computer, it supplies 5 V.
- The Arduino bootloader has to be in place: the app starts at `0x08040000`

Other printers are untested. Printing needs a printer that understands URF,
scanning only works with the USB ID above.

## Setup

Zephyr needs the changes in `zephyr_patches`: USB host support for the
STM32H747 (`uhc_dwc2`) and DNS-SD service subtypes. They apply to Zephyr commit
`add26c03d61`. With the [Zephyr SDK and tools](https://docs.zephyrproject.org/latest/develop/getting_started/index.html)
installed, create a workspace (set `APP` to the folder of this repository):

    APP=$HOME/m2070-server
    west init zephyrproject && cd zephyrproject
    git -C zephyr checkout add26c03d61f469481fefca6256da82a3aff831a
    west update
    west packages pip --install
    west blobs fetch hal_infineon
    git -C zephyr am $APP/zephyr_patches/*.patch

Then add your Wi-Fi, build and flash:

    cp $APP/server/private.conf.example $APP/server/private.conf   # your Wi-Fi
    export ZEPHYR_BASE=$PWD/zephyr
    $APP/scripts/flash.sh

`scripts/flash.sh` builds into `build/` and flashes with a J-Link. Without a
probe, double tap RESET to enter the Arduino bootloader and run
`RUNNER=dfu-util $APP/scripts/flash.sh` (not tested with this app).

The board configuration is in
[`server/boards`](server/boards/arduino_giga_r1_stm32h747xx_m7.overlay): USB host
on the USB-A port (OTG_HS with its full-speed PHY, PB14/PB15), its 5 V switch
(PA15), the USB-C device port off. It is applied automatically.

## Debugging

The log goes to J-Link RTT.

    $APP/scripts/flash.sh debug    # build with server/debug.conf and flash
    $APP/scripts/rtt.sh            # show the log, Ctrl+C to stop

The debug build keeps the CPU awake, so the probe can attach to the running
board. With the normal build, attaching a J-Link resets it. Source level
debugging: `west debug -d $APP/build -r jlink` from `$ZEPHYR_BASE` (not tested).

## Use

Wait up to a minute after power up, the first Wi-Fi attempt often fails.

| Task | How |
|---|---|
| Print from iPhone, iPad or Mac | Select the printer `m2070` (AirPrint) |
| Scan on a Mac | Image Capture, scanner `m2070`: color, 150 or 300 dpi, JPEG |
| Print with a vendor driver | Raw TCP port 9100 (PJL or URF data) |
| Last jobs and scanner info | `http://m2070.local:631/` |

Not supported: Android and Windows driverless printing, two-sided, PDF or
grayscale scans. Windows is untested. There is no password or encryption: use
it on a trusted network only.

## Content

| Folder | Content |
|---|---|
| `server` | The print and scan server |
| `scripts` | Build and flash, show the log |
| `zephyr_patches` | Changes to Zephyr, apply them as shown above |
| `usb_host_test` | USB host bring-up and large page test (button BOOT0) |
| `mac_test` | Settings of the AirPrint test on a Mac, URF test page generator |

Host tests: `python3 server/tests/check_ipp.py` (macOS, uses `ipptool`),
`python3 server/tests/check_job.py`,
`python3 server/tests/check_jpeg_merge.py` (needs Pillow) and
`python3 usb_host_test/tests/check_urf.py`.

## License

Apache-2.0 (see `LICENSE`), including the Zephyr patches, with one exception:

`server/src/scanner.c` is GPL-2.0-or-later (see `LICENSES/GPL-2.0.txt`). It is
partly derived from the `xerox_mfp` backend of the
[SANE project](https://sane-project.org); its authors are named in the file.

A firmware image that includes `scanner.c` is a combined work: if you
distribute it, the GPL applies to it. As Apache-2.0 is not compatible with
GPL version 2, that means GPL version 3 or later. The image also contains the
closed Infineon Wi-Fi firmware, which has its own license and may not be
distributable together with GPL code, and your Wi-Fi password. Share the
source, not built images.

This project is not affiliated with or endorsed by Samsung, HP, Apple or
Arduino. Their names are used to describe compatibility. There is no warranty.
