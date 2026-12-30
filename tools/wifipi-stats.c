// SPDX-License-Identifier: MPL-2.0
// wifipi-stats - live statistics viewer for wifipi.device (SANA-II).
//
// Part of a fork of Michal Schulz's WiFiPi.device (MPL-2.0); see FORK.md.
//
// Unlike the genet.mni viewer (which polls a private library vector), this
// opens the SANA-II device with OpenDevice() and queries it with IORequests:
//   S2_GETGLOBALSTATS  -> struct Sana2DeviceStats (packets, errors)
//   S2_GETSPECIALSTATS -> RSSI / noise / TX-rate records (driver 0.4+)
//   S2_GETSTATIONADDRESS -> MAC
// The device must already be loaded/online (Miami opens it); this tool opens
// it as an additional shared opener.  1.2: it opens a driver only when it is
// already resident (never from disk, never onto the Wi-Fi chip), and with the
// default target it reads the native MNI driver when that one owns the chip.
//
// GUI/update strategy is the same allocation-free dirty-row ListBrowser design
// as genet-mni-stats: nodes are built once, only changed cell text is pushed,
// and the task drops below Workbench priority to avoid redraw stutter.

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/listbrowser.h>

#include <exec/types.h>
#include <exec/io.h>
#include <exec/memory.h>
#include <clib/alib_protos.h>
#include <devices/timer.h>
#include <devices/sana2.h>
#include <intuition/intuition.h>
#include <gadgets/listbrowser.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The native MNI driver (wifipi.mni) is a library, not a SANA-II device.  When
 * the target name ends in ".mni" we OpenLibrary() it and read its stats snapshot
 * (LVO -144) instead of issuing SANA-II commands. */
#include "wifipi_mni_stats.h"
#include "wifipi_connlog.h"   /* 1.2: WIFIPI_CONNLOG_SEM_NAME -- detect the MNI driver */

struct ExecBase      *SysBase;
struct IntuitionBase *IntuitionBase;
struct DosLibrary    *DOSBase;
struct Library       *ListBrowserBase;

static const char verTag[] __attribute__((used)) =
    "$VER: wifipi-stats 1.2 (06.12.2026) by Pedro Cotter";

/* --- native MNI support --------------------------------------------------- */
static struct Library      *s_mni;          /* wifipi.mni library base        */
static int                  s_is_mni;       /* target is the MNI driver       */
static struct WiFiPiMNIStats s_mni_stats;   /* last snapshot from LVO -144     */

/* Call wifipi.mni LVO -144: d0 = func(a6=base, a0=buf, d0=len).  a6 is gcc's
 * frame pointer, so save/restore it and pass the base via d3.
 *
 * The callee clobbers the ABI scratch registers d0/d1/a0/a1.  d0 (len->ret) and
 * a0 (buf) are therefore declared as in/out operands ("+r"): if a0 were only an
 * input, gcc would assume it still holds &buf after the jsr and reuse the (now
 * stale) value to read the result struct -- which silently corrupted the MAC. */
static LONG mni_getstats(struct Library *libbase, APTR buf, ULONG buflen)
{
    register LONG  d0ret  __asm("d0") = (LONG)buflen;   /* in: len, out: result */
    register APTR  a0buf  __asm("a0") = buf;            /* in: buf, clobbered    */
    register APTR  d3base __asm("d3") = (APTR)libbase;

    __asm volatile (
        "move.l a6,-(sp)\n\t"
        "move.l %2,a6\n\t"
        "jsr    -144(a6)\n\t"
        "move.l (sp)+,a6"
        : "+r"(d0ret), "+r"(a0buf)
        : "r"(d3base)
        : "d1", "a1", "cc", "memory"
    );
    return d0ret;
}

/* TRUE if the (case-insensitive) name ends in ".mni". */
static int is_mni_name(const char *s)
{
    int n = (int)strlen(s);
    return (n >= 4 && s[n-4] == '.' &&
            (s[n-3] == 'm' || s[n-3] == 'M') &&
            (s[n-2] == 'n' || s[n-2] == 'N') &&
            (s[n-1] == 'i' || s[n-1] == 'I'));
}

#define DEV_NAME_DEFAULT  "CAOSwifi.device"
#define REFRESH_SECS_DEFAULT 2
#define REFRESH_SECS_MIN     1
#define REFRESH_SECS_MAX     60
#define TOOL_PRI      (-1)

