// SPDX-License-Identifier: MPL-2.0
// wifipi-scan - list nearby Wi-Fi networks via SANA-II S2_GETNETWORKS.
//
// Part of a fork of Michal Schulz's WiFiPi.device (MPL-2.0); see ../FORK.md.
//
// Opens the device as a shared user, issues S2_GETNETWORKS (which triggers a
// scan and blocks until it completes), then prints each network's SSID, signal,
// channel and band.  S2_GETNETWORKS is a standard SANA-II wireless extension, so
// this also works against other wireless SANA-II drivers (e.g. prism2.device).
//
// Usage:  wifipi-scan [device]      (default "CAOSwifi.device")
//
// The interface must be online (Miami up) for the scan to run.

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>

#include <exec/types.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <exec/libraries.h>
#include <clib/alib_protos.h>
#include <devices/sana2.h>
#include <devices/sana2wireless.h>
#include <utility/tagitem.h>

#include "wifipi_connlog.h"   /* WIFIPI_CONNLOG_SEM_NAME -- detect the MNI driver */
#include "wifipi_mni_scan.h"  /* struct WiFiPiMNIScanEntry -- scan-while-online   */

struct ExecBase   *SysBase;
struct DosLibrary *DOSBase;
struct Library    *UtilityBase;

static const char verTag[] __attribute__((used)) =
    "$VER: wifipi-scan 1.4 (06.12.2026) by Pedro Cotter";

#define MNI_MAX_SCAN 48

/* TRUE if the native MNI driver (wifipi.mni) is loaded and has the chip. */
static int mni_driver_active(void)
{
    int present;
    Forbid();
    present = (FindSemaphore((STRPTR)WIFIPI_CONNLOG_SEM_NAME) != NULL);
    Permit();
    return present;
}

/* Call wifipi.mni's private LVO -150 (mni_21_scan): scan while online.
 * a0=buf, d0=maxEntries (in) / count (out), d3=lib base; a6 saved/restored.
 * a0+d0 are in/out ("+r") so gcc reloads after the call (callee clobbers the
 * ABI scratch registers d0/d1/a0/a1). */
static LONG mni_scan_call(struct Library *libbase, APTR buf, ULONG maxEntries)
{
    register LONG d0ret  __asm("d0") = (LONG)maxEntries;
    register APTR a0buf  __asm("a0") = buf;
    register APTR d3base __asm("d3") = (APTR)libbase;
    __asm volatile (
        "move.l a6,-(sp)\n\t"
        "move.l %2,a6\n\t"
        "jsr -150(a6)\n\t"
        "move.l (sp)+,a6"
        : "+r"(d0ret), "+r"(a0buf)
        : "r"(d3base)
        : "d1", "a1", "cc", "memory"
    );
    return d0ret;
}

/* 1.4: open a library only if it is in exec's list already.  Find and open
 * under one Forbid, so the node cannot go away in between and OpenLibrary
 * never falls through to a disk search (the same rule as wifipi-stats 1.2). */
static struct Library *open_resident_lib(CONST_STRPTR name)
{
    struct Library *lib = NULL;
    Forbid();
    if (FindName(&SysBase->LibList, (STRPTR)name) != NULL)
        lib = OpenLibrary(name, 0);
    Permit();
    return lib;
}

/* Scan via the loaded MNI driver (it owns the chip; we can't open the SANA
 * device).  Opens Miami's resident CAOSwifi.mni / wifipi.mni instance. */
static int scan_via_mni(void)
{
    struct Library *mni;
    struct WiFiPiMNIScanEntry *list;
    LONG n, i;

    /* CAOSwifi.mni (1.5+) first, then the pre-rename name. */
    mni = open_resident_lib((CONST_STRPTR)"CAOSwifi.mni");
    if (!mni) mni = open_resident_lib((CONST_STRPTR)"wifipi.mni");
    if (!mni) {
        Printf((CONST_STRPTR)"wifipi-scan: the MNI driver is active but its library is not loaded.\n");
        return RETURN_FAIL;
    }

    list = AllocVec(sizeof(struct WiFiPiMNIScanEntry) * MNI_MAX_SCAN, MEMF_ANY | MEMF_CLEAR);
    if (!list) { CloseLibrary(mni); return RETURN_FAIL; }

    Printf((CONST_STRPTR)"Scanning via %s (online) ...\n\n", (ULONG)mni->lib_Node.ln_Name);
    n = mni_scan_call(mni, list, MNI_MAX_SCAN);

    if (n < 0) {
        Printf((CONST_STRPTR)"Scan failed (%ld)%s\n", (LONG)n,
               (ULONG)(n == -2 ? " - another scan is already running" :
                       n == -1 ? " - interface is not online"          : ""));
        FreeVec(list);
        CloseLibrary(mni);
        return RETURN_FAIL;
    }

    Printf((CONST_STRPTR)"%-32s  Signal  Ch  Band\n", (ULONG)"SSID");
    Printf((CONST_STRPTR)"--------------------------------  ------  --  ------\n");
    for (i = 0; i < n; i++) {
        Printf((CONST_STRPTR)"%-32s  %4ld    %2ld  %s\n",
               (ULONG)(list[i].se_SSID[0] ? list[i].se_SSID : (char *)"<hidden>"),
               (LONG)list[i].se_Signal, (LONG)list[i].se_Channel,
               (ULONG)(list[i].se_Band ? "5GHz" : "2.4GHz"));
    }
    Printf((CONST_STRPTR)"\n%ld network(s) found.\n", (LONG)n);

    FreeVec(list);
    CloseLibrary(mni);
    return RETURN_OK;
}

