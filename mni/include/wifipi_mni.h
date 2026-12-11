/* SPDX-License-Identifier: MPL-2.0
 *
 * wifipi.mni — Broadcom CYW43xx (SDIO) WiFi MNI driver for MiamiDx on
 * Emu68/PiStorm.  A native-MNI front-end over the WiFiPi SDIO transport, so
 * Miami bypasses the SANA-II overhead that caps wifipi.device.
 *
 * MNI glue (protocol structs, dispatch, callback discipline) is reused from
 * genet.mni, which decoded the real MNI API from z2-am7990.mni.  The hardware
 * seams (online/RX/TX) drive the WiFiPi transport instead of GENET DMA.
 */
#ifndef WIFIPI_MNI_H
#define WIFIPI_MNI_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/nodes.h>
#include <exec/tasks.h>

#include "wifipi_mni_stats.h"
#include "wifipi_mni_scan.h"

#define WIFIPI_MNI_NAME     "CAOSwifi.mni"
#define WIFIPI_MNI_VERSION  1
#define WIFIPI_MNI_REVISION 9
#define WIFIPI_MNI_PRIORITY 0

/* Every MNI stub does LEA 0x30(A6),A4 to reach driver private data. */
#define MNI_PRIVATE_OFFSET 0x30

#define MNI_RX_BUF_LEN  2048   /* per-frame staging size                     */
#define MNI_TX_STAGE    64     /* TX staging bounce buffers (2048 each)      */
#define MNI_TX_PEND     32     /* TX completion ring depth                   */
#define MNI_TXIO_SLOTS  256    /* in-flight TX requests via s_SenderPort (2^n).
                                * Deep so Miami almost never sees a pool-full -1
                                * (that backpressure, colliding with a credit/RX
                                * gap, correlated with the sustained-upload wedge);
                                * ~256*2KB = 0.5MB, trivial vs free RAM. */
#define MNI_MAX_ETYPES  16     /* per-client ethertype filter slots          */

/* -----------------------------------------------------------------------
 * MNI protocol structures — identical to genet.mni (decoded from
 * z2-am7990.mni 3.0).  The wire contract is the same regardless of the
 * underlying NIC, so these are reused verbatim.
 * ----------------------------------------------------------------------- */

/* MNI_5 open request (Miami -> driver). */
struct MNIOpenReq {
    ULONG boardId;      /* +0:  board/unit selector                         */
    ULONG _r4;          /* +4                                               */
    APTR  cbAnnounce;   /* +8:  RX announce callback                        */
    APTR  cbDone;       /* +12: RX copy-done callback                       */
    APTR  cbTxDone;     /* +16: TX completion callback                      */
    ULONG cookie;       /* +20: client context cookie                       */
    const char *optString; /* +24: "MNI Options" GUI string (driver parses) */
    APTR  handleOut;    /* +28: OUT — driver writes the client handle here  */
};

/* Packet descriptor (TX via MNI_13 and RX via callbacks). */
struct MNIPktDesc {
    ULONG node0;        /* +0:  Miami list node                             */
    ULONG node4;        /* +4                                               */
    ULONG _r8;          /* +8                                               */
    ULONG _r12;         /* +12                                              */
    APTR  fragList;     /* +16: struct MNIFrag chain (payload only)         */
    UBYTE dstMac[6];    /* +20..25                                          */
    UBYTE _r26[13];     /* +26..38                                          */
    UBYTE flags;        /* +39: bit1 = broadcast, bit0 = multicast          */
    ULONG ethertype;    /* +40: e.g. 0x00000800                             */
    LONG  status;       /* +44: completion status (0=OK, -7=aborted)        */
    ULONG length;       /* +48: payload byte count (EXCLUDES 14-byte hdr)   */
    ULONG cookie;       /* +52: driver writes client cookie before cbs      */
    ULONG aux56;        /* +56                                              */
    ULONG handle;       /* +60: driver writes client handle                 */
    UBYTE srcMac[6];    /* +64..69: driver writes current station address   */
    UBYTE _pad[2];      /* round to 72                                      */
};