/* WiFi special-stat record identifiers - must match the device (unit.c). */
#define S2SS_WIFI_RSSI    (S2WireType_IEEE802 << 16 | 0)
#define S2SS_WIFI_NOISE   (S2WireType_IEEE802 << 16 | 1)
#define S2SS_WIFI_RATE    (S2WireType_IEEE802 << 16 | 2)
#define S2SS_WIFI_CHANNEL (S2WireType_IEEE802 << 16 | 3)

/* IEEE 802.11 channel -> centre frequency in MHz (0 if unknown). */
static int chan_to_freq(int ch)
{
    if (ch >= 1 && ch <= 13) return 2407 + ch * 5;   /* 2.4 GHz */
    if (ch == 14)            return 2484;
    if (ch >= 36 && ch <= 177) return 5000 + ch * 5; /* 5 GHz   */
    return 0;
}

static char s_dev_name[64] = DEV_NAME_DEFAULT;
static int  s_refresh_secs = REFRESH_SECS_DEFAULT;
static int  s_name_given;       /* 1.2: the user named a driver (else the default)   */
static int  s_mni_lost;         /* 1.2: MNI driver active, but its library not found */

#define WIN_LEFT    50
#define WIN_TOP     50
#define WIN_WIDTH   360
#define WIN_HEIGHT  300

#define LBL_SZ 32
#define VAL_SZ 32

struct dyn_row {
    char label[LBL_SZ];
    char value[VAL_SZ];
};

#define MAX_ROWS 32

static struct List         s_list;
static struct dyn_row      s_rows[MAX_ROWS];
static struct Node        *s_node[MAX_ROWS];
static int                 s_row_dirty[MAX_ROWS];
static int                 s_row_count;
static int                 s_dirty;
static char                s_title[80];

/* Row indices */
static int r_mac, r_chan, r_freq, r_rssi, r_noise, r_snr, r_rate,
           r_rxp, r_txp, r_prate, r_bad, r_over, r_unk;

static struct ColumnInfo s_ci[] = {
    { 190, (STRPTR)"Statistic", 0 },
    { 150, (STRPTR)"Value",     0 },
    { -1,  (STRPTR)~0UL, ~0UL }
};

/* ------------------------------------------------------------------ */
/* SANA-II access                                                     */

static struct MsgPort   *s_devPort;
static struct IOSana2Req *s_req;
static int               s_dev_open;

static struct Sana2DeviceStats s_gstats;
#define NSPECIAL 8
static struct {
    struct Sana2SpecialStatHeader hdr;
    struct Sana2SpecialStatRecord rec[NSPECIAL];
} s_special;
static UBYTE s_mac[6];
static int   s_have_mac;

/* Returns 1 if the device is open and global stats were read. */
static int query_stats(void)
{
    if (!s_dev_open) return 0;

    if (s_is_mni) {
        LONG n;
        if (!s_mni) return 0;
        memset(&s_mni_stats, 0, sizeof(s_mni_stats));
        n = mni_getstats(s_mni, &s_mni_stats, sizeof(s_mni_stats));
        if (n <= 0) return 0;
        memcpy(s_mac, s_mni_stats.gms_Mac, 6);
        s_have_mac = 1;
        /* Map the MNI counters onto the SANA global-stats fields the GUI uses. */
        memset(&s_gstats, 0, sizeof(s_gstats));
        s_gstats.PacketsReceived      = s_mni_stats.gms_RxPackets;
        s_gstats.PacketsSent          = s_mni_stats.gms_TxPackets;
        s_gstats.BadData              = s_mni_stats.gms_RxErrors;
        s_gstats.Overruns             = 0;     /* PIO transport: not tracked   */
        s_gstats.UnknownTypesReceived = s_mni_stats.gms_RxDropped;
        return 1;
    }

    s_req->ios2_Req.io_Command = S2_GETGLOBALSTATS;
    s_req->ios2_StatData = &s_gstats;
    if (DoIO((struct IORequest *)s_req) != 0)
        return 0;

    /* Special stats (RSSI/noise/rate) - optional; ignore if unsupported. */
    s_special.hdr.RecordCountMax = NSPECIAL;
    s_special.hdr.RecordCountSupplied = 0;
    s_req->ios2_Req.io_Command = S2_GETSPECIALSTATS;
    s_req->ios2_StatData = &s_special;
    DoIO((struct IORequest *)s_req);

    if (!s_have_mac) {
        s_req->ios2_Req.io_Command = S2_GETSTATIONADDRESS;
        if (DoIO((struct IORequest *)s_req) == 0) {
            memcpy(s_mac, s_req->ios2_SrcAddr, 6);
            s_have_mac = 1;
        }
    }
    return 1;
}

