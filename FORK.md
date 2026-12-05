# WiFiPi.device — fork notes

This is a **fork** of Michal Schulz's `WiFiPi.device`, the Broadcom FullMAC
(CYW43xx) SDIO Wi-Fi driver for Emu68 / PiStorm on AmigaOS.

## Attribution

- **Original author:** Michal Schulz `<michal.schulz@gmx.de>`
- **Upstream project:** https://github.com/michalsc/WiFiPi.device
- **Forked from commit:** `1752e4fe7278f06e1a9319fbdf6f2d51c7a9db0f`
  (https://github.com/michalsc/WiFiPi.device/tree/1752e4fe7278f06e1a9319fbdf6f2d51c7a9db0f)
- **License:** Mozilla Public License, v. 2.0 (unchanged from upstream).
  See http://mozilla.org/MPL/2.0/. The original copyright and license are
  retained; the additions below are released under the same MPL-2.0.

All credit for the core driver — SDIO bus, chip/firmware bring-up, the BCDC /
iovar packet layer, the d11 chanspec code and the SANA-II framework — belongs
to Michal Schulz. The codebase is derived in part from OpenBSD's `bwfm(4)`.

The receive/transmit speed work in 1.6 (receive drain loop, the card-line
poller with its 200 us write trigger, the three-step receiver tick, the SDIO
controller wait by register read, and the both-band escan parameters with
end-by-status) is ported from **Tinic Uro**'s MPL-2.0 fork of the same
upstream, https://github.com/tinic/WiFiPi.device (branch `maint/beta4`,
commits b3a4653, 7f98752, 1df41b3, f97a098, 9e32d7d, 4695bf8, 5495b4e,
87c34de), the driver behind AmiNetXDuo's `anxwifipi.device`.  The design and
the measurements quoted in the code comments are his.

## What this fork adds (version 1.x)

The fork's `1.x` version line deliberately deviates from upstream's `0.x` so the
two never collide.

- **Prefs-driven configuration.** Reads `ENV:SYS/Wireless.prefs` (wpa_supplicant
  style). The parser (previously `#if 0`) is re-enabled and extended:
  `key_mgmt=` accepts `NONE` / `WPA-PSK` / `WPA2-PSK` / `SAE`; a top-level
  `country=` line; `#` comments; and `psk=` as either a quoted ASCII passphrase
  or an unquoted 64-hex-digit PMK.
- **WPA2-PSK via the firmware's internal supplicant.** `sup_wpa=1` +
  `BRCMF_C_SET_WSEC_PMK` (passphrase or raw PMK). The firmware runs the 4-way
  handshake itself, so **no external WirelessManager is required**.
- **Regulatory / country selection.** Sets the `country` iovar after the CLM
  upload (optional; defaults to the firmware/NVRAM locale).
- **5 GHz channel width (1.10).** 20 MHz by default (`bw_cap` for the 5 GHz
  band, set during bring-up); `ENV:CAOSwifi/Width5G` = `20` / `40` / `80`
  widens it (`MakeDir ENVARC:CAOSwifi` first).  Measured 01./02.11.2026 on a
  CM4 and a Pi 3A+: an 80 MHz link on channels 36-48 ran the Amiga's upload at
  0.4-1.8 MB/s for hours, 20 MHz at 2.6-2.7 MB/s on both.  Details in
  CHANGELOG.txt.
- **Firmware pinned to 43455 7.45.234.** Checked 2026-10-27: every other blob
  (43430 7.45.98, 43436/43436s, 43456 7.84.17.1, the 43455 CLM blob, all NVRAM
  .txt) is byte-identical to Raspberry Pi OS bookworm.  Pi OS's newer 43455
  build 7.45.265 lacks `idsup-idauth` (firmware-internal supplicant; it has
  `extsae` instead of `sae`) since Linux uses wpa_supplicant on the host.  This
  driver's WPA runs inside the firmware, so cyfmac43455-sdio.bin stays at
  7.45.234 (the linux-firmware release).  Do not swap in a Pi OS blob.
- **`S2_GETSPECIALSTATS`.** Exposes RSSI, noise, TX rate and operating channel
  to SANA-II clients.
- **Pi Zero W support.** Added the missing `raspberrypi,model-zero-w`
  firmware-matrix entry.
- **`wifipi-stats`** (`tools/`): a small ReAction stats viewer (MAC, channel /
  frequency, RSSI / noise / SNR / rate, traffic, errors).
- **Build / tooling.** A CMake-free `build.py`; a quiet release vs. a verbose
  Sashimi-capturable debug build (gated `D()` logging, `putch` routed through
  `RawPutChar`).

## Status

Hardware-validated on a CYW43455 (Pi 4 / CM4): WPA2-PSK association with no
WirelessManager, DHCP, and real traffic (ping, FTP, Samba, web). See the build
instructions in `build.py` and the tool in `tools/`.