int main(int argc, char **argv)
{
    CONST_STRPTR devname = (argc > 1 && argv[1]) ? (CONST_STRPTR)argv[1]
                                                 : (CONST_STRPTR)"CAOSwifi.device";
    struct MsgPort   *port = NULL;
    struct IOSana2Req *io  = NULL;
    APTR  pool   = NULL;
    int   opened = 0;
    int   rc     = RETURN_FAIL;

    SysBase     = *(struct ExecBase **)4UL;
    DOSBase     = (struct DosLibrary *)OpenLibrary((CONST_STRPTR)"dos.library", 37);
    UtilityBase =                      OpenLibrary((CONST_STRPTR)"utility.library", 37);
    if (!DOSBase || !UtilityBase)
        goto cleanup;

    /* If the native MNI driver (wifipi.mni) owns the chip, we can't open the
     * SANA wifipi.device (a second chip init would hang).  Scan through the
     * driver's private LVO -150 instead, which scans while online. */
    if (mni_driver_active())
    {
        rc = scan_via_mni();
        goto cleanup;
    }

    port = CreateMsgPort();
    if (!port) goto cleanup;
    io = (struct IOSana2Req *)CreateIORequest(port, sizeof(struct IOSana2Req));
    if (!io) goto cleanup;

    /* exec OpenDevice() searches the loaded-device list and DEVS:, but not
     * DEVS:Networks/.  For a cold scan (Miami offline) the driver is not yet
     * resident, so fall back to the explicit SANA-II paths. */
    if (OpenDevice(devname, 0, (struct IORequest *)io, 0) != 0 &&
        OpenDevice((CONST_STRPTR)"DEVS:Networks/CAOSwifi.device", 0, (struct IORequest *)io, 0) != 0 &&
        OpenDevice((CONST_STRPTR)"DEVS:CAOSwifi.device", 0, (struct IORequest *)io, 0) != 0) {
        Printf((CONST_STRPTR)"Cannot open %s - is the driver in DEVS:Networks/?\n", (ULONG)devname);
        goto cleanup;
    }
    opened = 1;

    /* The device allocates the result taglists from this pool; we free it all
     * at the end with DeletePool. */
    pool = CreatePool(MEMF_ANY, 8192, 4096);
    if (!pool) goto cleanup;

    Printf((CONST_STRPTR)"Scanning on %s ...\n\n", (ULONG)devname);

    io->ios2_Req.io_Command = S2_GETNETWORKS;
    io->ios2_Data           = pool;
    io->ios2_DataLength     = 0;
    io->ios2_StatData       = NULL;
    DoIO((struct IORequest *)io);

    rc = RETURN_OK;
    if (io->ios2_Req.io_Error) {
        Printf((CONST_STRPTR)"Scan failed (error %ld, wire %ld)\n",
               (LONG)io->ios2_Req.io_Error, (LONG)io->ios2_WireError);
        rc = RETURN_WARN;       /* 1.3: a failed scan is RC 5; 1.2 returned 0 */
    } else {
        ULONG count = io->ios2_DataLength;
        struct TagItem **nets = (struct TagItem **)io->ios2_StatData;
        ULONG i;

        Printf((CONST_STRPTR)"%-32s  Signal  Ch  Band\n", (ULONG)"SSID");
        Printf((CONST_STRPTR)"--------------------------------  ------  --  ------\n");
        for (i = 0; i < count && nets; i++) {
            struct TagItem *t = nets[i];
            STRPTR ssid = (STRPTR)GetTagData(S2INFO_SSID, 0, t);
            LONG   sig  = (LONG)(WORD)GetTagData(S2INFO_Signal, 0, t);
            LONG   ch   = (LONG)GetTagData(S2INFO_Channel, 0, t);
            LONG   band = (LONG)GetTagData(S2INFO_Band, S2BAND_B, t);
            Printf((CONST_STRPTR)"%-32s  %4ld    %2ld  %s\n",
                   (ULONG)(ssid && ssid[0] ? ssid : (STRPTR)"<hidden>"),
                   sig, ch, (ULONG)(band == S2BAND_A ? "5GHz" : "2.4GHz"));
        }
        Printf((CONST_STRPTR)"\n%ld network(s) found.\n", (LONG)count);
    }

    DeletePool(pool);
    pool = NULL;

cleanup:
    if (pool)            DeletePool(pool);
    if (opened)          CloseDevice((struct IORequest *)io);
    if (io)              DeleteIORequest((struct IORequest *)io);
    if (port)            DeleteMsgPort(port);
    if (UtilityBase)     CloseLibrary(UtilityBase);
    if (DOSBase)         CloseLibrary((struct Library *)DOSBase);
    return rc;
}