#define MNI_PKTF_MULTICAST  (1 << 0)
#define MNI_PKTF_BROADCAST  (1 << 1)

/* Payload fragment (chained). */
struct MNIFrag {
    struct MNIFrag *next;   /* +0                                           */
    ULONG _r4;              /* +4                                           */
    APTR  data;             /* +8                                           */
    ULONG len;              /* +12: byte length                             */
};


/* RX callback: SAS/C stack-arg convention, A6 = library base.
 * cbAnnounce returns 0 to accept (and sets desc->fragList); non-zero rejects. */
typedef LONG (*MNICallback)(struct MNIPktDesc *desc);

/* Driver-side client state (the handle Miami gets back from MNI_5). */
struct MNIClient {
    ULONG inUse;
    ULONG online;
    MNICallback cbAnnounce;
    MNICallback cbDone;
    MNICallback cbTxDone;
    ULONG cookie;
    ULONG flags;                       /* MNI_19 bits                       */
    ULONG ethertypes[MNI_MAX_ETYPES];
    ULONG etCount;
};

/* -----------------------------------------------------------------------
 * Driver private data — lives at struct WiFiPiMNIBase + 0x30.
 *
 * The WiFiPi transport (sdio.c/init.c/packet.c) operates on a struct WiFiBase;
 * the MNI driver OWNS one and bridges to it.  To avoid pulling the whole
 * transport header tree into the Phase-1 skeleton, WiFiBase is referenced by
 * opaque pointer here; Phase 2 wires it up (and may embed it).
 * ----------------------------------------------------------------------- */
struct WiFiPiMNIPrivate {
    /* WiFiPi transport handle (struct WiFiBase *), allocated/initialised by the
     * online seam in Phase 2.  Opaque until then. */
    APTR   wm_WiFiBase;

    UBYTE  macAddress[6];
    UBYTE  online;              /* hardware brought up                       */
    UBYTE  promiscOn;

    /* Tunables / config (Phase 5: SSID/PSK/country come from Wireless.prefs,
     * optionally overridden by the MNI Options string). */
    ULONG  rxCoalUsecs;         /* reserved (PIO has no IRQ coalescing)      */
    ULONG  rxCoalFrames;

    /* Statistics counters (snapshot served at LVO -144). */
    struct WiFiPiMNIStats stats;

    /* Single MNI client (Miami opens one per interface). */
    struct MNIClient client;

    /* PERSISTENT RX descriptor — must not live on the receiver-task stack;
     * Miami may retain the pointer briefly after the callbacks return. */
    struct MNIPktDesc rxDesc;

    /* TX path: route through the SANA sender port, reusing the receiver loop's
     * proven credit-gated + glom-batched drain (the same path wifipi.device
     * uses to serve FTP/Samba).  MNI_13 composes the frame into a pooled
     * synthetic IOSana2Req and PutMsg's it to sdio->s_SenderPort; the drain
     * batches + sends; on completion SendGlomDataPacket calls back into
     * mni_tx_complete_io (this build) which fires cbTxDone instead of ReplyMsg.
     * txio is an AllocMem'd pool of MNI_TXIO_SLOTS wrappers (opaque here to keep
     * SANA headers out of every includer; the glue casts it). */
    APTR   txio;                        /* struct MniTxIo[MNI_TXIO_SLOTS]      */
    volatile UWORD txioProd;            /* MNI_13 (Miami task) allocates       */
    volatile UWORD txioCons;            /* completion frees (FIFO)             */

    /* Memory pool for internal allocations. */
    APTR   memPool;

    /* Public connection-log anchor (struct WiFiPiConnLogPublic), AllocMem'd and
     * AddSemaphore()d by chip_init pointing at wb->w_ConnLog, RemSemaphore'd +
     * freed by hw_cleanup.  Lets 'wifilog' FindSemaphore + read the live ring
     * directly (the MNI driver has no SANA-II command path).  Opaque APTR here
     * to avoid pulling exec/semaphores into every includer; the glue casts it
     * to struct WiFiPiConnLogPublic *. */
    APTR   wm_ConnLogPub;

