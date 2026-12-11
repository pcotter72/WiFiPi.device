/* SPDX-License-Identifier: MPL-2.0
 *
 * wifipi.mni — MNI dispatch (info / client / params / TX entry points).
 *
 * Adapted from genet.mni's mni_config.c.  The MNI API is client-handle based
 * (decoded from z2-am7990.mni); see wifipi_mni.h.  The hardware-specific work
 * (online/RX/TX) lives behind the wm_hw_* / wm_tx_frame seams in mni_glue.c.
 *
 * Phase 1: full MNI dispatch + identity + Find Boards + client open/close.
 * MNI_15 calls the online seam (a Phase-2 stub for now); MNI_13 reports
 * hw-not-ready until the TX path lands in Phase 4.
 */

#ifdef __INTELLISENSE__
#include <clib/exec_protos.h>
#else
#define __NOLIBBASE__
#define EXEC_BASE_NAME (*(struct ExecBase **)4UL)
#include <proto/exec.h>
#endif

#include <exec/types.h>
#include "wifipi_mni.h"
#include "emu68/debug.h"

/* -------- driver identity (MNI_1) -------------------------------------- */
static const char infoName[]      = "CAOSwifi.mni";
/* "General information" text (info[3]).  Miami renders it verbatim, one
 * physical line per embedded '\n' (it does NOT word-wrap), so keep each
 * segment short enough to fit the requester width. */
static const char infoDesc[]      = "Broadcom CYW43xx SDIO WiFi (Pi/Emu68). Native-MNI front-end over\n"
                                    "the WiFiPi SDIO transport (fork of Michal Schulz's WiFiPi.device).\n"
                                    "Credentials via ENV:Sys/Wireless.prefs (ChangeWPA).";
static const char infoCopyright[] = "(c) 2026 Pedro Cotter, MPL-2.0";
static const char infoVer[]       = "$VER: CAOSwifi.mni 1.9 (10.12.2026) by Pedro Cotter"   /* keep = library.c libIdString */;
static const char infoOptions[]   =
    "SSID=<name> PSK=<pass|64hex> COUNTRY=<cc> (override Wireless.prefs)";

static const char boardName[]     = "Broadcom CYW43xx SDIO WiFi (onboard)";
static const char *boardList[]    = { boardName, (const char *)0 };
static ULONG boardArray[4];

/* -----------------------------------------------------------------------
 * LVO -144 — private stats snapshot for the companion tool.
 * ----------------------------------------------------------------------- */
