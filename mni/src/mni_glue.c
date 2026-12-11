/* SPDX-License-Identifier: MPL-2.0
 *
 * wifipi.mni — bridge between the MNI front-end and the WiFiPi SDIO transport.
 *
 * The transport (sdio.c/init.c/packet.c/wifipi.c, compiled from the
 * wifipi.device tree with -DWIFI_MNI) operates on a struct WiFiBase.  The MNI
 * driver OWNS one: the online seam allocates it and runs WiFi_Init (devtree +
 * SDIO + chip + firmware + packet-receiver task), exactly as the device does at
 * OpenDevice — minus the SANA-II unit task (guarded out in init.c).
 *
 *   Phase 1: stubs.                              [done]
 *   Phase 2: wm_hw_online = WiFi_Init + read MAC. [this]
 *   Phase 3: RX  (receiver task -> cbAnnounce/cbDone).
 *   Phase 4: TX  (wm_tx_frame -> BCDC over SDIO).
 *   Phase 5: join (Connect via internal supplicant from Wireless.prefs).
 *
 * mni_call_cb is the real, final implementation (the stack-arg layout is the
 * single most important detail in the whole MNI port).
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME (*(struct ExecBase **)4UL)
#include <proto/exec.h>
#endif

#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>

#include "wifipi_mni.h"

/* Transport (device tree).  Brings in struct WiFiBase, WiFi_Init, the iovar
 * layer, ReportEvents' prototype and the bug() logging macro. */
#include "wifipi.h"
#include "sdio.h"
#include "packet.h"
#include "mbox.h"

#include <devices/sana2.h>           /* IOSana2Req / SANA2IOF_RAW (TX bridge) */
#include <devices/sana2wireless.h>   /* S2INFO_* result tags (scan)           */
#include <utility/tagitem.h>         /* struct TagItem / TAG_DONE             */

/* This file uses the transport's bug() (not emu68/debug.h's Kprintf): both
 * define a static putch and including both headers collides.  Gate it on DEBUG
 * so release builds stay silent, matching the Kprintf gating elsewhere. */
#ifdef DEBUG
#define Kprintf(...) bug(__VA_ARGS__)
#else
#define Kprintf(...) do { } while (0)
#endif

/* Largest RX frame we will hand to Miami: Ethernet header (14) + the 1500-byte
 * MTU, plus slack.  Anything beyond this is a malformed/underflowed length and
 * is dropped before cbAnnounce (a bogus length panics Miami's mbuf layer). */
#define WM_RX_MAX_FRAME  1600

/* TX request wrapper handed to the SANA sender port.  The IOSana2Req MUST be the
 * first field: the receiver drain / SendGlomDataPacket see it as a plain
 * IOSana2Req, and completion casts the pointer back to this wrapper.  We send in
 * RAW mode with the fully-composed wire frame in 'frame', so SendGlomDataPacket
 * just copies it out via the opener's o_TXFunc (mni_tx_copyfunc). */
struct MniTxIo {
    struct IOSana2Req  io;              /* MUST be first                       */
    struct MNIPktDesc *desc;            /* Miami descriptor -> cbTxDone         */
    UBYTE  frame[MNI_RX_BUF_LEN];       /* composed RAW Ethernet frame          */
};

/* Shared opener the synthetic requests point at.  SendGlomDataPacket only ever
 * touches o_TXFunc, so the rest stays zeroed. */
static struct Opener g_mni_txopener;

/* o_TXFunc: copy 'len' bytes src(a1) -> dest(a0).  Register-arg ABI must match
 * the o_TXFunc typedef (a0/a1/d0).  Plain byte copy so no SysBase is needed. */
static BOOL mni_tx_copyfunc(APTR dest asm("a0"), APTR src asm("a1"), ULONG len asm("d0"))
{
    UBYTE *d = (UBYTE *)dest;
    const UBYTE *s = (const UBYTE *)src;
    while (len--) *d++ = *s++;
    return TRUE;
}

/* Dump n bytes (rounded down to 8) of a frame for diagnostics: enough to show
 * the Ethernet (14) + IP (20) + UDP (8) headers = identifies DHCP src/dst/port. */
static void wm_hexdump(const char *tag, const UBYTE *p, ULONG n)
{
    ULONG i;
    for (i = 0; i + 8 <= n; i += 8)
        Kprintf("[wifimni] %s+%ld: %02lx %02lx %02lx %02lx %02lx %02lx %02lx %02lx\n",
                (ULONG)tag, i,
                (ULONG)p[i],   (ULONG)p[i+1], (ULONG)p[i+2], (ULONG)p[i+3],
                (ULONG)p[i+4], (ULONG)p[i+5], (ULONG)p[i+6], (ULONG)p[i+7]);
}

/* -----------------------------------------------------------------------
 * Utility the transport expects from the front-end.  In the SANA-II device
 * this lives in device.c (not compiled here); the body is the standard
 * exec NewList, trivial and stable, so provide it directly.
 * ----------------------------------------------------------------------- */
void _NewList(APTR listPTR)
{
    struct List *lh = listPTR;
    lh->lh_Head     = (struct Node *)&(lh->lh_Tail);
    lh->lh_Tail     = NULL;
    lh->lh_TailPred = (struct Node *)&(lh->lh_Head);
}

/* -----------------------------------------------------------------------
 * Callback invocation — SAS/C stack-args convention with A6 = library base.
 * The argument layout is critical: the callee reads its argument at 4(sp), so
 * 'desc' must be the LAST push before jsr.  Reused verbatim from genet.mni;
 * do not "simplify" (this was the root cause of the frag=0 / mtocl panics).
 * ----------------------------------------------------------------------- */
LONG mni_call_cb(APTR fn, struct MNIPktDesc *desc, struct WiFiPiMNIBase *base)
{
    register LONG ret    asm("d0");
    register APTR rfn    asm("a2") = fn;
    register APTR rdesc  asm("d2") = (APTR)desc;
    register APTR rbase  asm("d3") = (APTR)base;

    asm volatile (
        "move.l a6,-(sp)\n\t"
        "move.l %2,-(sp)\n\t"
        "move.l %3,a6\n\t"
        "jsr    (%1)\n\t"
        "addq.l #4,sp\n\t"
        "move.l (sp)+,a6"
        : "=r"(ret)
        : "r"(rfn), "r"(rdesc), "r"(rbase)
        : "d1", "a0", "a1", "cc", "memory"
    );
    return ret;
}