/* Fetch a special-stat Count by Type; returns def if not present. */
static LONG special_get(ULONG type, LONG def)
{
    ULONG i, n;

    if (s_is_mni) {
        if (!s_mni_stats.gms_Connected &&
            (type == S2SS_WIFI_RSSI || type == S2SS_WIFI_NOISE))
            return def;                          /* RSSI/noise only when linked */
        switch (type) {
            case S2SS_WIFI_RSSI:    return (LONG)s_mni_stats.gms_RSSI;
            case S2SS_WIFI_NOISE:   return (LONG)s_mni_stats.gms_Noise;
            case S2SS_WIFI_CHANNEL: return (LONG)s_mni_stats.gms_Channel;
            default:                return def;  /* TX rate not exposed by MNI  */
        }
    }

    n = s_special.hdr.RecordCountSupplied;
    if (n > NSPECIAL) n = NSPECIAL;
    for (i = 0; i < n; i++)
        if (s_special.rec[i].Type == type)
            return (LONG)s_special.rec[i].Count;
    return def;
}

/* ------------------------------------------------------------------ */
/* ListBrowser scaffold (same design as genet-mni-stats)              */

static void detach_list(struct Gadget *lb, struct Window *win)
{
    SetGadgetAttrs(lb, win, NULL, LISTBROWSER_Labels, ~0UL, TAG_DONE);
}
static void attach_list(struct Gadget *lb, struct Window *win)
{
    SetGadgetAttrs(lb, win, NULL, LISTBROWSER_Labels, (ULONG)&s_list, TAG_DONE);
}
static void free_rows(void)
{
    struct Node *n;
    while ((n = RemHead(&s_list)) != NULL)
        FreeListBrowserNode(n);
    s_row_count = 0;
}
static int add_row(const char *label, const char *value)
{
    int i;
    struct Node *node;
    if (s_row_count >= MAX_ROWS) return MAX_ROWS - 1;
    i = s_row_count++;
    strncpy(s_rows[i].label, label, LBL_SZ - 1);
    s_rows[i].label[LBL_SZ - 1] = 0;
    if (value) { strncpy(s_rows[i].value, value, VAL_SZ - 1); s_rows[i].value[VAL_SZ - 1] = 0; }
    else       { s_rows[i].value[0] = 0; }
    node = AllocListBrowserNode(2,
        LBNA_Column, 0, LBNCA_Text, (ULONG)(STRPTR)s_rows[i].label,
        LBNA_Column, 1, LBNCA_Text, (ULONG)(STRPTR)s_rows[i].value,
        TAG_DONE);
    s_node[i] = node;
    s_row_dirty[i] = 0;
    if (node) AddTail(&s_list, node);
    return i;
}
static void add_section(const char *title)
{
    char buf[LBL_SZ];
    snprintf(buf, sizeof(buf), "--- %s ---", title);
    add_row(buf, "");
}
static void set_val(int idx, const char *value)
{
    if (strncmp(s_rows[idx].value, value, VAL_SZ - 1) != 0) {
        strncpy(s_rows[idx].value, value, VAL_SZ - 1);
        s_rows[idx].value[VAL_SZ - 1] = 0;
        s_row_dirty[idx] = 1;
        s_dirty = 1;
    }
}
static void set_count(int idx, ULONG v)
{
    char tmp[VAL_SZ];
    snprintf(tmp, VAL_SZ, "%lu", (unsigned long)v);
    set_val(idx, tmp);
}
static void push_dirty_rows(struct Gadget *lb, struct Window *win)
{
    int i;
    detach_list(lb, win);
    for (i = 0; i < s_row_count; i++) {
        if (s_row_dirty[i] && s_node[i]) {
            SetListBrowserNodeAttrs(s_node[i],
                LBNA_Column, 1, LBNCA_Text, (ULONG)(STRPTR)s_rows[i].value, TAG_DONE);
            s_row_dirty[i] = 0;
        }
    }
    attach_list(lb, win);
}

