#!/usr/bin/env python3
"""Build wifipi.mni — pass --debug for Kprintf + transport logging.

The MNI front-end (src/) is compiled together with the WiFiPi SDIO transport
sources from the wifipi.device tree, built with -DWIFI_MNI so init.c skips the
SANA-II unit task.  The emu68/debug.h (Kprintf) header is shared from genet.mni.
"""
import subprocess, sys, os

# Layout: this folder (mni/) sits in the CAOSwifi.device repository; the transport
# sources and headers come from its parent folder (src/, include/).
# Toolchain: AMIGA_GCC=<install root> (default D:/amiga-gcc-amiga6); gcc 6.5.0b.
HERE   = os.path.dirname(os.path.abspath(__file__)).replace(os.sep, "/")


def _msys(p):
    """a Windows path (drive letter) as the MSYS bash wants it: /z/..."""
    return "/" + p[0].lower() + p[2:] if len(p) > 1 and p[1] == ":" else p


ROOT   = _msys(HERE)                                # bash cd target
# gcc-facing paths use Windows style: MSYS2 converts -I args but not the bare
# source-file argument, so pass drive-letter paths gcc understands natively.
DEV    = os.path.dirname(HERE)                      # the CAOSwifi.device tree
GCCDIR = os.environ.get("AMIGA_GCC", "D:/amiga-gcc-amiga6").replace(os.sep, "/")
NDK    = GCCDIR + "/m68k-amigaos/ndk-include"
EMU68  = HERE + "/include"                          # provides emu68/debug.h (Emu68, MPL-2.0 OR GPL-2.0+)
DTREE  = DEV + "/include"                           # provides proto/devicetree, common/compiler

debug = "--debug" in sys.argv

CFLAGS = (
    # -fno-peephole2 is REQUIRED with BOTH gcc 6.5.0b installs (2026-10-20).
    # bebbo's 250215183648 build (D:/amiga-gcc) merges a UWORD=0 store and the
    # ULONG=0 store 2 bytes after it into one clr.l, low word never cleared
    # (verified with scratchpad/peep.c 17.10.2026). The AmigaPorts amiga6 build
    # 20260819 (D:/amiga-gcc-amiga6, used here) fixes that one but has another,
    # found in Magellan 1.33: it deletes the ext.l that sign-extends a short
    # array index and indexes with the .l register, so the index carries the
    # stale upper word. A passing test kit does not prove the pass stayed
    # harmless, so the flag stays at every -O level.
    "-m68040 -Os -fno-peephole2 -fomit-frame-pointer "
    "-noixemul -nostdlib -nostartfiles "
    "-fno-common -Wall -Wextra -Wno-unused-parameter "
    "-DWIFI_MNI -c"
)
# 1.9 (10.12.2026), as CAOSwifi.device 1.13: WL_ON (expander GPIO 1, on the Pi 3A+ also
# the Bluetooth power) is only raised, never pulsed or dropped (init.c, mni_glue.c), and
# the card is reset by CMD52 CCCR RES before CMD0 (sdio.c).  Test switches build the
# old behaviour under another name: --pulse-wlon, --no-sdio-reset.
_sfx = ""
if "--pulse-wlon" in sys.argv:
    _sfx += ".pulsewlon"
else:
    CFLAGS += " -DWIFI_KEEP_WLON"
if "--no-sdio-reset" in sys.argv:
    _sfx += ".nosdioreset"
else:
    CFLAGS += " -DWIFI_SDIO_RESET"
INCS = (f"-I include -I {DEV}/src -I {DEV}/include "
        f"-I {EMU68} -I {DTREE} -I {NDK}")

OUT = "CAOSwifi.mni"
if debug:
    # Kprintf on; transport D() on; route the transport's putch through exec
    # RawPutChar (WIFI_DEBUG_SASHIMI) so Sashimi captures the chip_init / glue
    # logs too (default putch -> 0xDEADBEEF is the Emu68 console, not Sashimi).
    CFLAGS += " -DDEBUG -DWIFI_DEBUG_SASHIMI"
    OUT = "CAOSwifi.mni.debug"
    print("=== DEBUG build (Kprintf + transport via Sashimi) -> CAOSwifi.mni.debug ===")
else:
    CFLAGS += " -DWIFI_QUIET"            # transport D() compiled out
    print("=== RELEASE build -> CAOSwifi.mni ===")
OUT += _sfx
if _sfx:
    print(f"=== TEST build ({_sfx[1:]}) -> {OUT} ===")
# --inject-drop: TEST only (31.10.2026, as CAOSwifi.device build.py): the first
# bus:rxglom answer of each load is thrown away, so the 1.7 timeout + glom-framed
# resend has to recover from it.  Output gets an '.injdrop' suffix; never ship it.
for _a in sys.argv:                 # --bw5g=N: retired in 1.10 / mni 1.8 (02.11.2026): the width is
    if _a.startswith("--bw5g="):    # ENV:CAOSwifi/Width5G (20 default, 40, 80) in every build
        sys.exit("--bw5g is retired: set ENV:CAOSwifi/Width5G to 20, 40 or 80 instead")
if "--inject-drop" in sys.argv:
    CFLAGS += " -DWIFI_INJECT_DROP"
    OUT += ".injdrop"
    print(f"=== + INJECT DROP (first bus:rxglom answer thrown away) -> {OUT} ===")

# MNI front-end (library first for the resident tag, end last).
MNI_SRC = [
    ("src/library.c",    "obj/library.o"),
    ("src/mni_config.c", "obj/mni_config.o"),
    ("src/mni_glue.c",   "obj/mni_glue.o"),
]
# WiFiPi transport (from the device tree).  NOT unit.c/device.c/start.c (SANA-II).
DEV_SRC = [
    (f"{DEV}/src/sdio.c",        "obj/sdio.o"),
    (f"{DEV}/src/mbox.c",        "obj/mbox.o"),
    (f"{DEV}/src/wifipi.c",      "obj/wifipi.o"),
    (f"{DEV}/src/init.c",        "obj/init.o"),
    (f"{DEV}/src/packet.c",      "obj/packet.o"),
    (f"{DEV}/src/d11.c",         "obj/d11.o"),
    (f"{DEV}/src/wifi_connect.c","obj/wifi_connect.o"),
    (f"{DEV}/src/findtoken.c",   "obj/findtoken.o"),
]
END_SRC = [("src/end.c", "obj/end.o")]
SOURCES = MNI_SRC + DEV_SRC + END_SRC

CC = _msys(GCCDIR) + "/bin/m68k-amigaos-gcc"

lines = ["set -e", "export TMPDIR=/tmp", f"cd {ROOT}", "mkdir -p obj"]
for src, obj in SOURCES:
    lines.append(f"{CC} {CFLAGS} {INCS} {src} -o {obj}")

obj_list = " ".join(obj for _, obj in SOURCES)
lines.append(
    f"{CC} -m68040 -noixemul -nostdlib -nostartfiles -Wl,--no-gc-sections "
    f"{obj_list} -lamiga -o {OUT}"
)
lines.append(f"ls -l {OUT}")

script = "\n".join(lines)
MSYS2_BASH = r"D:\msys64\usr\bin\bash.exe"
bash_exe = MSYS2_BASH if os.path.exists(MSYS2_BASH) else "bash"
sys.exit(subprocess.run([bash_exe, "-c", script]).returncode)
