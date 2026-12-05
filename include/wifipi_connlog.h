#ifndef WIFIPI_CONNLOG_H
#define WIFIPI_CONNLOG_H

#include <exec/types.h>
#include <exec/semaphores.h>

/*
 * Connection-event ring buffer — the canonical layout, shared by the driver
 * (which fills it) and the 'wifilog' tool (which, for the MNI driver, reads it
 * directly; see the public anchor at the bottom of this header).  A small RAM
 * ring of human-readable trace lines filled by ProcessEvent / Connect as a
 * connection attempt unfolds.  Always recorded (not D()-gated): one
 * RawDoFmt-into-RAM per control-plane event, never per packet -> no throughput
 * effect.  Embedded in WiFiBase (allocated once, zeroed by exec AUTOINIT).
 */
#define CONNLOG_LINES    80
#define CONNLOG_LINELEN  100

struct ConnLog {
    ULONG   cl_NextSeq;                              /* total lines ever written  */
    char    cl_Lines[CONNLOG_LINES][CONNLOG_LINELEN];
};

/*
 * Private (vendor) device command: retrieve the driver's in-memory connection
 * log incrementally.
 *
 * The driver records a human-readable trace of every connection attempt
 * (join / auth / assoc / WPA 4-way handshake / link, plus decoded failures such
 * as "AP not found" or "wrong passphrase") into a small RAM ring buffer.  This
 * command lets a userland tool (the 'wifilog' daemon) pull new lines and write
 * them to a file -- so the driver itself never has to touch DOS.
 *
 * It is NOT a SANA-II command; the value is chosen well outside the standard
 * S2_* / NSCMD_* / CMD_* ranges so it can never collide.
 */
#define WIFIPI_GETCONNLOG   0xD0C0      /* "Dump COnnection log" */

/*
 * Caller protocol:
 *   io->ios2_Data       -> a struct ConnLogReq
 *   io->ios2_DataLength  = total bytes available there (>= sizeof(ConnLogReq))
 *
 * On entry clr_Cursor holds the last sequence number the caller has already
 * consumed (0 to start from the oldest line still retained).
 *
 * On return the driver fills:
 *   clr_Cursor  - new high-water mark; pass it back unchanged next call
 *   clr_Lost    - number of lines that were overwritten in the ring before the
 *                 caller could read them (0 normally; >0 means it fell behind)
 *   clr_TextLen - number of bytes written into clr_Text
 *   clr_Text    - that many bytes of newline-separated log lines
 *
 * If the caller's buffer cannot hold all pending lines, only whole lines that
 * fit are returned and clr_Cursor advances only past those; the rest come on
 * the next call.
 */
struct ConnLogReq {
    unsigned long   clr_Cursor;     /* in/out: sequence cursor              */
    unsigned long   clr_Lost;       /* out: lines lost to ring overrun      */
    unsigned long   clr_TextLen;    /* out: bytes placed in clr_Text        */
    char            clr_Text[4];    /* out: NL-separated lines (caller sizes)*/
};

/*
 * Public anchor for the connection log.
 *
 * The SANA-II wifipi.device exposes the log through the WIFIPI_GETCONNLOG
 * device command above.  The native MNI driver (wifipi.mni) is a Miami library
 * with NO SANA-II command interface and cannot be OpenDevice()'d for the log
 * (doing so would start a second, conflicting chip init).  So instead it
 * publishes a pointer to its live ConnLog ring via a public, named exec
 * SignalSemaphore: 'wifilog' does FindSemaphore(WIFIPI_CONNLOG_SEM_NAME) and,
 * if present, reads the ring directly.
 *
 * The whole find-validate-copy on the reader side is done under Forbid(), and
 * the driver adds/removes the semaphore under Forbid() too, so the semaphore is
 * purely a discoverable anchor (no ObtainSemaphore handshake needed for these
 * short, bounded reads — Forbid is the mutual exclusion).  clp_Magic guards
 * against a stale/foreign node of the same name.
 */
#define WIFIPI_CONNLOG_SEM_NAME  "WiFiPi.ConnLog"
#define WIFIPI_CONNLOG_MAGIC     0x57434C31UL    /* 'WCL1' */

struct WiFiPiConnLogPublic {
    struct SignalSemaphore  clp_Sem;     /* named node; AddSemaphore/FindSemaphore */
    ULONG                   clp_Magic;   /* == WIFIPI_CONNLOG_MAGIC when valid     */
    struct ConnLog         *clp_Log;     /* -> live ring (NULL once torn down)     */
};

#endif /* WIFIPI_CONNLOG_H */