/* ------------------------------------------------------------------ */

static void build_stats_rows(struct Gadget *lb, struct Window *win)
{
    detach_list(lb, win);
    free_rows();

    r_mac = add_row("MAC address", "---");

    add_section("Link");
    r_chan  = add_row("Channel", "---");
    r_freq  = add_row("Frequency", "---");
    r_rssi  = add_row("RSSI", "---");
    r_noise = add_row("Noise", "---");
    r_snr   = add_row("SNR", "---");
    r_rate  = add_row("TX rate", "---");

    add_section("Traffic");
    r_rxp   = add_row("Packets RX", "0");
    r_txp   = add_row("Packets TX", "0");
    r_prate = add_row("Packet rate", "---");

    add_section("Errors");
    r_bad   = add_row("Bad data", "0");
    r_over  = add_row("Overruns", "0");
    r_unk   = add_row("Unknown types", "0");

    attach_list(lb, win);
}

static void build_status_rows(struct Gadget *lb, struct Window *win,
                              const char *msg, const char *msg2)
{
    detach_list(lb, win);
    free_rows();
    add_row("Status", msg);
    if (msg2) add_row("", msg2);
    attach_list(lb, win);
}

/* 1.2: why nothing is shown; the rows are rebuilt only when the reason changes. */
static int s_shown_reason = -1;
static void show_not_open(struct Gadget *lb, struct Window *win)
{
    int reason = s_mni_lost ? 1 : 0;
    if (reason == s_shown_reason) return;
    s_shown_reason = reason;
    if (reason)
        build_status_rows(lb, win, "MNI driver active,", "its library not found");
    else
        build_status_rows(lb, win, "driver not loaded", "(is the interface online?)");
}

/* ------------------------------------------------------------------ */

static ULONG s_prev_rxp, s_prev_txp;
static int   s_have_prev;

