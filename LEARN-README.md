# PS5 USB-C DP auto-learn ELF

Fork of Los-Santos-Online/PS5-USB-C-to-DP (MIT). No adapter ID hunting.

## Use
1. Keep HDMI plugged in for recovery. Unplug storage/accessories from front USB-C.
2. Plug the USB-C display adapter + monitor into the front port.
3. Make sure /data/ps5-usbc-dp.conf does NOT exist (delete/rename an old one).
4. Send ps5-usbc-dp-learn.elf with your payload loader.
5. It probes candidate PD vendor IDs in batches, binary-searches the match,
   saves VID:0000-ffff to /data/ps5-usbc-dp.conf, then switches to USB-C.
6. Later runs use the saved config directly. Re-run after full shutdown.

Report: /data/ps5-usbc-dp.log (learned_vendor= line is the result).

## Notes
- Upstream code was exercised on firmware 11.60 and checks an exact USB-C
  controller version; other firmware may stop with unsupported_controller.
- If no candidate matches, the adapter's PD vendor is not in the probe list;
  send the log and the adapter model and it can be added.
- Config parser also accepts range lines: abcd:0000-ffff
