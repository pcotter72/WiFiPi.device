wifipi-stats - live statistics for CAOSwifi.device
==================================================

A small ListBrowser window showing CAOSwifi.device link and traffic stats,
refreshed every couple of seconds.  It opens the device as an additional
shared user via OpenDevice(), so the interface should already be loaded and
online (i.e. Miami has it up).

Displayed
---------
  MAC address
  --- Link ---
    RSSI / Noise / SNR (dBm)        from S2_GETSPECIALSTATS (this fork)
    TX rate (Mbps)
  --- Traffic ---
    Packets RX / TX, packet rate    from S2_GETGLOBALSTATS
  --- Errors ---
    Bad data / Overruns / Unknown types

If the driver predates S2_GETSPECIALSTATS the Link values read 0.

Usage
-----
    wifipi-stats [device] [seconds]

  device   SANA-II device to open (default "CAOSwifi.device"; pass
           "wifipi.device" for the upstream driver).  Because the
           query path is generic SANA-II, it also works on other devices for
           the global-stats rows (e.g. "wifipi-stats genet.device").
  seconds  refresh interval, 1..60 (default 2).

The numeric argument is taken as the interval; a non-numeric argument is taken
as the device name, so order does not matter:
    wifipi-stats 3
    wifipi-stats CAOSwifi.device 5

Requirements
------------
  - listbrowser.gadget (ReAction, part of AmigaOS 3.2)
  - the target SANA-II device loaded and online.  Since 1.2 the tool opens
    a driver only when it is already loaded (by the file part of the name,
    which must equal the driver's own name, in exact case); it never loads
    one from disk.
    With the default target and the native MNI driver active, it shows the
    MNI driver's statistics instead.  An explicitly named driver is opened
    only if it is loaded; the tool never loads one.

Building
--------
    python build.py
  or directly (bebbo m68k-amigaos-gcc):
    m68k-amigaos-gcc -m68040 -Os -noixemul -Wall -I ../include \
        -I <ndk-include> -c wifipi-stats.c -o wifipi-stats.o
    m68k-amigaos-gcc -m68040 -noixemul wifipi-stats.o -o wifipi-stats

The SANA-II headers (devices/sana2.h, sana2specialstats.h) come from the
project ../include directory, not the NDK.  The special-stat record ids
(S2SS_WIFI_RSSI/NOISE/RATE/CHANNEL) must match those in the device (src/unit.c).

Part of CAOSwifi.device, a fork of Michal Schulz's WiFiPi.device (MPL-2.0).
See ../FORK.md.  The two other tools in this directory, wifilog (connection
log daemon) and wifipi-scan (network scan), are described in CHANGELOG.txt.