/* -----------------------------------------------------------------------
 * ReportEvents — packet.c's ProcessEvent calls this on connection state
 * changes (CONNECT/DISCONNECT/ERROR).  The SANA-II device delivers them to its
 * openers; the MNI driver has none, so this is a bridge point.  Phase 2: a
 * no-op (connection state is read from unit->wu_Flags directly).  Phase 5 will
 * mirror CONNECT/DISCONNECT into the MNI stats / a Miami notification.
 * Signature must match wifipi.h.
 * ----------------------------------------------------------------------- */
void ReportEvents(struct WiFiUnit *unit, ULONG eventSet)
{
    (void)unit; (void)eventSet;
}

/* Single MNI instance (Miami opens one interface).  Set by wm_hw_online so the
 * transport's RX path can reach the MNI client without threading a back-pointer
 * through struct WiFiBase. */
static struct WiFiPiMNIBase *g_mni_base = NULL;

#ifdef DEBUG
/* Per-online-session RX trace: log limiters and counters for mni_rx_deliver.
 * Reset by MNI_15 (wm_dbg_rx_reset), printed by MNI_16 (wm_dbg_rx_summary). */
static ULONG dbgLogRx, dbgLogType, dbgLogAnn, dbgLogDump;
static ULONG dbgSeen, dbgBig, dbgOffline, dbgType, dbgReject, dbgOk;
static ULONG dbgT0;
#define DBG_RX(x) (x)

/* BCM2835/2711 system timer CLO (free-running 1 MHz), as mapped by Emu68 --
 * the same register sdio.c/packet.c use for their delays. */
#define DBG_TIMER_CLO() LE32(*(volatile ULONG *)0xf2003004)

ULONG wm_dbg_ms(void)
{
    return (DBG_TIMER_CLO() - dbgT0) / 1000;
}

void wm_dbg_rx_reset(void)
{
    dbgLogRx = dbgLogType = dbgLogAnn = dbgLogDump = 0;
    dbgSeen = dbgBig = dbgOffline = dbgType = dbgReject = dbgOk = 0;
    dbgT0 = DBG_TIMER_CLO();
}

void wm_dbg_rx_summary(struct WiFiPiMNIBase *base)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    Kprintf("[wifimni] session RX: seen=%ld delivered=%ld | drop: oversize=%ld "
            "not-online=%ld type=%ld rejected=%ld\n",
            (LONG)dbgSeen, (LONG)dbgOk, (LONG)dbgBig, (LONG)dbgOffline,
            (LONG)dbgType, (LONG)dbgReject);
    Kprintf("[wifimni] totals since load: rx=%ld rxdrop=%ld tx=%ld\n",
            (LONG)priv->stats.gms_RxPackets, (LONG)priv->stats.gms_RxDropped,
            (LONG)priv->stats.gms_TxPackets);
}
#else
#define DBG_RX(x) ((void)0)
#endif

/* -----------------------------------------------------------------------
 * RX delivery — called by the PIO receiver task (packet.c ProcessDataPacket)
 * for each received Ethernet frame.  Hands it to the Miami client via the
 * cbAnnounce/cbDone protocol.  Logic mirrors genet.mni's HW-validated RX path;
 * the only difference is the frame source (here: the receiver task's buffer).
 * Runs in the receiver-task context (callbacks from task context are legal).
 * ----------------------------------------------------------------------- */
