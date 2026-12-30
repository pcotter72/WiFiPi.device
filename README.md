# CAOSwifi.device

A SANA-II network driver for the Raspberry Pi onboard Broadcom CYW43xx SDIO
Wi-Fi (Pi 3 / 4 / CM4 / CM5 / Zero 2 W) on Amigas with a PiStorm running Emu68.
It works with any SANA-II TCP/IP stack; tested with lwip-amiga, Roadshow 1.15
and Miami Deluxe.

This is the CaffeineOS fork of Michal Schulz's
[WiFiPi.device](https://github.com/michalsc/WiFiPi.device), forked at commit
`1752e4f`. Up to 1.6 it was released as WiFiPi.device; since 1.7 it is called
CAOSwifi.device so that it can be installed next to the upstream
`wifipi.device`. The fork's version line (1.x) is separate from upstream's 0.x.
All credit for the core driver goes to Michal Schulz; the code is derived in
part from OpenBSD's `bwfm(4)`, and the receive/transmit speed work of 1.6 is
ported from [Tinic Uro's fork](https://github.com/tinic/WiFiPi.device).
[FORK.md](FORK.md) says what came from where.

## Branches and tags

| | |
|---|---|
| `caoswifi` (default) | the fork |
| `main` | upstream, unchanged |
| tag `caoswifi-1.15` | **CAOSwifi.device 1.15 (23.12.2026), the newest driver** |
| tag `caoswifi-1.13` | CAOSwifi.device 1.13 (10.12.2026) |
| tag `caoswifi-1.12` | CAOSwifi.device 1.12 (06.12.2026) |
| tag `caoswifi-1.11-draft` | 1.11, a draft, **not released** (open points at the top of [CHANGELOG.txt](CHANGELOG.txt)) |
| tag `caoswifi-1.10` | CAOSwifi.device 1.10 (02.11.2026) |

## What the fork adds

- WPA / WPA2-PSK through the firmware's internal supplicant: no separate
  WirelessManager is needed.
- Configuration from `ENV:Sys/Wireless.prefs` (wpa_supplicant style: SSID,
  passphrase or 64-hex-digit PMK, `key_mgmt`, regulatory `country`).
- Automatic reconnect: after the access point drops, the driver rejoins by
  itself (after 2 s, 5 s, then every 10 s) until the network is back, without
  reporting the drop to the stack; never after a wrong password.
- Network scanning (`S2_GETNETWORKS`, both bands).
- `S2_GETSPECIALSTATS`: RSSI, noise, TX rate and channel.
- A connection-event log with plain-language connect traces and
  wrong-password diagnosis.
- Faster receive and transmit (1.6, from Tinic Uro's fork).
- SDIO card init that follows the SDIO protocol (CMD5 repeated until the chip
  is ready), so a reload of the driver and a cold boot on a Pi 3 work; a failed
  init returns `IOERR_OPENFAIL`.
- `S2EVENT_CONNECT` only once the join is complete: link up, WPA keys
  installed, join-complete event (1.8).
- Firmware commands time out after 2.5 s instead of hanging the caller, and
  the bring-up recovers from a lost answer (1.9).
- 5 GHz channels are 20 MHz wide by default; `ENV:CAOSwifi/Width5G` = `40` or
  `80` widens them (1.10).
- A first connection that fails is tried again (after 2 s, 5 s, then every
  10 s); the stack's `S2_ONLINE` starts a join; scan and join take turns
  (1.12).
- Bluetooth keeps running on the Pi 3A+ (1.13): its power line `BT_WL_ON` also
  feeds Bluetooth, so the driver only switches it on, never off, and resets the
  Wi-Fi card by an SDIO CMD52 reset (as Linux does) instead of a power pulse.
- Compute Module 5 (1.15): the driver finds the Wi-Fi host through the nodes that
  Emu68 puts into the device tree for the BCM2712. The Raspberry Pi 5 has the
  same chip and is accepted too, but has not been tested.
- The driver decides from the device tree whether it knows the board before it
  touches any hardware, and refuses an unknown one (1.14).
- Pi Zero W entry in the firmware table.

## Tested with 1.15

The released file, on Amigas with a PiStorm (Emu68):

| Board | What ran |
|---|---|
| Compute Module 5 (Amiga 1200, Emu68 26.0) | start with Wi-Fi, switching between cable and Wi-Fi, unload and reload; scan with an earlier Emu68 build |
| Compute Module 4 (Amiga 600) | start with Wi-Fi, unload and reload, 10 MB copied each way and compared |
| Pi 4 B (Amiga 500) | load, scan, join, Internet, unload |
| Pi 3 A+ (Amiga 2000) | start with Wi-Fi, unload and reload, 10 MB copied each way and compared |

Not tested with 1.15: Raspberry Pi 5, Pi 3 B, 3 B+, Zero W and Zero 2 W; the top
speed; long running times; a start with no known network in reach. WPA3 is not
supported.

The full history is in [CHANGELOG.txt](CHANGELOG.txt).

## Requirements

- An Amiga with a PiStorm and Emu68 (the driver uses `devicetree.resource`). On a
  Compute Module 5 the driver was tested with Emu68 26.0.
- The Broadcom firmware, CLM blob and NVRAM file for the Pi model, in
  [firmware/](firmware/). The 43455 firmware (Pi 3A+/3B+/4/CM4) is
  deliberately kept at 7.45.234: newer Raspberry Pi OS builds lack the
  firmware-internal supplicant this driver needs. Do not replace it.
- AmigaOS 3.x.

## Installing and configuring

1. Copy `CAOSwifi.device` to `DEVS:Networks/` and the files of
   [firmware/](firmware/) to `DEVS:Firmware/`.
2. Put the network into `ENV:Sys/Wireless.prefs` (and `ENVARC:Sys/` to keep
   it), for example:

   ```
   country=DE
   network={
       ssid="MyNetwork"
       psk="my passphrase"
       key_mgmt=WPA-PSK
   }
   ```

3. Point the TCP/IP stack at `CAOSwifi.device`, unit 0.
4. Optional, 5 GHz channel width: `MakeDir ENVARC:CAOSwifi ENV:CAOSwifi`,
   then `SetEnv SAVE CAOSwifi/Width5G 80`, then restart the network.

For the external antenna of a CM4 see [WiFi.md](WiFi.md); on a CM5 the same line
`dtparam=ant2` in `config.txt` is used.

## Building

[build.py](build.py) builds the driver without CMake, with bebbo's / AmigaPorts'
`m68k-amigaos-gcc` 6.5.0b, from an MSYS bash on Windows:

```
AMIGA_GCC=/d/amiga-gcc-amiga6 python build.py           # CAOSwifi.device (release, quiet)
AMIGA_GCC=/d/amiga-gcc-amiga6 python build.py --sashimi # verbose build for Sashimi
cd tools && python build.py                              # wifipi-stats, wifipi-scan, wifilog
```

`AMIGA_GCC` is the toolchain's install root (default `/d/amiga-gcc-amiga6`).
Built this way, each tag gives its released binary byte for byte:
`caoswifi-1.15` 52528 bytes, CRC32 `632C6976`; `caoswifi-1.13` 49204 bytes,
CRC32 `C094DBF7`; `caoswifi-1.12` 49032 bytes,
`B41DE6A3`; `caoswifi-1.10` 45580 bytes, `A65291FC`. The devicetree headers the build needs are in
`include/`, so the `devicetree.resource` submodule does not have to be checked
out. `CMakeLists.txt` is upstream's and is not used by this fork.

## Tools

In [tools/](tools/), see [tools/README.txt](tools/README.txt):

- `wifipi-stats`: a small window with link and traffic statistics.
- `wifipi-scan`: lists the networks in range.
- `wifilog`: a daemon that writes the driver's connection log.

## CAOSwifi.mni (Miami / MiamiDx)

In [mni/](mni/): a native Miami Native Interface (MNI) driver for the same
Wi-Fi chip, used by Miami and MiamiDx in place of the SANA-II device. It
compiles this repository's transport sources (`src/sdio.c`, `init.c`,
`packet.c` and the others) with `-DWIFI_MNI`, so the chip, firmware and SDIO
code is the device's. Build with `python mni/build.py` (same toolchain as
above, `AMIGA_GCC` to point at it). History in
[mni/CHANGELOG.txt](mni/CHANGELOG.txt).

Version 1.9 is a candidate, not a release. It has the same WL_ON and SDIO
reset change as CAOSwifi.device 1.13, and passed a first MiamiDx test on an
Amiga 500 with a PiStorm (Emu68), Pi 4 B. The tested binary (50504 bytes, CRC32
FBB19850) is built from commit `b65b6b0`. With the sources of 1.15 the driver
still compiles, but that build has not been tested, and it does not support the
Compute Module 5.

## License

[Mozilla Public License 2.0](LICENSE), like upstream. The original copyright
notices are kept; the fork's additions are released under the same license.
Some files carry their own notice (ISC, from OpenBSD's `bwfm(4)`, and others).
The Wi-Fi firmware in [firmware/](firmware/) is not under the MPL: see
[firmware/README.txt](firmware/README.txt).