    /* 1.6: set by MNI_13 once Miami transmits with an address (ARP, or IPv4
     * with a non-zero source); cleared at MNI_15/MNI_16.  Until then
     * mni_rx_deliver holds multicast back (see there). */
    UBYTE  clientHasAddr;
    UBYTE  wm_Pad2[3];
};

/* -----------------------------------------------------------------------
 * Library base.  struct Library = 34 bytes (0x22); pad to 0x30 where the
 * private data begins (every MNI stub does LEA 0x30(A6),A4).
 * ----------------------------------------------------------------------- */
struct WiFiPiMNIBase {
    struct Library      wm_Library;    /* offset 0x00, 34 bytes             */
    ULONG               wm_SegList;    /* offset 0x22, BPTR to loaded segs  */
    struct ExecBase    *wm_SysBase;    /* offset 0x26                        */
    UWORD               wm_Flags;      /* offset 0x2A                        */
    UWORD               wm_Pad[2];     /* offset 0x2C, pad to 0x30           */
    struct WiFiPiMNIPrivate wm_Private;/* offset 0x30                        */
};

/* Compile-time guards (same invariants as genet.mni). */
typedef char _check_priv_offset[
    (__builtin_offsetof(struct WiFiPiMNIBase, wm_Private) == MNI_PRIVATE_OFFSET) ? 1 : -1];
typedef char _check_desc_frag  [(__builtin_offsetof(struct MNIPktDesc, fragList)  == 16) ? 1 : -1];
typedef char _check_desc_dst   [(__builtin_offsetof(struct MNIPktDesc, dstMac)    == 20) ? 1 : -1];
typedef char _check_desc_flags [(__builtin_offsetof(struct MNIPktDesc, flags)     == 39) ? 1 : -1];
typedef char _check_desc_etype [(__builtin_offsetof(struct MNIPktDesc, ethertype) == 40) ? 1 : -1];
typedef char _check_desc_len   [(__builtin_offsetof(struct MNIPktDesc, length)    == 48) ? 1 : -1];
typedef char _check_desc_cookie[(__builtin_offsetof(struct MNIPktDesc, cookie)    == 52) ? 1 : -1];
typedef char _check_desc_handle[(__builtin_offsetof(struct MNIPktDesc, handle)    == 60) ? 1 : -1];
typedef char _check_desc_src   [(__builtin_offsetof(struct MNIPktDesc, srcMac)    == 64) ? 1 : -1];

/* wm_Flags bits */
#define WMNIF_ONLINE   (1 << 0)
#define WMNIF_PROMISC  (1 << 1)
#define WMNIF_EXPUNGING (1 << 2)  /* mni_Expunge is tearing down */

/* -----------------------------------------------------------------------
 * Bridge to the WiFiPi transport (implemented in mni_glue.c, Phase 2+).
 * ----------------------------------------------------------------------- */
LONG wm_chip_init   (struct WiFiPiMNIBase *base);   /* chip+fw+MAC (MNI_5)    */
LONG wm_hw_online   (struct WiFiPiMNIBase *base);   /* chip+fw+join, MNI_15  */
void wm_hw_offline  (struct WiFiPiMNIBase *base);   /* MNI_16                */
void wm_hw_cleanup  (struct WiFiPiMNIBase *base);   /* Expunge               */
void wm_refresh_signal(struct WiFiPiMNIBase *base); /* RSSI/noise/connected  */
void wm_heal_mac      (struct WiFiPiMNIBase *base); /* re-read MAC if zero    */
#ifdef DEBUG
/* Per-online-session RX trace (debug builds): MNI_15 resets the log limiters
 * and counters, MNI_16 prints them, so every attempt is traced even when the
 * library stayed resident from an earlier one. */
void wm_dbg_rx_reset  (void);
void wm_dbg_rx_summary(struct WiFiPiMNIBase *base);
ULONG wm_dbg_ms       (void);   /* ms since the last MNI_15 (BCM system timer) */
#endif
/* Scan-while-online (LVO -150).  wm_scan runs in the caller's task and blocks
 * until the escan completes; mni_scan_poll is called from the receiver task to
 * fire the escan in the correct (S_LOCK-free async command) context. */