void mni_rx_deliver(struct WiFiBase *wb, UBYTE *frame, ULONG frameLen)
{
    struct WiFiPiMNIBase *base = g_mni_base;
    struct WiFiPiMNIPrivate *priv;
    struct MNIClient *cl;
    struct MNIPktDesc *d;
    struct MNIFrag *frag;
    ULONG type, remaining, i;
    UBYTE *src;

    (void)wb;
    if (!base)
        return;
    priv = &base->wm_Private;
    cl   = &priv->client;
    d    = &priv->rxDesc;                 /* PERSISTENT (never on the stack) */

#ifdef DEBUG
    dbgSeen++;
    if (dbgLogRx < 16) { dbgLogRx++;
        Kprintf("[wifimni] rx: len=%ld type=%lx online=%ld etCount=%ld\n",
                (LONG)frameLen,
                (ULONG)(((ULONG)frame[12] << 8) | frame[13]),
                (LONG)cl->online, (LONG)cl->etCount); }
#endif

    /* Reject an implausible length BEFORE announcing to Miami.  The transport
     * computes frameLen from a glom-deframe subtraction; a malformed sub-frame
     * could yield a wild value, and announcing that to Miami (which allocates
     * an mbuf cluster from it) panics its mbuf layer ("mtocl ... invalid
     * address").  MTU is 1500, so a real frame never exceeds 14+1500. */
    if (frameLen > WM_RX_MAX_FRAME) {
        static ULONG nBig = 0;
        priv->stats.gms_RxDropped++;
        DBG_RX(dbgBig++);
        if (nBig < 8) { nBig++;
            Kprintf("[wifimni] rx: DROP bogus len=%lu (>%ld) - guarded mtocl panic\n",
                    (unsigned long)frameLen, (LONG)WM_RX_MAX_FRAME); }
        return;
    }

    if (!cl->online || !cl->cbAnnounce || frameLen < 14) {
        priv->stats.gms_RxDropped++;
        DBG_RX(dbgOffline++);
        return;
    }

    type = ((ULONG)frame[12] << 8) | frame[13];

#ifdef DEBUG
    /* Every ARP frame, registered or not, with no log limit: ARP is rare, and
     * whether replies reach us is what separates a good online from a bad one. */
    if (type == 0x806 && frameLen >= 48) {
        Kprintf("[wifimni] t=%ld ARP RX len=%ld\n", (LONG)wm_dbg_ms(), (LONG)frameLen);
        wm_hexdump("ARPRX", frame, 48);
    }
#endif

    /* Ethertype filter — Miami registers the types it wants (MNI_17). */
    for (i = 0; i < cl->etCount; i++)
        if (cl->ethertypes[i] == type)
            break;
    if (i == cl->etCount) {
#ifdef DEBUG
        dbgType++;
        if (dbgLogType < 8) { dbgLogType++;
            Kprintf("[wifimni] rx: type=%lx not registered -> drop\n", type); }
#endif
        priv->stats.gms_RxDropped++;
        return;
    }

    /* Fill the per-packet descriptor fields (am7990 RX layout). */
    for (i = 0; i < 6; i++) {
        d->dstMac[i] = frame[i];
        d->srcMac[i] = frame[6 + i];
    }
    d->flags = 0;
    if (d->dstMac[0] == 0xFF && d->dstMac[1] == 0xFF && d->dstMac[2] == 0xFF &&
        d->dstMac[3] == 0xFF && d->dstMac[4] == 0xFF && d->dstMac[5] == 0xFF)
        d->flags = MNI_PKTF_BROADCAST;
    else if (d->dstMac[0] & 0x01)
        d->flags = MNI_PKTF_MULTICAST;

    /* 1.6: no multicast to Miami before it has an address.  Twice (A1200/CM4,
     * 26.10.2026) Miami froze for good when the FIRST frame it got after the
     * join - before its DHCP had finished - was an mDNS packet to 224.0.0.251
     * from another host; its own DHCP offer as the first frame was always
     * fine.  The AP delivers IP multicast as a UNICAST frame to our MAC, so
     * the IPv4 destination must be checked, not only the Ethernet one.
     * clientHasAddr is set by MNI_13 when Miami sends ARP or IPv4 with a
     * non-zero source; from then on everything is delivered as before. */
    if (!priv->clientHasAddr) {
        int mc = (d->flags & MNI_PKTF_MULTICAST) != 0;
        if (!mc && type == 0x800 && frameLen >= 34 && (frame[30] & 0xF0) == 0xE0)
            mc = 1;                                   /* IPv4 dst 224.0.0.0/4 */
        if (mc) {
#ifdef DEBUG
            static ULONG nMc = 0;
            if (nMc < 8) { nMc++;
                Kprintf("[wifimni] t=%ld rx: multicast (type=%lx len=%ld l2mc=%ld) before Miami has an address -> held back\n",
                        (LONG)wm_dbg_ms(), type, (LONG)frameLen, (LONG)((d->flags & MNI_PKTF_MULTICAST) != 0)); }
#endif
            priv->stats.gms_RxDropped++;
            return;
        }
    }

    d->ethertype = type;
    d->status    = 0;
    d->length    = frameLen - 14;
    d->cookie    = cl->cookie;
    d->fragList  = NULL;

    /* Announce: client returns 0 to accept and sets d->fragList to its RX buffer. */
    {
        LONG acc = mni_call_cb((APTR)cl->cbAnnounce, d, base);
#ifdef DEBUG
        if (dbgLogAnn < 16) { dbgLogAnn++;
            Kprintf("[wifimni] t=%ld rx: announce type=%lx len=%ld -> %ld frag=%lx\n",
                    (LONG)wm_dbg_ms(), type, (LONG)d->length, acc, (ULONG)d->fragList); }
#endif
        if (acc != 0) {
            priv->stats.gms_RxDropped++;
            DBG_RX(dbgReject++);
            return;
        }
#ifdef DEBUG
        dbgOk++;
        if (dbgLogDump < 3 && frameLen >= 48) { dbgLogDump++; wm_hexdump("RX", frame, 48); }
#endif
    }

    priv->stats.gms_RxPackets++;
    priv->stats.gms_RxBytes += frameLen;

    /* Copy payload (after the 14-byte header) into the client's frag chain. */
    src = frame + 14;
    remaining = d->length;
    for (frag = (struct MNIFrag *)d->fragList;
         frag && remaining;
         frag = frag->next) {
        ULONG n = frag->len;
        if (n > remaining) n = remaining;
        CopyMem((APTR)src, frag->data, n);
        src       += n;
        remaining -= n;
    }

    if (cl->cbDone)
        mni_call_cb((APTR)cl->cbDone, d, base);
}

/* -----------------------------------------------------------------------
 * Online seam — bring the radio up.
 * ----------------------------------------------------------------------- */
/* Idempotent: bring the chip up (devtree + SDIO + firmware/CLM + receiver task)
 * and read the station address — WITHOUT associating.  Triggered at MNI_5 (real
 * client open) so the MAC is available when Miami queries MNI_7 before online,
 * mirroring the SANA-II device which inits at OpenDevice. */