static void update_stats(struct Gadget *lb, struct Window *win)
{
    char tmp[VAL_SZ];
    LONG rssi, noise, rate;
    ULONG rxp, txp;

    if (!query_stats())
        return;

    s_dirty = 0;

    if (s_have_mac)
        snprintf(tmp, VAL_SZ, "%02X:%02X:%02X:%02X:%02X:%02X",
                 s_mac[0], s_mac[1], s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
    else
        snprintf(tmp, VAL_SZ, "---");
    set_val(r_mac, tmp);

    {
        LONG ch = special_get(S2SS_WIFI_CHANNEL, 0);
        int  fr = chan_to_freq((int)ch);
        if (ch) snprintf(tmp, VAL_SZ, "%ld", (long)ch);
        else    snprintf(tmp, VAL_SZ, "---");
        set_val(r_chan, tmp);
        if (fr) snprintf(tmp, VAL_SZ, "%d MHz", fr);
        else    snprintf(tmp, VAL_SZ, "---");
        set_val(r_freq, tmp);
    }

    rssi  = special_get(S2SS_WIFI_RSSI,  0);
    noise = special_get(S2SS_WIFI_NOISE, 0);
    rate  = special_get(S2SS_WIFI_RATE,  0);

    snprintf(tmp, VAL_SZ, "%ld dBm", (long)rssi);  set_val(r_rssi, tmp);
    snprintf(tmp, VAL_SZ, "%ld dBm", (long)noise); set_val(r_noise, tmp);
    snprintf(tmp, VAL_SZ, "%ld dB", (long)(rssi - noise)); set_val(r_snr, tmp);
    if (s_is_mni) {
        set_val(r_rate, "n/a");                  /* firmware rate not in snapshot */
    } else {
        /* rate is in 500 kbps units */
        snprintf(tmp, VAL_SZ, "%ld.%ld Mbps", (long)(rate / 2), (long)((rate & 1) * 5));
        set_val(r_rate, tmp);
    }

    rxp = s_gstats.PacketsReceived;
    txp = s_gstats.PacketsSent;
    set_count(r_rxp, rxp);
    set_count(r_txp, txp);
    if (s_have_prev) {
        ULONG drx = rxp - s_prev_rxp, dtx = txp - s_prev_txp;
        snprintf(tmp, VAL_SZ, "%lu/s rx, %lu/s tx",
                 (unsigned long)(drx / s_refresh_secs),
                 (unsigned long)(dtx / s_refresh_secs));
        set_val(r_prate, tmp);
    }
    s_prev_rxp = rxp; s_prev_txp = txp; s_have_prev = 1;

    set_count(r_bad,  s_gstats.BadData);
    set_count(r_over, s_gstats.Overruns);
    set_count(r_unk,  s_gstats.UnknownTypesReceived);

    if (s_dirty) { push_dirty_rows(lb, win); s_dirty = 0; }
}

/* ------------------------------------------------------------------ */

static void resize_lb(struct Gadget *lb, struct Window *win)
{
    WORD bw = (WORD)(win->BorderLeft + win->BorderRight);
    WORD bh = (WORD)(win->BorderTop  + win->BorderBottom);
    RemoveGList(win, lb, -1);
    SetGadgetAttrs(lb, win, NULL,
        GA_Top, (ULONG)(LONG)win->BorderTop, GA_Left, (ULONG)(LONG)win->BorderLeft,
        GA_RelWidth, (ULONG)(LONG)(-bw), GA_RelHeight, (ULONG)(LONG)(-bh), TAG_DONE);
    AddGList(win, lb, (UWORD)-1, -1, NULL);
    RefreshGList(lb, win, NULL, -1);
}

/* 1.2: a driver is only ever opened when it is already resident.  The look at
 * exec's list and the open happen in ONE Forbid, so an expunge cannot come in
 * between: the open then never makes ramlib search DEVS:/LIBS: on disk (1.1
 * did that on every refresh tick while the driver was not loaded) and never
 * loads a driver onto the Wi-Fi chip.  Opening is by the node's own name (the
 * file part of the argument), which exec finds in its list.  Exec calls the
 * driver's Open under Forbid anyway; nothing here calls DOS inside the Forbid. */
static struct Library *open_resident_lib(CONST_STRPTR name)
{
    struct Library *lib = NULL;
    Forbid();
    if (FindName(&SysBase->LibList, (STRPTR)name) != NULL)
        lib = OpenLibrary(name, 0);
    Permit();
    return lib;
}

static int open_resident_dev(CONST_STRPTR name, struct IORequest *ior)
{
    int ok = 0;
    Forbid();
    if (FindName(&SysBase->DeviceList, (STRPTR)name) != NULL)
        ok = (OpenDevice(name, 0, ior, 0) == 0);
    Permit();
    return ok;
}

/* TRUE if the native MNI driver owns the chip: it publishes its connection-log
 * semaphore (the same test as wifipi-scan and wifilog). */
static int mni_driver_active(void)
{
    int present;
    Forbid();
    present = (FindSemaphore((STRPTR)WIFIPI_CONNLOG_SEM_NAME) != NULL);
    Permit();
    return present;
}

static int open_dev(void)
{
    s_mni_lost = 0;

    /* Default target and the MNI driver is running: read the MNI driver's own
     * statistics (CAOSwifi.mni first, then the pre-rename name, as wifipi-scan).
     * Never fall back to the SANA-II device then: the device and the MNI driver
     * must not both drive the chip. */
    if (!s_name_given && !s_is_mni && mni_driver_active()) {
        s_mni = open_resident_lib((CONST_STRPTR)"CAOSwifi.mni");
        if (!s_mni) s_mni = open_resident_lib((CONST_STRPTR)"wifipi.mni");
        if (!s_mni) { s_mni_lost = 1; return 0; }
        s_is_mni = 1;
        strncpy(s_dev_name, (const char *)s_mni->lib_Node.ln_Name, sizeof(s_dev_name) - 1);
        s_dev_name[sizeof(s_dev_name) - 1] = 0;
        s_dev_open = 1;
        return 1;
    }

    if (s_is_mni) {
        /* The MNI driver is a library; reading its stats never touches the
         * chip, so this is safe even while Miami drives it. */
        s_mni = open_resident_lib(FilePart((CONST_STRPTR)s_dev_name));
        if (!s_mni) return 0;
        s_dev_open = 1;
        return 1;
    }

    /* 1.1 created a new port and IORequest on every failed attempt and never
     * freed them (a signal bit and memory lost every tick): create them once. */
    if (!s_devPort) s_devPort = CreateMsgPort();
    if (!s_devPort) return 0;
    if (!s_req) s_req = (struct IOSana2Req *)CreateIORequest(s_devPort, sizeof(struct IOSana2Req));
    if (!s_req) return 0;
    /* Shared open, no buffer management needed for stats queries. */
    if (!open_resident_dev(FilePart((CONST_STRPTR)s_dev_name), (struct IORequest *)s_req))
        return 0;
    s_dev_open = 1;
    return 1;
}

int main(int argc, char **argv)
{
    struct MsgPort     *timerPort = NULL;
    struct timerequest *timerIO   = NULL;
    struct Window      *win       = NULL;
    struct Gadget      *lb_gad    = NULL;
    struct Task        *me;
    BYTE  old_pri     = 0;
    int   pri_changed = 0, timer_open = 0, timer_sent = 0, rows_built = 0;
    int   rc = RETURN_FAIL, arg = 1;

    /* Args: [device.name] [seconds]  (both optional, any order-ish: a numeric
     * arg is the interval, otherwise it's the device name). */
    for (; arg < argc && argv[arg]; arg++) {
        int v = atoi(argv[arg]);
        if (v >= REFRESH_SECS_MIN && v <= REFRESH_SECS_MAX && argv[arg][0] >= '0' && argv[arg][0] <= '9')
            s_refresh_secs = v;
        else {
            strncpy(s_dev_name, argv[arg], sizeof(s_dev_name) - 1);
            s_dev_name[sizeof(s_dev_name) - 1] = 0;
            s_name_given = 1;
        }
    }
    s_is_mni = is_mni_name(s_dev_name);

    SysBase         = *(struct ExecBase **)4UL;
    /* 1.2: before the first goto - the cleanup empties this list; up to 1.1 a
     * missing library or timer sent it RemHead on an unset list (address 0). */
    NewList(&s_list);
    DOSBase         = (struct DosLibrary    *)OpenLibrary((CONST_STRPTR)"dos.library", 37);
    IntuitionBase   = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 37);
    ListBrowserBase =                         OpenLibrary((CONST_STRPTR)"gadgets/listbrowser.gadget", 0);
    if (!DOSBase || !IntuitionBase || !ListBrowserBase) goto cleanup;   /* 1.2: FilePart needs dos */

    me = FindTask(NULL);
    old_pri = SetTaskPri(me, TOOL_PRI);
    pri_changed = 1;

    timerPort = CreateMsgPort();
    if (!timerPort) goto cleanup;
    timerIO = (struct timerequest *)CreateIORequest(timerPort, sizeof(struct timerequest));
    if (!timerIO) goto cleanup;
    timer_open = (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_VBLANK,
                             (struct IORequest *)timerIO, 0) == 0);

    open_dev();   /* may fail if device not loaded yet; retried each tick */

    snprintf(s_title, sizeof(s_title), "%s Statistics", s_dev_name);

    win = (struct Window *)OpenWindowTags(NULL,
        WA_Left, WIN_LEFT, WA_Top, WIN_TOP, WA_Width, WIN_WIDTH, WA_Height, WIN_HEIGHT,
        WA_MinWidth, 260, WA_MinHeight, 120, WA_MaxWidth, ~0UL, WA_MaxHeight, ~0UL,
        WA_IDCMP, (ULONG)(IDCMP_CLOSEWINDOW | IDCMP_NEWSIZE),
        WA_Flags, (ULONG)(WFLG_CLOSEGADGET | WFLG_DRAGBAR | WFLG_DEPTHGADGET |
                          WFLG_SIZEGADGET | WFLG_ACTIVATE | WFLG_SMART_REFRESH),
        WA_Title, (ULONG)s_title, WA_PubScreen, 0, TAG_DONE);
    if (!win) goto cleanup;

    {
        WORD bw = (WORD)(win->BorderLeft + win->BorderRight);
        WORD bh = (WORD)(win->BorderTop  + win->BorderBottom);
        lb_gad = (struct Gadget *)NewObject(LISTBROWSER_GetClass(), NULL,
            GA_ID, 1, GA_Top, (ULONG)(LONG)win->BorderTop, GA_Left, (ULONG)(LONG)win->BorderLeft,
            GA_RelWidth, (ULONG)(LONG)(-bw), GA_RelHeight, (ULONG)(LONG)(-bh),
            LISTBROWSER_Labels, (ULONG)&s_list, LISTBROWSER_ColumnInfo, (ULONG)s_ci,
            LISTBROWSER_ColumnTitles, (LONG)TRUE, LISTBROWSER_ShowSelected, (LONG)FALSE,
            LISTBROWSER_Separators, (LONG)FALSE, GA_ReadOnly, (LONG)TRUE, TAG_DONE);
    }
    if (!lb_gad) goto cleanup;
    AddGList(win, lb_gad, (UWORD)-1, -1, NULL);
    RefreshGList(lb_gad, win, NULL, -1);

    if (s_dev_open) {
        build_stats_rows(lb_gad, win); rows_built = 2;
        update_stats(lb_gad, win);
    } else {
        show_not_open(lb_gad, win); rows_built = 1;
    }

    if (timer_open) {
        timerIO->tr_node.io_Command = TR_ADDREQUEST;
        timerIO->tr_time.tv_secs = s_refresh_secs; timerIO->tr_time.tv_micro = 0;
        SendIO((struct IORequest *)timerIO); timer_sent = 1;
    }

    {
        ULONG win_sig   = 1UL << win->UserPort->mp_SigBit;
        ULONG timer_sig = timer_open ? (1UL << timerPort->mp_SigBit) : 0UL;
        int   done = 0;
        while (!done) {
            ULONG sig = Wait(win_sig | timer_sig | SIGBREAKF_CTRL_C);
            if (sig & SIGBREAKF_CTRL_C) done = 1;
            if (sig & win_sig) {
                struct IntuiMessage *msg;
                while ((msg = (struct IntuiMessage *)GetMsg(win->UserPort)) != NULL) {
                    ULONG cls = msg->Class;
                    ReplyMsg((struct Message *)msg);
                    if      (cls == IDCMP_CLOSEWINDOW) done = 1;
                    else if (cls == IDCMP_NEWSIZE)     resize_lb(lb_gad, win);
                }
            }
            if (!done && (sig & timer_sig)) {
                WaitIO((struct IORequest *)timerIO);
                if (!s_dev_open) {
                    if (open_dev()) {
                        /* the MNI driver may have been chosen: name it */
                        snprintf(s_title, sizeof(s_title), "%s Statistics", s_dev_name);
                        SetWindowTitles(win, (CONST_STRPTR)s_title, (CONST_STRPTR)~0UL);
                    } else {
                        show_not_open(lb_gad, win);
                    }
                }
                if (s_dev_open) {
                    if (rows_built != 2) { build_stats_rows(lb_gad, win); rows_built = 2; }
                    update_stats(lb_gad, win);
                }
                timerIO->tr_node.io_Command = TR_ADDREQUEST;
                timerIO->tr_time.tv_secs = s_refresh_secs; timerIO->tr_time.tv_micro = 0;
                SendIO((struct IORequest *)timerIO);
            }
        }
    }
    rc = RETURN_OK;

