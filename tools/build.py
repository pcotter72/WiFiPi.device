#!/usr/bin/env python3
"""Build the wifipi.device tools: wifipi-stats (GUI) and wifipi-scan (CLI)."""
import subprocess, sys, os

def _msys(p):
    """a Windows path (drive letter) as the MSYS bash that runs the compiler wants it: /z/..."""
    p = p.replace(os.sep, "/")
    return "/" + p[0].lower() + p[2:] if len(p) > 1 and p[1] == ":" else p
ROOT = _msys(os.path.dirname(os.path.abspath(__file__)))
GCC  = os.environ.get("AMIGA_GCC", "/d/amiga-gcc-amiga6")   # toolchain install root (MSYS path)
NDK  = GCC + "/m68k-amigaos/ndk-include"
INC  = "../include"   # project headers: devices/sana2.h etc., wifipi_mni_stats.h / wifipi_mni_scan.h (MNI structs)
MNI  = "../include"
CC   = GCC + "/bin/m68k-amigaos-gcc"
# -fno-peephole2 is REQUIRED with BOTH gcc 6.5.0b installs (2026-10-20). bebbo's 250215183648 build (D:/amiga-gcc) merges a UWORD=0 store and the ULONG=0 store 2 bytes after it into one clr.l (low word never cleared). The AmigaPorts amiga6 build 20260819091705 (D:/amiga-gcc-amiga6, used here since 2026-10-17) fixes that one but has another, found in Magellan 1.33: it deletes the ext.l that sign-extends a short array index and indexes with the .l register, so the index carries the stale upper word. A passing test kit does not prove the pass stayed harmless, so the flag stays at every -O level.
CF   = f"-m68040 -Os -fno-peephole2 -noixemul -Wall -Wextra -I {INC} -I {MNI} -I {NDK}"

TOOLS = ["wifipi-stats", "wifipi-scan", "wifilog"]

# OUTDIR=<dir> (env) puts the binaries into ROOT/<dir> instead of ROOT, so a
# rebuild never replaces tools a running test loads from this directory.
OUTDIR = os.environ.get("OUTDIR", "").strip("/")
OUT = (OUTDIR + "/") if OUTDIR else ""
lines = ["set -e", "export TMPDIR=/tmp", f"cd {ROOT}"] + ([f"mkdir -p {OUTDIR}"] if OUTDIR else [])
for t in TOOLS:
    lines.append(f"{CC} {CF} -c {t}.c -o {t}.o")
    lines.append(f"{CC} -m68040 -noixemul {t}.o -o {OUT}{t}")
    lines.append(f"rm -f {t}.o")
lines.append(f"ls -l {' '.join(OUT + t for t in TOOLS)}")
script = "\n".join(lines)

MSYS2_BASH = r"D:\msys64\usr\bin\bash.exe"
bash = MSYS2_BASH if os.path.exists(MSYS2_BASH) else "bash"
sys.exit(subprocess.run([bash, "-c", script]).returncode)
