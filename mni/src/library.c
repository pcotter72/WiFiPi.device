/* SPDX-License-Identifier: MPL-2.0
 *
 * wifipi.mni — library skeleton (resident tag, init, Open/Close/Expunge).
 *
 * Adapted from genet.mni's library.c.  MNI drivers are standard AmigaOS HUNK
 * libraries: Miami OpenLibrary()s them and calls the 19 MNI functions at
 * LVO -30..-138.  Every function receives A6 = library base; the private data
 * lives at base+0x30.
 *
 * Unlike genet.mni there is no device-tree / GIC / reset-guard setup here: the
 * WiFiPi transport (SDIO + firmware) is brought up lazily by the online seam
 * (MNI_15), and torn down at Expunge.
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME (*(struct ExecBase **)4UL)
#include <proto/exec.h>
#endif

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/libraries.h>
#include <exec/memory.h>
#include <exec/execbase.h>

#include "wifipi_mni.h"
#include "emu68/debug.h"

static const UBYTE libName[]     = WIFIPI_MNI_NAME;
static const UBYTE libIdString[] = "$VER: CAOSwifi.mni 1.9 (10.12.2026) by Pedro Cotter";

static struct Library *libInit(struct WiFiPiMNIBase *base asm("d0"),
                               ULONG segList            asm("a0"),
                               struct ExecBase *sb      asm("a6"));

/* Library jump table: Open, Close, Expunge, ExtFunc, then MNI_1..MNI_20. */
APTR mni_funcTable[] = {
    (APTR)mni_Open,             /* LVO  -6  */
    (APTR)mni_Close,            /* LVO -12  */
    (APTR)mni_Expunge,          /* LVO -18  */
    (APTR)mni_ExtFunc,          /* LVO -24  */

    (APTR)mni_1_info,           /* LVO  -30  get driver info          */
    (APTR)mni_2_params,         /* LVO  -36  query unit parameters    */
    (APTR)mni_3_query,          /* LVO  -42  find boards              */
    (APTR)mni_4_misc,           /* LVO  -48  free board array         */
    (APTR)mni_5_openclient,     /* LVO  -54  open client (handle out) */
    (APTR)mni_6_closeclient,    /* LVO  -60  close client             */
    (APTR)mni_7_getaddr,        /* LVO  -66  get station address      */
    (APTR)mni_8_setaddr,        /* LVO  -72  set station address      */
    (APTR)mni_9_stub,           /* LVO  -78  TBD                      */
    (APTR)mni_10_stub,          /* LVO  -84  TBD                      */
    (APTR)mni_11_stub,          /* LVO  -90  TBD                      */
    (APTR)mni_12_stub,          /* LVO  -96  TBD                      */
    (APTR)mni_13_sendpkt,       /* LVO -102  SEND PACKET              */
    (APTR)mni_14_stats,         /* LVO -108  get statistics           */
    (APTR)mni_15_online,        /* LVO -114  client online (start hw) */
    (APTR)mni_16_offline,       /* LVO -120  client offline           */
    (APTR)mni_17_addtype,       /* LVO -126  add ethertype filter     */
    (APTR)mni_18_remtype,       /* LVO -132  remove ethertype filter  */
    (APTR)mni_19_setflags,      /* LVO -138  set RX mode flags        */

    (APTR)mni_20_getstats,      /* LVO -144  private stats snapshot   */
    (APTR)mni_21_scan,          /* LVO -150  scan-while-online        */

    (APTR)-1
};

static const ULONG initTable[4] = {
    sizeof(struct WiFiPiMNIBase),
    (ULONG)mni_funcTable,
    0,
    (ULONG)libInit
};

static const struct Resident rom_tag __attribute__((used)) = {
    RTC_MATCHWORD,
    (struct Resident *)&rom_tag,
    (APTR)(&rom_tag + 1),
    RTF_AUTOINIT | RTF_AFTERDOS,
    WIFIPI_MNI_VERSION,
    NT_LIBRARY,
    WIFIPI_MNI_PRIORITY,
    (APTR)libName,
    (APTR)libIdString,
    (APTR)initTable
};

LONG __attribute__((used, no_reorder)) doNotExecute(void)
{
    return 0;
}

static struct Library *libInit(struct WiFiPiMNIBase *base asm("d0"),
                               ULONG segList            asm("a0"),
                               struct ExecBase *sb      asm("a6"))
{
    base->wm_SegList = segList;
    base->wm_SysBase = sb;
    base->wm_Flags   = 0;

    base->wm_Library.lib_Version  = WIFIPI_MNI_VERSION;
    base->wm_Library.lib_Revision = WIFIPI_MNI_REVISION;

    /* Hardware is brought up lazily by MNI_15 (online); nothing to do here. */
    return &base->wm_Library;
}

struct Library *mni_Open(ULONG version asm("d0"), struct WiFiPiMNIBase *base asm("a6"))
{
    (void)version;

    /* Side-effect-free: Miami opens us to query (MNI Information, Find Boards)
     * without touching live hardware.  The radio is started only at MNI_15. */
    Kprintf("[wifimni] Open: cnt=%ld ver=%ld build=0623a\n",
            (LONG)base->wm_Library.lib_OpenCnt, (LONG)version);

    base->wm_Library.lib_OpenCnt++;
    base->wm_Library.lib_Flags &= (UBYTE)~LIBF_DELEXP;
    return &base->wm_Library;
}

ULONG mni_Close(struct WiFiPiMNIBase *base asm("a6"))
{
    Kprintf("[wifimni] Close: cnt=%ld\n", (LONG)base->wm_Library.lib_OpenCnt);
    if (--base->wm_Library.lib_OpenCnt == 0) {
        /* Like am7990/genet.mni: keep hardware + receiver running after Close;
         * Miami closes the library after init but expects packets to keep
         * flowing.  Teardown happens only at Expunge. */
        if (base->wm_Library.lib_Flags & LIBF_DELEXP)
            return mni_Expunge(base);
    }
    return 0;
}

ULONG mni_Expunge(struct WiFiPiMNIBase *base asm("a6"))
{
    ULONG segList;

    if (base->wm_Library.lib_OpenCnt > 0) {
        base->wm_Library.lib_Flags |= LIBF_DELEXP;
        return 0;
    }

    /* The teardown waits (firmware replies, receiver exit) and exec may call
     * Expunge again meanwhile -- a memory flush (the stop scripts "Avail
     * FLUSH" seconds after Miami's QUIT) or a second flush.  Only the first
     * call tears down; every path into Expunge holds Forbid. */
    if (base->wm_Flags & WMNIF_EXPUNGING) {
        Kprintf("[wifimni] Expunge re-entered while expunging, ignored\n");
        return 0;
    }
    base->wm_Flags |= WMNIF_EXPUNGING;

    /* Fully unloaded -- stop the radio and free transport resources. */
    wm_hw_cleanup(base);

    segList = base->wm_SegList;
    Remove((struct Node *)base);
    FreeMem((UBYTE *)base - base->wm_Library.lib_NegSize,
            (ULONG)base->wm_Library.lib_NegSize + base->wm_Library.lib_PosSize);
    return segList;
}

APTR mni_ExtFunc(struct WiFiPiMNIBase *base asm("a6"))
{
    (void)base;
    return NULL;
}
