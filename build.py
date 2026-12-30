#!/usr/bin/env python3
"""Build CAOSwifi.device (our fork of wifipi.device, renamed 2026-10-25) without CMake.

Replicates the flags from CMakeLists.txt using bebbo's m68k-amigaos-gcc
directly (CMake is not installed on this machine).  Pass --debug to keep the
D(bug(...)) serial logging active.

devicetree.resource is a git submodule that is NOT checked out here; its
headers (proto/clib/inline devicetree) are header-only (the DT_* calls are
inline macros that dispatch through a runtime-opened resource -- nothing to
link).  They are kept in include/ (generated from devicetree_lib.sfd).

Toolchain: AMIGA_GCC=<install root> (default /d/amiga-gcc-amiga6, an MSYS
path); gcc 6.5.0b, bebbo / AmigaPorts m68k-amigaos-gcc.
"""
import subprocess, sys, shutil, os

def _msys(p):
    """a Windows path (drive letter) as the MSYS bash that runs the compiler wants it: /z/..."""
    p = p.replace(os.sep, "/")
    return "/" + p[0].lower() + p[2:] if len(p) > 1 and p[1] == ":" else p
ROOT  = _msys(os.path.dirname(os.path.abspath(__file__)))
GCC   = os.environ.get("AMIGA_GCC", "/d/amiga-gcc-amiga6")
NDK   = GCC + "/m68k-amigaos/ndk-include"
EMU68 = "include"   # devicetree proto/clib/inline headers

debug = "--debug" in sys.argv

# CMakeLists: -Os -m68040 -Wall -Wextra -Werror -fomit-frame-pointer
# -Werror dropped for the bring-up: GCC 6.5.0b may warn where the author's
# toolchain did not; re-enable once the baseline is clean.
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
    "-Wall -Wextra -Wno-unused-parameter -c"
)

# Project include/ first (its devices/sana2*.h carry the wireless extensions),
# then the devicetree headers, then the NDK.
INCS = f"-I include -I {EMU68} -I {NDK}"

# No git repo here, so synthesise the $VER string CMake/verstring.cmake builds.
# Fork version line (1.x) deliberately deviates from upstream's 0.x numbering.
VERSTRING = "$VER: CAOSwifi 1.15 (23.12.2026)"

# Two build variants:
#   release (default)   -> WIFI_QUIET: D(bug(...)) logging compiled out (silent,
#                          smaller); putch still targets the Emu68 0xDEADBEEF
#                          console for the few bare bug() error paths.
#   --debug / --sashimi -> verbose D() logging, routed through exec RawPutChar so
#                          Sashimi can capture it; output 'wifipi.device.sashimi'.
sashimi = debug or "--sashimi" in sys.argv
OUT = "CAOSwifi.device"
#   --wm               -> DIAGNOSTIC: quiet build with WIFI_NO_AUTOJOIN (upstream
#                          WPA behaviour: sup_wpa=0, no self-join; an external
#                          WirelessManager does the handshake); 'wifipi.device.wm'.
#                          With --sashimi as well: verbose, 'wifipi.device.wm.sashimi'.
#   (--cmdwatch / --cmdwatch-quiet, 30.10.2026, retired in 1.9: every build now
#    times firmware commands out and logs each timeout in the connection log.)
if "--cmdwatch" in sys.argv or "--cmdwatch-quiet" in sys.argv:
    sys.exit("--cmdwatch is retired (1.9): the firmware-command timeout logs every build")
if "--wm" in sys.argv:
    CFLAGS += " -DWIFI_NO_AUTOJOIN"
    if sashimi:
        CFLAGS += " -DWIFI_DEBUG_SASHIMI"
        OUT = "CAOSwifi.device.wm.sashimi"
        print("=== DIAGNOSTIC SASHIMI build (verbose; no self-join, sup_wpa=0; 'wifipi.device.wm.sashimi') ===")
    else:
        CFLAGS += " -DWIFI_QUIET"
        OUT = "CAOSwifi.device.wm"
        print("=== DIAGNOSTIC build (quiet; no self-join, sup_wpa=0; 'wifipi.device.wm') ===")
elif sashimi:
    CFLAGS += " -DWIFI_DEBUG_SASHIMI"
    OUT = "CAOSwifi.device.sashimi"
    print("=== SASHIMI DEBUG build (verbose; putch -> RawPutChar; 'wifipi.device.sashimi') ===")
else:
    CFLAGS += " -DWIFI_QUIET"
    print("=== RELEASE build (quiet; D() logging compiled out) ===")