LONG mni_20_getstats(struct WiFiPiMNIBase *base asm("a6"),
                     UBYTE *buf asm("a0"), ULONG len asm("d0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct WiFiPiMNIStats *st = &priv->stats;
    const UBYTE *src;
    ULONG i, n;

    if (!buf || len < WIFIPI_MNI_STATS_BASELEN)
        return 0;

    /* Refresh connected flag + RSSI/noise from the firmware (safe here: this is
     * the companion tool's task context).  Done in the glue, which owns the
     * transport headers. */
    wm_refresh_signal(base);

    st->gms_Length  = sizeof(struct WiFiPiMNIStats);
    st->gms_Online  = priv->online;
    for (i = 0; i < 6; i++)
        st->gms_Mac[i] = priv->macAddress[i];

    n = (len < sizeof(struct WiFiPiMNIStats)) ? len : sizeof(struct WiFiPiMNIStats);
    src = (const UBYTE *)st;
    for (i = 0; i < n; i++)
        buf[i] = src[i];
    return (LONG)n;
}

/* -----------------------------------------------------------------------
 * LVO -150 — scan for nearby networks while online (companion tool).
 * The real work (synthetic SANA scan request fed to the escan path) lives in
 * the glue, which owns the transport headers.  Returns the network count
 * (>=0), or negative on error (-1 offline/bad args, -2 busy, -3 no resources).
 * ----------------------------------------------------------------------- */
LONG mni_21_scan(struct WiFiPiMNIBase *base asm("a6"),
                 struct WiFiPiMNIScanEntry *buf asm("a0"), ULONG maxEntries asm("d0"))
{
    return wm_scan(base, buf, maxEntries);
}

/* -------- MNI Options parsing (Phase 5 will consume SSID/PSK/COUNTRY) --- */
static void mni_parse_options(struct WiFiPiMNIPrivate *priv, const char *s)
{
    /* PIO transport has no IRQ coalescing; keep fields defined but unused. */
    priv->rxCoalUsecs  = 0;
    priv->rxCoalFrames = 0;
    (void)s;
    /* TODO(Phase 5): parse SSID=/PSK=/COUNTRY= overrides here. */
}

/* -----------------------------------------------------------------------
 * MNI_1 (LVO -30) — driver info.
 * ----------------------------------------------------------------------- */
LONG mni_1_info(struct WiFiPiMNIBase *base asm("a6"), ULONG *info asm("a0"))
{
    (void)base;
    if (!info || info[0] == 0) {
        Kprintf("[wifimni] MNI_1: info=%lx [0]=0 -> -1\n", (ULONG)info);
        return -1;
    }
    Kprintf("[wifimni] MNI_1: info=%lx in[1]=%lx\n", (ULONG)info, info[1]);

    info[1] = 3;                        /* API code (am7990 writes 3) */
    info[2] = (ULONG)infoName;
    info[3] = (ULONG)infoDesc;
    info[4] = (ULONG)infoCopyright;
    info[5] = (ULONG)infoVer;
    info[6] = (ULONG)boardList;
    info[7] = (ULONG)infoOptions;
    return 0;
}

/* -----------------------------------------------------------------------
 * MNI_2 (LVO -36) — unit parameters {addrFieldSize, MTU, valid}.
 * ----------------------------------------------------------------------- */
LONG mni_2_params(struct WiFiPiMNIBase *base asm("a6"),
                  ULONG ver asm("d0"), ULONG _d1 asm("d1"), ULONG *buf asm("a0"))
{
    (void)base; (void)_d1;
    Kprintf("[wifimni] MNI_2: ver=%lx buf=%lx\n", ver, (ULONG)buf);
    if (ver == 0 || ver > 3)
        return -1;
    if (buf) {
        buf[0] = 48;      /* 48-bit Ethernet address */
        buf[1] = 1500;    /* MTU                     */
        buf[2] = 1;       /* valid                   */
    }
    return 0;
}

/* -----------------------------------------------------------------------
 * MNI_3 (LVO -42) — Find Boards.  The Pi's onboard WiFi is always present.
 * ----------------------------------------------------------------------- */
LONG mni_3_query(struct WiFiPiMNIBase *base asm("a6"),
                 ULONG ver asm("d0"), ULONG arg asm("d1"), ULONG *out asm("a0"))
{
    (void)base; (void)arg;
    Kprintf("[wifimni] MNI_3: findboards ver=%lx out=%lx\n", ver, (ULONG)out);
    if (out)
        out[0] = 0;
    if (ver == 0 || ver > 3)
        return -1;

    boardArray[0] = 1;                  /* one board */
    boardArray[1] = (ULONG)boardName;
    boardArray[2] = 0;                  /* MNI unit number */
    boardArray[3] = 0;
    if (out)
        out[0] = (ULONG)boardArray;
    return 0;
}

/* MNI_4 (LVO -48) — free the (static) board array: no-op. */
LONG mni_4_misc(struct WiFiPiMNIBase *base asm("a6"),
                ULONG ver asm("d0"), APTR ptr asm("a0"))
{
    (void)base;
    Kprintf("[wifimni] MNI_4: freeboards ver=%lx ptr=%lx\n", ver, (ULONG)ptr);
    return 0;
}

/* -----------------------------------------------------------------------
 * MNI_5 (LVO -54) — open client.
 * ----------------------------------------------------------------------- */
LONG mni_5_openclient(struct WiFiPiMNIBase *base asm("a6"),
                      ULONG ver asm("d0"), struct MNIOpenReq *req asm("a0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    struct MNIClient *cl = &priv->client;

    if (ver == 0 || ver > 3 || !req) {
        Kprintf("[wifimni] MNI_5: ver=%lx req=%lx -> -1\n", ver, (ULONG)req);
        return -1;
    }

    cl->inUse      = 1;
    cl->online     = 0;
    cl->cbAnnounce = (MNICallback)req->cbAnnounce;
    cl->cbDone     = (MNICallback)req->cbDone;
    cl->cbTxDone   = (MNICallback)req->cbTxDone;
    cl->cookie     = req->cookie;
    cl->flags      = 0;
    cl->etCount    = 0;

    req->handleOut = (APTR)cl;

    mni_parse_options(priv, req->optString);

    Kprintf("[wifimni] MNI_5: client=%lx cbAnn=%lx cbDone=%lx cbTx=%lx cookie=%lx\n",
            (ULONG)cl, (ULONG)cl->cbAnnounce, (ULONG)cl->cbDone,
            (ULONG)cl->cbTxDone, cl->cookie);

    /* Real client open (non-NULL callbacks): bring the chip up now so the MAC
     * is ready when Miami queries MNI_7 before going online.  Idempotent. */
    if (cl->cbAnnounce) {
        Kprintf("[wifimni] MNI_5: chip init for MAC...\n");
        wm_chip_init(base);
    }
    return 0;
}

/* MNI_6 (LVO -60) — close client. */
LONG mni_6_closeclient(struct WiFiPiMNIBase *base asm("a6"),
                       struct MNIClient *cl asm("a0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    Kprintf("[wifimni] MNI_6: close client=%lx\n", (ULONG)cl);
    if (cl == &priv->client) {
        cl->online  = 0;
        cl->inUse   = 0;
        cl->etCount = 0;
    }
    return 0;
}

/* MNI_7 (LVO -66) — get station address (A1 = default, A2 = current). */
LONG mni_7_getaddr(struct WiFiPiMNIBase *base asm("a6"),
                   APTR cl asm("a0"), UBYTE *defMac asm("a1"), UBYTE *curMac asm("a2"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    int i;
    (void)cl;

    /* Ensure the chip is up so the MAC is real — covers Miami's "Query device"
     * probe, which opens the client with NULL callbacks (so MNI_5 skipped init).
     * Idempotent; a no-op once the radio is up. */
    wm_chip_init(base);
    wm_heal_mac(base);                  /* re-read if chip_init's read was zero */

    for (i = 0; i < 6; i++) {
        if (defMac) defMac[i] = priv->macAddress[i];
        if (curMac) curMac[i] = priv->macAddress[i];
    }
    Kprintf("[wifimni] MNI_7: getaddr MAC %02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n",
            (ULONG)priv->macAddress[0], (ULONG)priv->macAddress[1],
            (ULONG)priv->macAddress[2], (ULONG)priv->macAddress[3],
            (ULONG)priv->macAddress[4], (ULONG)priv->macAddress[5]);
    return 0;
}

/* MNI_8 (LVO -72) — set station address.  WiFi MAC comes from the chip; we
 * record the requested value but do not reprogram the radio. */
LONG mni_8_setaddr(struct WiFiPiMNIBase *base asm("a6"),
                   APTR cl asm("a0"), UBYTE *mac asm("a1"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    int i;
    (void)cl;
    if (mac)
        for (i = 0; i < 6; i++)
            priv->macAddress[i] = mac[i];
    return 0;
}

LONG mni_9_stub (struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"))
{ (void)b; (void)a0; (void)a1; return 0; }
LONG mni_10_stub(struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"))
{ (void)b; (void)a0; (void)a1; return 0; }
LONG mni_11_stub(struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"), APTR a2 asm("a2"))
{ (void)b; (void)a0; (void)a1; (void)a2; return 0; }
LONG mni_12_stub(struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"), APTR a2 asm("a2"))
{ (void)b; (void)a0; (void)a1; (void)a2; return 0; }

/* -----------------------------------------------------------------------
 * MNI_13 (LVO -102) — SEND PACKET.
 * Phase 1: the TX path is not wired yet; report hw-not-ready.  Phase 4 fills
 * this in (compose wire frame -> wm_tx_frame -> async cbTxDone), reusing the
 * genet.mni MNI_13 structure.
 * ----------------------------------------------------------------------- */
LONG mni_13_sendpkt(struct WiFiPiMNIBase *base asm("a6"),
                    struct MNIClient *cl asm("a0"),
                    struct MNIPktDesc *desc asm("a1"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;

    if (!desc)
        return -1;
    if (cl != &priv->client || !cl->online || !priv->online) {
        static ULONG nOff = 0;
        if (nOff < 8) { nOff++;
            Kprintf("[wifimni] MNI_13: not ready (clOnline=%ld online=%ld) -> -9\n",
                    (cl ? (LONG)cl->online : -1L), (LONG)priv->online); }
        return -9;                      /* offline / not ready */
    }
    if (desc->length > 1514 - 14)
        return -1;                      /* oversize */

    {
        static ULONG nTx = 0;
        if (nTx < 12) { nTx++;
            Kprintf("[wifimni] MNI_13: TX len=%ld type=%lx flags=%lx dst=%02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n",
                    (LONG)desc->length, desc->ethertype, (ULONG)desc->flags,
                    (ULONG)desc->dstMac[0], (ULONG)desc->dstMac[1], (ULONG)desc->dstMac[2],
                    (ULONG)desc->dstMac[3], (ULONG)desc->dstMac[4], (ULONG)desc->dstMac[5]); }
    }

    /* Compose + send synchronously; cbTxDone is deferred to the receiver task. */
    return mni_tx_submit(base, cl, desc);
}

/* MNI_14 (LVO -108) — stats block (112 bytes in am7990).  Phase 5. */
LONG mni_14_stats(struct WiFiPiMNIBase *base asm("a6"),
                  APTR cl asm("a0"), UBYTE *buf asm("a1"))
{
    (void)base; (void)cl; (void)buf;
    return 0;
}

/* -----------------------------------------------------------------------
 * MNI_15 (LVO -114) — client online: start the radio.
 * ----------------------------------------------------------------------- */
LONG mni_15_online(struct WiFiPiMNIBase *base asm("a6"), struct MNIClient *cl asm("a0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    LONG rc;

    Kprintf("[wifimni] MNI_15: online client=%lx\n", (ULONG)cl);
    if (cl != &priv->client || !cl->inUse)
        return -1;

    priv->clientHasAddr = 0;            /* 1.6: multicast held back until Miami has an address */
#ifdef DEBUG
    wm_dbg_rx_reset();
#endif
    rc = wm_hw_online(base);            /* Phase 2+: chip/fw/join */
#ifdef DEBUG
    Kprintf("[wifimni] t=%ld MNI_15: hw_online rc=%ld\n", (LONG)wm_dbg_ms(), rc);
#endif
    if (rc != 0) {
        Kprintf("[wifimni] MNI_15: wm_hw_online failed rc=%ld\n", rc);
        return rc;
    }
    priv->online = 1;
    cl->online   = 1;
    base->wm_Flags |= WMNIF_ONLINE;
    return 0;
}

/* MNI_16 (LVO -120) — client offline. */
LONG mni_16_offline(struct WiFiPiMNIBase *base asm("a6"), struct MNIClient *cl asm("a0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    Kprintf("[wifimni] MNI_16: offline client=%lx\n", (ULONG)cl);
#ifdef DEBUG
    Kprintf("[wifimni] t=%ld MNI_16 (ms since MNI_15)\n", (LONG)wm_dbg_ms());
    wm_dbg_rx_summary(base);
#endif
    if (cl == &priv->client) {
        cl->online = 0;
        priv->clientHasAddr = 0;
        if (priv->online) {
            wm_hw_offline(base);
            priv->online = 0;
        }
        base->wm_Flags &= ~WMNIF_ONLINE;
    }
    return 0;
}

/* MNI_17 (LVO -126) — add ethertype filter. */
LONG mni_17_addtype(struct WiFiPiMNIBase *base asm("a6"),
                    struct MNIClient *cl asm("a0"), ULONG type asm("d0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    ULONG i;
    if (cl != &priv->client)
        return -1;
    for (i = 0; i < cl->etCount; i++)
        if (cl->ethertypes[i] == type)
            return -5;                  /* duplicate */
    if (cl->etCount >= MNI_MAX_ETYPES)
        return -1;
    cl->ethertypes[cl->etCount++] = type;
    Kprintf("[wifimni] MNI_17: +ethertype %lx (%ld total)\n", type, cl->etCount);
    return 0;
}

/* MNI_18 (LVO -132) — remove ethertype filter. */
LONG mni_18_remtype(struct WiFiPiMNIBase *base asm("a6"),
                    struct MNIClient *cl asm("a0"), ULONG type asm("d0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    ULONG i;
    if (cl != &priv->client)
        return -1;
    for (i = 0; i < cl->etCount; i++) {
        if (cl->ethertypes[i] == type) {
            cl->ethertypes[i] = cl->ethertypes[--cl->etCount];
            return 0;
        }
    }
    return -6;                          /* absent */
}

/* MNI_19 (LVO -138) — set RX mode flags (bit0=multicast, bit1=broadcast). */
LONG mni_19_setflags(struct WiFiPiMNIBase *base asm("a6"),
                     struct MNIClient *cl asm("a0"), ULONG bits asm("d0"))
{
    struct WiFiPiMNIPrivate *priv = &base->wm_Private;
    if (cl != &priv->client)
        return -1;
    cl->flags = bits;
    Kprintf("[wifimni] MNI_19: flags=%lx\n", bits);
    return 0;
}
