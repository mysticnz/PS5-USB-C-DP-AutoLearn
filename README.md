# PS5 USB-C DisplayPort Auto-Learn

Use the PS5 front USB-C port as a DisplayPort output with ordinary USB-C
display adapters, without hunting down the adapter's USB-PD identity.

Fork of [Los-Santos-Online/PS5-USB-C-to-DP](https://github.com/Los-Santos-Online/PS5-USB-C-to-DP)
by coldreactor64 (MIT), with auto-learn added.

## Why

Upstream needs the adapter's USB-PD vendor/product ID in
`/data/ps5-usbc-dp.conf`, found with a Mac script. The PS5 cannot read that
identity itself, but its USB-C controller accepts a whole product range per
vendor, so only the vendor ID matters, and it can be probed.

## How auto-learn works

With no config file present, the payload:

1. Notifies "Connect the USB-C display adapter now" and waits up to 3 minutes.
2. Probes 20 candidate PD vendor IDs in batches of five (the controller
   allows five custom entries), forcing renegotiation per trial so a link
   can only be credited to that batch.
3. Binary-searches a matching batch down to one vendor.
4. Saves `VID:0000-ffff` to `/data/ps5-usbc-dp.conf` and switches the
   display output to USB-C, monitoring the link like upstream.

Later runs use the saved config directly. The controller list clears on full
shutdown, so re-run the payload after shutdown. Keep HDMI plugged in for
recovery. Unplug storage/accessories from the front port before first setup.

The config parser also accepts range lines (`abcd:0000-ffff`) alongside
upstream exact `VID:PID` lines.

## Firmware

Upstream pinned one exact USB-C controller (EMC) version from firmware
11.60. This fork logs the actual EMC version to `/data/ps5-usbc-dp.log` and
accepts any readable version, keeping the other startup/port/HDMI safety
checks. **Confirmed working on firmware 13.60.**

## Build

Needs the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) and LLVM:

```sh
make PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
# output: build/ps5-usbc-dp.elf
```

## Report

`/data/ps5-usbc-dp.log` records each trial and the `learned_vendor=` result.
If no candidate matches, your adapter's PD vendor is not in the probe list;
open an issue with the log and adapter model.

## Known limitation: RayNeo Air 4 Pro direct plug

The RayNeo Air 4 Pro does not work plugged directly into the PS5 front
USB-C port. Checked on a Mac with `ioreg`, the glasses report USB-PD
SOP identity vendor 0, product 0, so there is no vendor ID for the PS5
controller allowlist to match, and auto-learn can never learn them.

Workaround: put a USB-C hub or adapter the payload can learn between
the PS5 and the glasses, or use RayNeo's HDMI-to-glasses adapter fed
from a learned USB-C to HDMI adapter.

## Credits

- Original payload: coldreactor64 / Los Santos Online
- Probe vendor list adapted from ps5-linux USB-C DP documentation
- Auto-learn fork prepared with Bro for MysticNZ