#   --trace            -> adds WIFI_TRACE (any variant): timestamped control-plane
#                          trace into the RAM connection log, read with wifilog;
#                          output name gets a '.trace' suffix.  Diagnostic only.
#   --trace-serial     -> quiet D() but TRACE lines (incl. init failure markers)
#                          printed via RawPutChar for Sashimi; '.tsash' suffix.
if "--trace-serial" in sys.argv:
    CFLAGS += " -DWIFI_TRACE -DWIFI_TRACE_SERIAL -DWIFI_DEBUG_SASHIMI"
    OUT += ".tsash"
    print(f"=== + TRACE-SERIAL (trace lines -> Sashimi) -> '{OUT}' ===")
elif "--trace" in sys.argv:
    CFLAGS += " -DWIFI_TRACE"
    OUT += ".trace"
    print(f"=== + TRACE (RAM connection-log trace) -> '{OUT}' ===")

#   --fchold           -> EXPERIMENT (2026-10-22): hold data TX while the
#                          firmware's SDPCM flow-control byte is set; '.fc' suffix.
#   --inject-drop      -> TEST (31.10.2026): drop the first bus:rxglom answer per
#                          load, to run the 1.9 timeout/retry path; '.injdrop' suffix.
#   --steplog          -> TEST (23.12.2026), first loads on a Pi 5 / CM5: every step of the start
#                          is appended to SYS:T/cm5w/steps.txt (file closed) before it is
#                          taken; no start if that file cannot be written; '.steplog' suffix.
if "--steplog" in sys.argv:
    CFLAGS += " -DWIFI_STEPLOG"
    OUT += ".steplog"
    print(f"=== + STEPLOG (steps of the start to a file on disk, BCM2712 only) -> '{OUT}' ===")
if "--inject-drop" in sys.argv:
    CFLAGS += " -DWIFI_INJECT_DROP"
    OUT += ".injdrop"
    print(f"=== + INJECT DROP (first bus:rxglom answer thrown away) -> '{OUT}' ===")
for _a in sys.argv:                 # --bw5g=N: retired in 1.10 / mni 1.8 (02.11.2026): the width is
    if _a.startswith("--bw5g="):    # ENV:CAOSwifi/Width5G (20 default, 40, 80) in every build
        sys.exit("--bw5g is retired: set ENV:CAOSwifi/Width5G to 20, 40 or 80 instead")
#   --inject-scandrop  -> TEST (13.11.2026): the final ESCAN_RESULT of every 3rd scan
#                          is ignored, so the 1.11 scan watchdog must answer that
#                          scan; '.scandrop' suffix, id string says TEST.
#   --scan-limit-1s    -> TEST (13.11.2026): scan watchdog limit 1 s, below a normal
#                          scan (4-5 s measured), so every scan is given up while it
#                          runs and its results and final event arrive late;
#                          '.limit1' suffix, id string says TEST.
#   --sem-stress       -> TEST (13.11.2026): the receiver holds the scan semaphore
#                          20 ms longer per ESCAN event and a flush logs when it had
#                          to wait for it; for scanwatch's FLUSH run; '.semstress'.
#   --no-country       -> TEST (13.11.2026): the country in Wireless.prefs is ignored, so
#                          the firmware scans with its default (5 GHz passively); to
#                          time such a scan for the watchdog limit; '.nocountry'.
if "--no-country" in sys.argv:
    CFLAGS += " -DWIFI_TEST_NO_COUNTRY"
    OUT += ".nocountry"
    VERSTRING += " TEST nocountry"
    print(f"=== + NO COUNTRY (prefs country ignored) -> '{OUT}' ===")
if "--sem-stress" in sys.argv:
    CFLAGS += " -DWIFI_SCAN_SEMSTRESS"
    OUT += ".semstress"
    VERSTRING += " TEST semstress"
    print(f"=== + SEM STRESS (scan semaphore held 20 ms per event, flush logs a wait) -> '{OUT}' ===")
if "--inject-scandrop" in sys.argv:
    CFLAGS += " -DWIFI_INJECT_SCANDROP"
    OUT += ".scandrop"
    VERSTRING += " TEST scandrop"
    print(f"=== + INJECT SCANDROP (final event of every 3rd scan ignored) -> '{OUT}' ===")