LONG wm_chip_init(struct WiFiPiMNIBase *base)
{
    struct ExecBase *SysBase = base->wm_SysBase;
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb;

    g_mni_base = base;                   /* RX path reaches the client via this */

    if (priv->wm_WiFiBase)
        return 0;                        /* already up */

    wb = AllocMem(sizeof(struct WiFiBase), MEMF_PUBLIC | MEMF_CLEAR);
    if (!wb) {
        Kprintf("[wifimni] chip_init: no memory for WiFiBase\n");
        return -1;
    }

    /* devtree + SDIO + chip_init + firmware/CLM + packet-receiver task.
     * (init.c skips the SANA unit task under -DWIFI_MNI but still allocates the
     * unit, so ProcessEvent/RX state is valid.) */
    WiFi_Init(wb, 0, SysBase);

    if (!wb->w_SDIO || !wb->w_Unit) {
        /* w_SDIO NULL = sdio_init failed; w_Unit NULL = chip_init (firmware)
         * failed.  Neither starts a task or an interrupt, so the base and its
         * pool can go; the next MNI_5/MNI_15 retries from scratch. */
        Kprintf("[wifimni] chip_init: WiFi_Init failed (sdio %lx unit %lx)\n",
                (ULONG)wb->w_SDIO, (ULONG)wb->w_Unit);
        if (wb->w_DosBase)     CloseLibrary((struct Library *)wb->w_DosBase);
        if (wb->w_UtilityBase) CloseLibrary((struct Library *)wb->w_UtilityBase);
        if (wb->w_MemPool)     DeletePool(wb->w_MemPool);
        FreeMem(wb, sizeof(struct WiFiBase));
        return -1;
    }

    priv->wm_WiFiBase = (APTR)wb;

    /* Load + parse ENV:SYS/Wireless.prefs into wb->w_NetworkConfig (SSID/PSK/
     * country).  The SANA-II device does this in StartUnit (the unit task the
     * MNI skips), so it must be done here — otherwise wifi_bring_up has no SSID
     * and skips the join (no association). */
    wifi_load_prefs(wb);

    /* TX request pool routed through the SANA sender port (~32 * 2KB = 64KB). */
    if (!priv->txio) {
        priv->txio = AllocMem(MNI_TXIO_SLOTS * sizeof(struct MniTxIo),
                              MEMF_PUBLIC | MEMF_CLEAR);
        if (!priv->txio) {
            Kprintf("[wifimni] chip_init: no memory for TX pool\n");
            return -1;
        }
    }
    priv->txioProd = priv->txioCons = 0;
    g_mni_txopener.o_TXFunc = mni_tx_copyfunc;

    /* Read the station address the firmware came up with. */
    PacketGetVar(wb->w_SDIO, "cur_etheraddr", priv->macAddress, 6);
    Kprintf("[wifimni] chip_init: MAC %02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n",
            (ULONG)priv->macAddress[0], (ULONG)priv->macAddress[1],
            (ULONG)priv->macAddress[2], (ULONG)priv->macAddress[3],
            (ULONG)priv->macAddress[4], (ULONG)priv->macAddress[5]);

    /* Publish the connection-log ring so 'wifilog' can read it (the MNI driver
     * has no SANA-II WIFIPI_GETCONNLOG command).  A public named SignalSemaphore
     * whose clp_Log points at this WiFiBase's live ring; wifilog FindSemaphore's
     * it and copies new lines under Forbid. */
    if (!priv->wm_ConnLogPub) {
        struct WiFiPiConnLogPublic *pub =
            AllocMem(sizeof(struct WiFiPiConnLogPublic), MEMF_PUBLIC | MEMF_CLEAR);
        if (pub) {
            InitSemaphore(&pub->clp_Sem);
            pub->clp_Sem.ss_Link.ln_Name = (char *)WIFIPI_CONNLOG_SEM_NAME;
            pub->clp_Sem.ss_Link.ln_Pri  = 0;
            pub->clp_Magic = WIFIPI_CONNLOG_MAGIC;
            pub->clp_Log   = &wb->w_ConnLog;
            AddSemaphore(&pub->clp_Sem);
            priv->wm_ConnLogPub = pub;
            Kprintf("[wifimni] connlog published as '%s'\n",
                    (ULONG)WIFIPI_CONNLOG_SEM_NAME);
        }
    }
    return 0;
}

/* Re-read the station address from the firmware if it is still all-zero.
 * chip_init reads cur_etheraddr at MNI_5 while the interface is DOWN, which can
 * race the firmware and return zero; this heals it once the chip is responsive. */
void wm_heal_mac(struct WiFiPiMNIBase *base)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb = (struct WiFiBase *)priv->wm_WiFiBase;

    if (!wb || !wb->w_SDIO)
        return;
    if ((priv->macAddress[0] | priv->macAddress[1] | priv->macAddress[2] |
         priv->macAddress[3] | priv->macAddress[4] | priv->macAddress[5]) != 0)
        return;                          /* already have a non-zero MAC */
    PacketGetVar(wb->w_SDIO, "cur_etheraddr", priv->macAddress, 6);
}

/* Refresh signal strength / noise / connected flag into priv->stats.  Called
 * from mni_20_getstats (LVO -144) in the COMPANION TOOL's task context — a safe
 * non-receiver context (PacketCmdIntGet creates its own reply port + S_LOCKs the
 * SDIO transfer), the same way the SANA device serves S2_GETSIGNALQUALITY from
 * its unit task.  No-op (leaves last values) when offline. */
void wm_refresh_signal(struct WiFiPiMNIBase *base)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb = (struct WiFiBase *)priv->wm_WiFiBase;
    struct WiFiUnit *unit;
    LONG rssi = 0, noise = 0;

    if (!wb || !wb->w_SDIO)
        return;

    wm_heal_mac(base);                   /* re-read MAC if chip_init got zero */

    unit = wb->w_Unit;
    priv->stats.gms_Connected =
        (unit && (unit->wu_Flags & IFF_CONNECTED)) ? 1 : 0;

    if (!priv->stats.gms_Connected)
        return;                          /* RSSI only meaningful when linked */

    PacketCmdIntGet(wb->w_SDIO, BRCMF_C_GET_RSSI,      (ULONG *)&rssi);
    PacketCmdIntGet(wb->w_SDIO, BRCMF_C_GET_PHY_NOISE, (ULONG *)&noise);
    priv->stats.gms_RSSI  = (WORD)rssi;
    priv->stats.gms_Noise = (WORD)noise;
}

/* -----------------------------------------------------------------------
 * Scan-while-online — served via the private LVO -150 (mni_21_scan).
 *
 * Constraint: the escan trigger (StartNetworkScan -> PacketSetVarAsync /
 * PacketCmdIntAsync) skips S_LOCK and so MUST run in the receiver-task context,
 * never the caller's (same rule that governs MNI TX completion).  So wm_scan
 * (caller's task) does NOT fire the escan itself: it builds a synthetic SANA
 * scan request, publishes it for the receiver task to pick up (mni_scan_poll),
 * then blocks on its reply.  The existing escan result path — ProcessEvent
 * (BRCMF_E_ESCAN_RESULT) -> UpdateNetwork -> ReplyMsg on completion — fills the
 * request and wakes us, completely unchanged.  We then flatten the per-network
 * SANA taglists into the caller's flat WiFiPiMNIScanEntry array.
 *
 * One scan at a time (g_mni_scan_busy); a timer.device watchdog guards against
 * an escan that never completes.
 * ----------------------------------------------------------------------- */
static struct IOSana2Req * volatile g_mni_scan_req;    /* receiver pickup slot  */
static volatile int                 g_mni_scan_busy;   /* one scan at a time    */

/* Receiver-task context: fire a pending scan in the correct (S_LOCK-free) place.
 * Called once per receiver wakeup, right after mni_tx_poll. */