cleanup:
    if (timer_sent) {
        if (!CheckIO((struct IORequest *)timerIO)) AbortIO((struct IORequest *)timerIO);
        WaitIO((struct IORequest *)timerIO);
    }
    if (lb_gad && win) {
        SetGadgetAttrs(lb_gad, win, NULL, LISTBROWSER_Labels, ~0UL, TAG_DONE);
        RemoveGList(win, lb_gad, -1);
        DisposeObject(lb_gad);
    }
    if (ListBrowserBase) free_rows();   /* FreeListBrowserNode needs the gadget library */
    if (win)         CloseWindow(win);
    if (s_is_mni)    { if (s_mni) CloseLibrary(s_mni); }
    else if (s_dev_open) CloseDevice((struct IORequest *)s_req);
    if (s_req)       DeleteIORequest((struct IORequest *)s_req);
    if (s_devPort)   DeleteMsgPort(s_devPort);
    if (timer_open)  CloseDevice((struct IORequest *)timerIO);
    if (timerIO)     DeleteIORequest((struct IORequest *)timerIO);
    if (timerPort)   DeleteMsgPort(timerPort);
    if (pri_changed) SetTaskPri(FindTask(NULL), old_pri);
    if (ListBrowserBase) CloseLibrary(ListBrowserBase);
    if (IntuitionBase)   CloseLibrary((struct Library *)IntuitionBase);
    if (DOSBase)         CloseLibrary((struct Library *)DOSBase);
    return rc;
}