# 1.12 test switches (06.12.2026), never in a shipped build:
#   --inject-firstjoin  the first join of each Connect() uses a wrong network name
#   --no-firstretry     a failed first join is not retried (the 1.11 behaviour)
#   --no-onlinekick     S2_ONLINE sends no join (the 1.11 behaviour)
#   --inject-nosetssid  the first join's E_SET_SSID result is thrown away (watchdog)
# 1.13 (10.12.2026, BoingTooth/Pi 3A+): every build defines WIFI_KEEP_WLON (WL_ON raised
# only when low, never pulsed at init, not switched off at unload: on the 3A+ the line also
# powers Bluetooth) and WIFI_SDIO_RESET (CMD52 RES, CCCR 0x06 bit 3, before CMD0, as Linux
# sdio_reset(): with the line kept on, a reload needs it).  Tested 10.12.2026 as the TEST
# build F0576AED (A500/Pi 4 reloads, cold + warm; A2000/Pi 3A+ with BoingTooth running).
# Test switches that build the 1.12 behaviour back:
#   --pulse-wlon        WL_ON pulsed at init and switched off at unload (the 1.12 behaviour)
#   --no-sdio-reset     no CMD52 RES before CMD0
if "--pulse-wlon" in sys.argv:
    OUT += ".pulsewlon"
    VERSTRING += " TEST pulsewlon"
    print(f"=== + PULSE WL_ON (1.12 behaviour) -> '{OUT}' ===")
else:
    CFLAGS += " -DWIFI_KEEP_WLON"
if "--no-sdio-reset" in sys.argv:
    OUT += ".nosdioreset"
    VERSTRING += " TEST nosdioreset"
    print(f"=== + NO SDIO RESET -> '{OUT}' ===")
else:
    CFLAGS += " -DWIFI_SDIO_RESET"
for _flag, _def, _suf in (("--inject-firstjoin", "WIFI_INJECT_FIRSTJOIN", "injfirst"),
                          ("--no-firstretry", "WIFI_NO_FIRSTRETRY", "noretry"),
                          ("--no-onlinekick", "WIFI_NO_ONLINEKICK", "nokick"),
                          ("--inject-nosetssid", "WIFI_INJECT_NOSETSSID", "nosetssid")):
    if _flag in sys.argv:
        CFLAGS += f" -D{_def}"
        OUT += f".{_suf}"
        VERSTRING += f" TEST {_suf}"
        print(f"=== + {_def} -> '{OUT}' ===")
if "--scan-limit-1s" in sys.argv:
    CFLAGS += " -DWIFI_SCAN_LIMIT_SECS=1"
    OUT += ".limit1"
    VERSTRING += " TEST limit1"
    print(f"=== + SCAN LIMIT 1 s (every scan is given up mid-flight) -> '{OUT}' ===")
if "--fchold" in sys.argv:
    CFLAGS += " -DWIFI_FC_HOLD"
    OUT += ".fc"
    print(f"=== + FC HOLD (honour SDPCM flow control) -> '{OUT}' ===")

# Link order: start.c first (defines _start entry), end.c last.
SOURCES = [
    ("src/start.c",     "obj/start.o"),
    ("src/device.c",    "obj/device.o"),
    ("src/init.c",      "obj/init.o"),
    ("src/mbox.c",      "obj/mbox.o"),
    ("src/sdio.c",      "obj/sdio.o"),
    ("src/wifipi.c",    "obj/wifipi.o"),
    ("src/packet.c",    "obj/packet.o"),
    ("src/d11.c",       "obj/d11.o"),
    ("src/unit.c",      "obj/unit.o"),
    ("src/wifi_connect.c", "obj/wifi_connect.o"),
    ("src/findtoken.c", "obj/findtoken.o"),
    ("src/end.c",       "obj/end.o"),
]

CC = GCC + "/bin/m68k-amigaos-gcc"

lines = [
    "set -e",
    "export TMPDIR=/tmp",
    f"cd {ROOT}",
    "mkdir -p obj",
]

# Escape '$' so bash -c does not treat "$VER" as a shell variable (the AmigaOS
# Version command requires the literal "$VER: " prefix to be present).
VER_DEF = VERSTRING.replace("$", r"\$")
for src, obj in SOURCES:
    lines.append(f'{CC} {CFLAGS} {INCS} -DVERSION_STRING="\\"{VER_DEF}\\"" {src} -o {obj}')

obj_list = " ".join(obj for _, obj in SOURCES)
# CMakeLists link: -s -ffreestanding -nostdlib -nostartfiles -Wl,-e,__start ; libs: amiga
lines.append(
    f"{CC} -m68040 -ffreestanding -nostdlib -nostartfiles -s "
    f"-Wl,-e,__start -Wl,--no-gc-sections "
    f"{obj_list} -lamiga -o {OUT}"
)
lines.append(f"ls -l {OUT}")

script = "\n".join(lines)
MSYS2_BASH = r"D:\msys64\usr\bin\bash.exe"
bash_exe = MSYS2_BASH if os.path.exists(MSYS2_BASH) else "bash"
r = subprocess.run([bash_exe, "-c", script])
sys.exit(r.returncode)