void mni_scan_poll(struct SDIO *sdio)
{
    struct WiFiBase *wb   = sdio->s_WiFiBase;
    struct WiFiUnit *unit = wb ? wb->w_Unit : NULL;
    struct IOSana2Req *io;

    if (!unit)
        return;

    Forbid();
    io = g_mni_scan_req;
    if (io && unit->wu_ScanRequest == NULL) {
        g_mni_scan_req = NULL;            /* consume exactly once */
        Permit();
        StartNetworkScan(io);            /* sets wu_ScanRequest=io, fires escan */
        return;
    }
    Permit();
}

LONG wm_scan(struct WiFiPiMNIBase *base, struct WiFiPiMNIScanEntry *buf, ULONG maxEntries)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb = (struct WiFiBase *)priv->wm_WiFiBase;
    struct MsgPort *port = NULL;
    struct IOSana2Req *io = NULL;
    struct timerequest *tr = NULL;
    APTR pool = NULL;
    LONG n = 0;
    int haveTimer = 0;
    int done = 0, timedout = 0;

    if (!buf || maxEntries == 0)
        return -1;
    if (!priv->online || !wb || !wb->w_SDIO || !wb->w_Unit)
        return -1;

    /* Only one scan in flight (single receiver pickup slot + scan request). */
    Forbid();
    if (g_mni_scan_busy) { Permit(); return -2; }
    g_mni_scan_busy = 1;
    Permit();

    port = CreateMsgPort();
    pool = port ? CreatePool(MEMF_ANY | MEMF_PUBLIC, 8192, 4096) : NULL;
    io   = pool ? (struct IOSana2Req *)CreateIORequest(port, sizeof(struct IOSana2Req)) : NULL;
    tr   = io   ? (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest)) : NULL;
    if (!port || !pool || !io || !tr) { n = -3; goto cleanup; }

    if (OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, &tr->tr_node, 0)) {
        n = -3; goto cleanup;
    }
    haveTimer = 1;

    /* Synthetic SANA scan request the existing escan path knows how to fill.
     * StartNetworkScan derives unit/base/sdio from io->ios2_Req.io_Unit and
     * resets DataLength/StatData; UpdateNetwork allocates the result taglists
     * from io->ios2_Data (our pool). */
    io->ios2_Req.io_Unit = (struct Unit *)wb->w_Unit;
    io->ios2_Data        = pool;
    io->ios2_StatData    = NULL;          /* no SSID filter -> full scan */
    io->ios2_DataLength  = 0;

    /* Arm the watchdog, then hand the request to the receiver task. */
    tr->tr_node.io_Command = TR_ADDREQUEST;
    tr->tr_time.tv_sec     = 8;
    tr->tr_time.tv_micro   = 0;
    SendIO(&tr->tr_node);

    Forbid(); g_mni_scan_req = io; Permit();

    /* Block until the escan completes (io replied) or the watchdog fires. */
    while (!done && !timedout) {
        struct Message *m;
        Wait(1UL << port->mp_SigBit);
        while ((m = GetMsg(port)) != NULL) {
            if      (m == (struct Message *)io)          done     = 1;
            else if (m == (struct Message *)&tr->tr_node) timedout = 1;
        }
    }

    if (timedout) {
        /* Retract the request so the receiver stops touching io.  Forbid blocks
         * the receiver task, making the check race-free; then drain any reply
         * it may have posted just before. */
        struct Message *m;
        Forbid();
        if (g_mni_scan_req == io)               g_mni_scan_req = NULL;
        Permit();
        /* Shared packet.c since CAOSwifi.device 1.11: the receiver works on the
         * scan in flight with wu_ScanSem held (it allocates from our pool, and a
         * Forbid does not reliably cover AllocPooled - exec.doc), so the request
         * is taken back with the semaphore held too.  Not yet run on a machine:
         * CAOSwifi.mni has not been rebuilt with this change. */
        ObtainSemaphore(&wb->w_Unit->wu_ScanSem);
        if (wb->w_Unit->wu_ScanRequest == io)   wb->w_Unit->wu_ScanRequest = NULL;
        ReleaseSemaphore(&wb->w_Unit->wu_ScanSem);
        while ((m = GetMsg(port)) != NULL) { /* discard late io reply */ }
    } else {
        /* Completed: cancel the still-pending watchdog. */
        AbortIO(&tr->tr_node);
        WaitIO(&tr->tr_node);
    }

    /* Flatten the accumulated per-network taglists (built by UpdateNetwork). */
    {
        struct TagItem **networks = io->ios2_StatData;
        ULONG count = io->ios2_DataLength;
        ULONG i;
        for (i = 0; i < count && (ULONG)n < maxEntries; i++) {
            struct TagItem *t = networks ? networks[i] : NULL;
            struct TagItem *ti;
            const char  *ssid  = NULL;
            const UBYTE *bssid = NULL;
            WORD  sig  = 0;
            UWORD ch   = 0, band = 0;
            int j;

            if (!t)
                continue;
            for (ti = t; ti->ti_Tag != TAG_DONE; ti++) {
                switch (ti->ti_Tag) {
                    case S2INFO_SSID:    ssid  = (const char *)ti->ti_Data;            break;
                    case S2INFO_Signal:  sig   = (WORD)ti->ti_Data;                    break;
                    case S2INFO_Channel: ch    = (UWORD)ti->ti_Data;                   break;
                    case S2INFO_Band:    band  = (ti->ti_Data == S2BAND_A) ? 1 : 0;    break;
                    case S2INFO_BSSID:   bssid = (const UBYTE *)ti->ti_Data;           break;
                }
            }
            if (!ssid || !ssid[0])
                continue;

            for (j = 0; j < 33 && ssid[j]; j++) buf[n].se_SSID[j] = ssid[j];
            buf[n].se_SSID[j] = 0;
            buf[n].se_Signal  = sig;
            buf[n].se_Channel = ch;
            buf[n].se_Band    = band;
            for (j = 0; j < 6; j++) buf[n].se_BSSID[j] = bssid ? bssid[j] : 0;
            n++;
        }
    }
    Kprintf("[wifimni] scan: %ld network(s)%s\n", (LONG)n,
            (ULONG)(timedout ? " (timed out)" : ""));