LONG wm_scan          (struct WiFiPiMNIBase *base, struct WiFiPiMNIScanEntry *buf, ULONG maxEntries);
LONG mni_tx_submit  (struct WiFiPiMNIBase *base, struct MNIClient *cl, struct MNIPktDesc *desc);
LONG mni_call_cb    (APTR fn, struct MNIPktDesc *desc, struct WiFiPiMNIBase *base);

/* -----------------------------------------------------------------------
 * MNI entry points (same prototypes/registers as genet.mni).
 * ----------------------------------------------------------------------- */
struct Library *mni_Open   (ULONG version asm("d0"), struct WiFiPiMNIBase *base asm("a6"));
ULONG           mni_Close  (struct WiFiPiMNIBase *base asm("a6"));
ULONG           mni_Expunge(struct WiFiPiMNIBase *base asm("a6"));
APTR            mni_ExtFunc(struct WiFiPiMNIBase *base asm("a6"));

LONG mni_1_info       (struct WiFiPiMNIBase *b asm("a6"), ULONG *info asm("a0"));
LONG mni_2_params     (struct WiFiPiMNIBase *b asm("a6"), ULONG ver asm("d0"), ULONG _d1 asm("d1"), ULONG *buf asm("a0"));
LONG mni_3_query      (struct WiFiPiMNIBase *b asm("a6"), ULONG ver asm("d0"), ULONG arg asm("d1"), ULONG *out asm("a0"));
LONG mni_4_misc       (struct WiFiPiMNIBase *b asm("a6"), ULONG ver asm("d0"), APTR ptr asm("a0"));
LONG mni_5_openclient (struct WiFiPiMNIBase *b asm("a6"), ULONG ver asm("d0"), struct MNIOpenReq *req asm("a0"));
LONG mni_6_closeclient(struct WiFiPiMNIBase *b asm("a6"), struct MNIClient *cl asm("a0"));
LONG mni_7_getaddr    (struct WiFiPiMNIBase *b asm("a6"), APTR cl asm("a0"), UBYTE *defMac asm("a1"), UBYTE *curMac asm("a2"));
LONG mni_8_setaddr    (struct WiFiPiMNIBase *b asm("a6"), APTR cl asm("a0"), UBYTE *mac asm("a1"));
LONG mni_9_stub       (struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"));
LONG mni_10_stub      (struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"));
LONG mni_11_stub      (struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"), APTR a2 asm("a2"));
LONG mni_12_stub      (struct WiFiPiMNIBase *b asm("a6"), APTR a0 asm("a0"), APTR a1 asm("a1"), APTR a2 asm("a2"));
LONG mni_13_sendpkt   (struct WiFiPiMNIBase *b asm("a6"), struct MNIClient *cl asm("a0"), struct MNIPktDesc *desc asm("a1"));
LONG mni_14_stats     (struct WiFiPiMNIBase *b asm("a6"), APTR cl asm("a0"), UBYTE *buf asm("a1"));
LONG mni_15_online    (struct WiFiPiMNIBase *b asm("a6"), struct MNIClient *cl asm("a0"));
LONG mni_16_offline   (struct WiFiPiMNIBase *b asm("a6"), struct MNIClient *cl asm("a0"));
LONG mni_17_addtype   (struct WiFiPiMNIBase *b asm("a6"), struct MNIClient *cl asm("a0"), ULONG type asm("d0"));
LONG mni_18_remtype   (struct WiFiPiMNIBase *b asm("a6"), struct MNIClient *cl asm("a0"), ULONG type asm("d0"));
LONG mni_19_setflags  (struct WiFiPiMNIBase *b asm("a6"), struct MNIClient *cl asm("a0"), ULONG bits asm("d0"));
LONG mni_20_getstats  (struct WiFiPiMNIBase *b asm("a6"), UBYTE *buf asm("a0"), ULONG len asm("d0"));
LONG mni_21_scan      (struct WiFiPiMNIBase *b asm("a6"), struct WiFiPiMNIScanEntry *buf asm("a0"), ULONG maxEntries asm("d0"));

extern APTR mni_funcTable[];

#endif /* WIFIPI_MNI_H */