cleanup:
    if (haveTimer) CloseDevice(&tr->tr_node);
    if (tr)   DeleteIORequest(&tr->tr_node);
    if (io)   DeleteIORequest((struct IORequest *)io);
    if (pool) DeletePool(pool);
    if (port) DeleteMsgPort(port);
    Forbid(); g_mni_scan_busy = 0; Permit();
    return n;
}

static void wm_wait_for_join(struct WiFiBase *wb);

LONG wm_hw_online(struct WiFiPiMNIBase *base)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb;
    LONG rc;

    rc = wm_chip_init(base);             /* no-op if MNI_5 already did it */
    if (rc != 0)
        return rc;

    wb = (struct WiFiBase *)priv->wm_WiFiBase;

    /* Full firmware bring-up + join via the firmware's internal supplicant,
     * using the credentials ParseConfig already read from ENV:Sys/Wireless.prefs
     * during WiFi_Init.  Shared with the SANA-II device (wifi_connect.c). */
    Kprintf("[wifimni] hw_online: bringing radio up + joining...\n");
    wifi_bring_up(wb->w_SDIO);

    /* Re-read the station address now the interface is UP.  chip_init's read
     * happens at MNI_5 while the interface is still DOWN and can race the
     * firmware (returning zero); the SANA device likewise re-reads it in
     * CONFIGINTERFACE after bring-up. */
    PacketGetVar(wb->w_SDIO, "cur_etheraddr", priv->macAddress, 6);
    Kprintf("[wifimni] hw_online: MAC %02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n",
            (ULONG)priv->macAddress[0], (ULONG)priv->macAddress[1],
            (ULONG)priv->macAddress[2], (ULONG)priv->macAddress[3],
            (ULONG)priv->macAddress[4], (ULONG)priv->macAddress[5]);

    /* 1.6: wait for the join before reporting online.  wifi_bring_up only
     * STARTS the association; the SANA device returns at once too, but Miami
     * reacts to an MNI online by sending its DHCP discover immediately - into
     * the void, ~3 s before the link exists (measured: MNI_15 at t=56 ms,
     * E_LINK up at ~2.8 s) - and then idles until its 3-s retry.  That idle
     * window is where the freeze above happened.  Wait up to WM_JOIN_WAIT_MS
     * for E_LINK up, then up to WM_KEY_WAIT_MS more for the WPA handshake
     * (open networks never set w_SupKeyed; the short extra wait just passes).
     * On timeout online is reported anyway, as before (Miami retries DHCP;
     * the auto-rejoin keeps trying). */
    wm_wait_for_join(wb);
    return 0;
}

#define WM_JOIN_WAIT_MS   15000
#define WM_KEY_WAIT_MS     2000
#define WM_WAIT_STEP_MS      50

static void wm_wait_for_join(struct WiFiBase *wb)
{
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *tr = port ? (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest)) : NULL;
    ULONG waited = 0, keywait = 0;

    if (!tr || OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, &tr->tr_node, 0)) {
        Kprintf("[wifimni] hw_online: no timer, not waiting for the join\n");
        if (tr)   DeleteIORequest(&tr->tr_node);
        if (port) DeleteMsgPort(port);
        return;
    }
    while (wb->w_Unit && !(wb->w_Unit->wu_Flags & IFF_CONNECTED) && waited < WM_JOIN_WAIT_MS) {
        tr->tr_node.io_Command = TR_ADDREQUEST;
        tr->tr_time.tv_secs = 0;
        tr->tr_time.tv_micro = WM_WAIT_STEP_MS * 1000;
        DoIO(&tr->tr_node);
        waited += WM_WAIT_STEP_MS;
    }
    while (wb->w_Unit && (wb->w_Unit->wu_Flags & IFF_CONNECTED) && !wb->w_SupKeyed && keywait < WM_KEY_WAIT_MS) {
        tr->tr_node.io_Command = TR_ADDREQUEST;
        tr->tr_time.tv_secs = 0;
        tr->tr_time.tv_micro = WM_WAIT_STEP_MS * 1000;
        DoIO(&tr->tr_node);
        keywait += WM_WAIT_STEP_MS;
    }
    Kprintf("[wifimni] t=%ld hw_online: join wait %ld ms (%s), key wait %ld ms (%s)\n",
            (LONG)wm_dbg_ms(), waited,
            (ULONG)((wb->w_Unit && (wb->w_Unit->wu_Flags & IFF_CONNECTED)) ? "link up" : "NO LINK, reporting online anyway"),
            keywait, (ULONG)(wb->w_SupKeyed ? "keyed" : "not keyed"));
    CloseDevice(&tr->tr_node);
    DeleteIORequest(&tr->tr_node);
    DeleteMsgPort(port);
}

/* -----------------------------------------------------------------------
 * Offline seam.  Drop the association and bring the MAC down, returning the
 * chip to its cold-start (DOWN) state.  Miami re-runs the FULL wifi_bring_up on
 * every MNI_15 (online), and a number of iovars — notably "country" — only
 * apply while the interface is DOWN.  Leaving the interface UP across an
 * offline/online cycle made the next bring-up fail those iovars with
 * BCME_NOTDOWN (cosmetic on re-associate, but the regulatory domain silently
 * wouldn't re-apply).  Bringing it down here makes re-online identical to a
 * cold online.  The SDIO bus + receiver task stay up (torn down only at
 * Expunge); only the MAC is cycled.
 * ----------------------------------------------------------------------- */
void wm_hw_offline(struct WiFiPiMNIBase *base)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb = (struct WiFiBase *)priv->wm_WiFiBase;
    struct SDIO *sdio;

    if (!wb || !wb->w_SDIO) {
        Kprintf("[wifimni] hw_offline: not up\n");
        return;
    }
    sdio = wb->w_SDIO;

    Kprintf("[wifimni] hw_offline: disassoc + interface down\n");

    /* Deliberate offline: disarm the auto-rejoin BEFORE the disassoc below
     * triggers its link-down event in the receiver task. */
    wb->w_RejoinIntent = 0;
    wb->w_RejoinPending = 0;
    wb->w_RejoinInFlight = 0;
    wb->w_RejoinMisses = 0;

    PacketCmdInt(sdio, BRCMF_C_DISASSOC, 0);   /* leave the AP cleanly      */
    PacketCmdInt(sdio, BRCMF_C_DOWN, 0);       /* MAC down -> DOWN-only OK   */
}

/* -----------------------------------------------------------------------
 * Expunge teardown — stop the receiver task BEFORE freeing the WiFiBase it
 * references, then release transport resources.
 * ----------------------------------------------------------------------- */
void wm_hw_cleanup(struct WiFiPiMNIBase *base)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb = (struct WiFiBase *)priv->wm_WiFiBase;
    struct MsgPort *port;
    struct timerequest *tr = NULL;

    if (!wb)
        return;

    Kprintf("[wifimni] hw_cleanup: stopping receiver + freeing transport\n");

    port = CreateMsgPort();
    if (port) {
        tr = (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest));
        if (tr)
            OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK,
                       (struct IORequest *)tr, 0);
    }

    if (wb->w_SDIO && wb->w_SDIO->s_ReceiverTask)
        Signal(wb->w_SDIO->s_ReceiverTask, SIGBREAKF_CTRL_C);

    /* Wait for the receiver task to clear itself (packet.c sets it NULL). */
    while (wb->w_SDIO && wb->w_SDIO->s_ReceiverTask != 0) {
        if (tr) {
            tr->tr_time.tv_secs  = 0;
            tr->tr_time.tv_micro = 250000;
            tr->tr_node.io_Command = TR_ADDREQUEST;
            DoIO((struct IORequest *)tr);
        }
    }

    if (tr) {
        CloseDevice((struct IORequest *)tr);
        DeleteIORequest((struct IORequest *)tr);
    }
    if (port)
        DeleteMsgPort(port);

    /* Unpublish the connection-log anchor BEFORE freeing the WiFiBase its
     * clp_Log points into.  Under Forbid so it pairs with wifilog's reader
     * (which finds + copies under Forbid): once we hold Forbid no reader can be
     * mid-copy, and after RemSemaphore none can find it. */
    if (priv->wm_ConnLogPub) {
        struct WiFiPiConnLogPublic *pub = priv->wm_ConnLogPub;
        Forbid();
        pub->clp_Log   = NULL;
        pub->clp_Magic = 0;
        RemSemaphore(&pub->clp_Sem);
        Permit();
        FreeMem(pub, sizeof(struct WiFiPiConnLogPublic));
        priv->wm_ConnLogPub = NULL;
    }

#ifndef WIFI_KEEP_WLON
    /* 1.9 (10.12.2026): left out by default (build.py defines WIFI_KEEP_WLON, as
     * CAOSwifi.device 1.13): on the Pi 3A+ this line also powers Bluetooth, so
     * switching it off here killed a running Bluetooth stack (BoingTooth:
     * "Hardware Error").  WiFi_Init now leaves a raised line on and resets the
     * card by CMD52 (CCCR RES, WIFI_SDIO_RESET in sdio.c) instead; tested with
     * the SANA-II device only (A500 Pi 4, A2000 Pi 3A+), NOT yet under Miami.
     * The text below describes the old behaviour (build.py --pulse-wlon).
     *
     * Power the radio off (WL_ON = ext GPIO 1 low) while unloading.  WiFi_Init's
     * reset is an off/on pair of mailbox calls that keeps WL_ON low for only
     * ~200 us (measured, A500/Pi3, 2026-10-12): on a reload that did not
     * reliably reset a chip still running from the previous session -- CMD5
     * then timed out (sdio_init "Not a SDIO card") or answered with an OCR
     * different from cold boot.  Off here, the chip stays unpowered until
     * the next WiFi_Init switches it on.  Needs only the mailbox; the
     * receiver task is stopped, so nothing talks to the chip any more. */
    if (wb->w_Request && wb->w_MailBox)
        set_extgpio_state(1, 0, wb);
#endif

    if (wb->w_DosBase)     CloseLibrary((struct Library *)wb->w_DosBase);
    if (wb->w_UtilityBase) CloseLibrary((struct Library *)wb->w_UtilityBase);
    if (wb->w_MemPool)     DeletePool(wb->w_MemPool);

    FreeMem(wb, sizeof(struct WiFiBase));
    priv->wm_WiFiBase = NULL;
    if (priv->txio) {
        FreeMem(priv->txio, MNI_TXIO_SLOTS * sizeof(struct MniTxIo));
        priv->txio = NULL;
    }
    g_mni_base = NULL;
}

/* -----------------------------------------------------------------------
 * TX path (option 3: route through the SANA sender port).
 *
 * MNI_13 composes the wire frame into a pooled synthetic IOSana2Req and PutMsg's
 * it to sdio->s_SenderPort — exactly as the SANA device's Do_CMD_WRITE does.
 * The receiver loop's EXISTING drain (packet.c) then does all the hard work,
 * unchanged: it credit-gates on the firmware TX window, batches many queued
 * frames into ONE glom superframe (one SDIO transaction), and sends via
 * SendGlomDataPacket.  On completion SendGlomDataPacket calls mni_tx_complete_io
 * (WIFI_MNI build) instead of ReplyMsg, firing cbTxDone in the receiver task.
 *
 * This is the path wifipi.device uses to serve FTP/Samba without stalling.
 * Every earlier attempt re-implemented that drain badly; here we reuse it, so
 * TX inherits its proven credit flow, batching and wake behaviour.  All Miami
 * callbacks (RX cbAnnounce/cbDone AND cbTxDone) run in the one receiver task.
 * ----------------------------------------------------------------------- */

/* Receiver-loop hook (packet.c:1089).  TX is now driven by the sender drain, so
 * there is nothing to pump here; kept so the call site is unchanged. */
void mni_tx_poll(struct SDIO *sdio)
{
    (void)sdio;
}

/* Completion, called by SendGlomDataPacket (packet.c) for each sent request, in
 * the RECEIVER TASK.  Fires cbTxDone (serialised with RX delivery in this task;
 * Forbid guards against Miami's MNI_13) and frees the pool slot (strict FIFO). */
void mni_tx_complete_io(struct IOSana2Req *io)
{
    struct WiFiPiMNIBase *base = g_mni_base;
    struct MniTxIo *t = (struct MniTxIo *)io;   /* io is the first field */
    struct WiFiPiMNIPrivate *priv;
    struct MNIClient *cl;

    if (!base)
        return;
    priv = &base->wm_Private;
    cl   = &priv->client;

    priv->stats.gms_TxPackets++;
    priv->stats.gms_TxBytes += io->ios2_DataLength;
    {
        static ULONG nTxD = 0;
        if (nTxD < 12) { nTxD++;
            Kprintf("[wifimni] txdone: len=%ld inflight=%ld\n",
                    (LONG)io->ios2_DataLength,
                    (LONG)(UWORD)(priv->txioProd - priv->txioCons)); }
    }

    Forbid();
    if (cl->cbTxDone)
        mni_call_cb((APTR)cl->cbTxDone, t->desc, base);
    priv->txioCons++;                           /* FIFO free */
    Permit();
}

/* MNI_13 (Miami's task): compose the wire frame into a pooled synthetic
 * IOSana2Req (RAW) and PutMsg it to the SANA sender port.  Returns 1 (queued),
 * -1 (pool full -> backpressure, Miami retries) or -9 (not ready).  Does NOT
 * send or complete — the receiver drain does both. */
LONG mni_tx_submit(struct WiFiPiMNIBase *base, struct MNIClient *cl,
                   struct MNIPktDesc *desc)
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiBase *wb = (struct WiFiBase *)priv->wm_WiFiBase;
    struct MniTxIo *pool = (struct MniTxIo *)priv->txio;
    struct SDIO *sdio;
    struct MniTxIo *t;
    struct MNIFrag *frag;
    UBYTE *p;
    ULONG remaining, wireLen, i;

    if (!wb || !pool)
        return -9;
    sdio = wb->w_SDIO;
    if (!sdio || !sdio->s_SenderPort)
        return -9;

    /* Pool full -> backpressure (Miami retries; the drain frees slots FIFO). */
    if ((UWORD)(priv->txioProd - priv->txioCons) >= MNI_TXIO_SLOTS) {
        static ULONG nQF = 0;
        if ((++nQF & 0xFF) == 0)
            Kprintf("[wifimni] tx: pool full (inflight=%ld seq=%ld max=%ld)\n",
                    (LONG)(UWORD)(priv->txioProd - priv->txioCons),
                    (LONG)sdio->s_TXSeq, (LONG)sdio->s_MaxTXSeq);
        return -1;
    }

    t = &pool[priv->txioProd & (MNI_TXIO_SLOTS - 1)];

    /* Driver-owned descriptor fields (mirrors am7990 / genet.mni MNI_13). */
    desc->cookie = cl->cookie;
    desc->handle = (ULONG)cl;
    for (i = 0; i < 6; i++)
        desc->srcMac[i] = priv->macAddress[i];

    /* Compose the RAW wire frame INTO the pool slot — Miami's fragList is only
     * valid during this call.  dst + src + ethertype + payload, runt-pad to 60. */
    p = t->frame;
    if (desc->flags & MNI_PKTF_BROADCAST) {
        for (i = 0; i < 6; i++) *p++ = 0xFF;
    } else {
        for (i = 0; i < 6; i++) *p++ = desc->dstMac[i];
    }
    for (i = 0; i < 6; i++) *p++ = priv->macAddress[i];
    *p++ = (UBYTE)(desc->ethertype >> 8);
    *p++ = (UBYTE)(desc->ethertype);

    remaining = desc->length;
    for (frag = (struct MNIFrag *)desc->fragList; frag && remaining;
         frag = frag->next) {
        ULONG n = frag->len;
        if (n > remaining) n = remaining;
        CopyMem(frag->data, p, n);
        p         += n;
        remaining -= n;
    }
    wireLen = 14 + desc->length - remaining;
    while (wireLen < 60) { *p++ = 0; wireLen++; }   /* pad runt to Ethernet min */

    /* 1.6: Miami has an address once it sends ARP, or IPv4 with a non-zero
     * source (DHCP discover/request carry 0.0.0.0).  Opens multicast delivery. */
    if (!priv->clientHasAddr) {
        if (desc->ethertype == 0x806 ||
            (desc->ethertype == 0x800 && wireLen >= 34 &&
             (t->frame[26] | t->frame[27] | t->frame[28] | t->frame[29]) != 0)) {
            priv->clientHasAddr = 1;
            Kprintf("[wifimni] t=%ld tx: Miami has an address now (type=%lx) - multicast delivery on\n",
                    (LONG)wm_dbg_ms(), (ULONG)desc->ethertype);
        }
    }

    /* Build the synthetic RAW request the sender drain / SendGlomDataPacket
     * understands: full frame in ios2_Data, RAW so no header is prepended, and
     * our shared opener whose o_TXFunc copies the frame out. */
    t->desc                     = desc;
    desc->status                = 0;
    t->io.ios2_Req.io_Unit      = (struct Unit *)wb->w_Unit;
    t->io.ios2_Req.io_Flags     = SANA2IOF_RAW;
    t->io.ios2_Req.io_Message.mn_ReplyPort = NULL;   /* completion via callback */
    t->io.ios2_Data             = t->frame;
    t->io.ios2_DataLength       = wireLen;
    t->io.ios2_BufferManagement = &g_mni_txopener;
    {
        static ULONG nSub = 0;
        if (nSub < 12) { nSub++;
            Kprintf("[wifimni] tx: submit wireLen=%ld inflight=%ld\n",
                    (LONG)wireLen, (LONG)(UWORD)(priv->txioProd - priv->txioCons));
            if (nSub <= 2 && wireLen >= 48) wm_hexdump("TX", t->frame, 48); }
    }
#ifdef DEBUG
    Kprintf("[wifimni] t=%ld TX type=%lx wireLen=%ld\n",
            (LONG)wm_dbg_ms(), (ULONG)desc->ethertype, (LONG)wireLen);
    if (desc->ethertype == 0x806 && wireLen >= 48)
        wm_hexdump("ARPTX", t->frame, 48);
#endif

    /* Publish the slot, then hand it to the proven sender drain.  No signal: the
     * drain runs on the receiver's RX/timer wakes and sendTransfer keeps them
     * fast — matching wifipi.device, which is what lets packets accumulate into
     * real glom batches instead of one send per wake. */
    Forbid();
    priv->txioProd++;
    Permit();

    PutMsg(sdio->s_SenderPort, (struct Message *)&t->io);
    return 1;
}
