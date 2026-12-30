// SPDX-License-Identifier: MPL-2.0
// wifilog - detachable WiFiPi connection-diagnostics logger.
//
// Part of a fork of Michal Schulz's WiFiPi.device (MPL-2.0); see ../FORK.md.
//
// The driver records a human-readable trace of every connection attempt
// (join / auth / assoc / WPA 4-way handshake / link, with decoded failures such
// as "AP not found" or "wrong passphrase") into a small RAM ring.  This tool
// streams those lines to a file as they happen -- the equivalent of the old
// WirelessManager's T:wifidebug log.
//
// It runs detached in the background so the shell returns immediately:
//
//   wifilog            start the background logger -> T:wifidebug
//   wifilog stop       stop the running logger
//   wifilog CHILD      (internal) the actual daemon, launched via `run`
//
// Drop "run >NIL: wifilog" (or just "wifilog") into your Miami/S startup so the
// log is always being captured.  The driver itself never touches DOS; this tool
// does all the file I/O.

#include <proto/exec.h>
#include <proto/dos.h>

#include <exec/types.h>
#include <exec/io.h>
#include <exec/ports.h>
#include <exec/memory.h>
#include <exec/errors.h>
#include <clib/alib_protos.h>

#include <dos/dos.h>
#include <devices/sana2.h>
#include <devices/timer.h>

#include "wifipi_connlog.h"

struct ExecBase   *SysBase;
struct DosLibrary *DOSBase;

static const char verTag[] __attribute__((used)) =
    "$VER: wifilog 1.3 (06.12.2026) by Pedro Cotter";

#define PORTNAME  "WIFILOG"
#define LOGFILE   "T:wifidebug"
#define DEVNAME   "CAOSwifi.device"   /* our fork; upstream wifipi.device has no ConnLog */
#define POLL_SECS 2

/* Events that fire at a transition (delivered via the driver's ReportEvents).
 * Deliberately NOT ONLINE/OFFLINE: those match the S2_ONEVENT "preset" for the
 * current state and would complete instantly, spinning the re-arm loop. */
#define WAKE_EVENTS (S2EVENT_CONNECT | S2EVENT_DISCONNECT | S2EVENT_ERROR)

static UBYTE logbuf[sizeof(struct ConnLogReq) + 4096];

/* ---- helpers -------------------------------------------------------------- */

static void put2(char *p, ULONG v)
{
    p[0] = '0' + (char)((v / 10) % 10);
    p[1] = '0' + (char)(v % 10);
}

/* Fill buf (>=9 bytes) with "HH:MM:SS". */
static void timestr(char *buf)
{
    struct DateStamp ds;
    ULONG mins;

    DateStamp(&ds);
    mins = ds.ds_Minute;
    put2(buf + 0, mins / 60);
    buf[2] = ':';
    put2(buf + 3, mins % 60);
    buf[5] = ':';
    put2(buf + 6, (ULONG)ds.ds_Tick / TICKS_PER_SECOND);
    buf[8] = 0;
}

/* Is the SANA-II wifipi.device ALREADY loaded (in the exec device list)?
 *
 * We deliberately do NOT cold-load it from disk: wifilog is a passive logger and
 * must never grab the SDIO chip itself.  Cold-loading wifipi.device runs a full
 * WiFi_Init (claims the chip); if the user then brings up the *MNI* driver, its
 * WiFi_Init collides with ours over the same hardware and the machine hangs.
 * So we only attach to a driver that some owner (Miami) has already started. */
static BOOL sana_device_loaded(void)
{
    BOOL loaded;
    Forbid();
    loaded = (FindName(&SysBase->DeviceList, (STRPTR)DEVNAME) != NULL);
    Permit();
    return loaded;
}

/* 1.3: open the SANA-II device only while it is in exec's device list, with
 * the look-up and the OpenDevice under ONE Forbid.  Up to 1.2 the look-up
 * (sana_device_loaded) and the OpenDevice were apart, with four allocations
 * in between: had the device been expunged there, OpenDevice would have gone
 * to disk for it - the cold load the comment above forbids.  The caller
 * creates its ports and requests first; nothing here allocates or calls DOS. */
static BOOL open_loaded_sana(struct IOSana2Req *ior)
{
    BOOL ok = FALSE;
    Forbid();
    if (FindName(&SysBase->DeviceList, (STRPTR)DEVNAME) != NULL)
        ok = (OpenDevice((CONST_STRPTR)DEVNAME, 0, (struct IORequest *)ior, 0) == 0);
    Permit();
    return ok;
}

/* Pull all new log lines from the driver and append them to the file. */
static void flush_new(BPTR fh, struct IOSana2Req *devio, ULONG *cursor)
{
    struct ConnLogReq *req = (struct ConnLogReq *)logbuf;

    req->clr_Cursor = *cursor;
    devio->ios2_Req.io_Command = WIFIPI_GETCONNLOG;
    devio->ios2_Data          = logbuf;
    devio->ios2_DataLength    = sizeof(logbuf);
    devio->ios2_Req.io_Error  = 0;
    DoIO((struct IORequest *)devio);

    if (devio->ios2_Req.io_Error != 0)
        return;

    if (req->clr_Lost)
    {
        LONG a[1];
        a[0] = (LONG)req->clr_Lost;
        VFPrintf(fh, (CONST_STRPTR)"[... %ld earlier log line(s) lost ...]\n", a);
    }

    if (req->clr_TextLen)
    {
        char ts[12];
        LONG a[1];
        timestr(ts);
        a[0] = (LONG)ts;
        VFPrintf(fh, (CONST_STRPTR)"[%s]\n", a);
        Write(fh, req->clr_Text, req->clr_TextLen);
        Flush(fh);
    }

    *cursor = req->clr_Cursor;
}

/* ---- MNI driver path (no SANA-II command interface) ----------------------- *
 * The native wifipi.mni driver publishes its live ConnLog ring via a public
 * named SignalSemaphore (WiFiPiConnLogPublic).  We read it directly instead of
 * issuing a device command.  Must NOT OpenDevice the SANA wifipi.device when
 * the MNI driver owns the chip (that would start a second, conflicting init).
 * ----------------------------------------------------------------------------*/

/* Copy whole NL-terminated lines from the ring (seq >= *cursor) into out, up to
 * outcap bytes; advance *cursor past what was copied, set *lost on ring overrun.
 * Mirrors the device's Do_WIFIPI_GETCONNLOG.  MUST be called under Forbid(). */
static ULONG extract_lines(struct ConnLog *cl, char *out, ULONG outcap,
                           ULONG *cursor, ULONG *lost)
{
    char *p = out, *end = out + outcap;
    ULONG first, seq;

    *lost = 0;
    first = (cl->cl_NextSeq > CONNLOG_LINES) ? cl->cl_NextSeq - CONNLOG_LINES : 0;
    /* Ring reset: the MNI driver frees+reallocs its WiFiBase across offline/
     * online, so cl_NextSeq restarts at 0.  A stale (larger) cursor would skip
     * the whole new ring -> rewind to its start. */
    if (*cursor > cl->cl_NextSeq) *cursor = first;
    if (*cursor < first) { *lost = first - *cursor; *cursor = first; }

    for (seq = *cursor; seq < cl->cl_NextSeq; seq++)
    {
        char *line = cl->cl_Lines[seq % CONNLOG_LINES];
        ULONG llen = 0;
        while (line[llen]) llen++;
        if (p + llen + 1 > end) break;          /* whole line won't fit -> later */
        CopyMem(line, p, llen);
        p += llen;
        *p++ = '\n';
    }
    *cursor = seq;
    return (ULONG)(p - out);
}

/* Pull new lines straight from the MNI driver's published ring.
 * Returns TRUE if the anchor was found (driver loaded), FALSE if not. */
static BOOL flush_new_mni(BPTR fh, ULONG *cursor)
{
    struct WiFiPiConnLogPublic *pub;
    ULONG textlen = 0, lost = 0;
    BOOL  found = FALSE;

    /* Find + validate + copy entirely under Forbid: this is the mutual
     * exclusion against the driver's writer (also Forbid) and its teardown
     * (RemSemaphore + free under Forbid).  Bounded copy, fast. */
    Forbid();
    pub = (struct WiFiPiConnLogPublic *)FindSemaphore((STRPTR)WIFIPI_CONNLOG_SEM_NAME);
    if (pub && pub->clp_Magic == WIFIPI_CONNLOG_MAGIC && pub->clp_Log)
    {
        found   = TRUE;
        textlen = extract_lines(pub->clp_Log, (char *)logbuf, sizeof(logbuf),
                                cursor, &lost);
    }
    Permit();

    if (!found)
        return FALSE;

    if (lost)
    {
        LONG a[1];
        a[0] = (LONG)lost;
        VFPrintf(fh, (CONST_STRPTR)"[... %ld earlier log line(s) lost ...]\n", a);
    }
    if (textlen)
    {
        char ts[12];
        LONG a[1];
        timestr(ts);
        a[0] = (LONG)ts;
        VFPrintf(fh, (CONST_STRPTR)"[%s]\n", a);
        Write(fh, logbuf, textlen);
        Flush(fh);
    }
    return TRUE;
}

/* ---- the daemon ----------------------------------------------------------- */

/* Is the native MNI driver's connection-log anchor present? */
static BOOL mni_connlog_present(void)
{
    BOOL present;
    Forbid();
    present = (FindSemaphore((STRPTR)WIFIPI_CONNLOG_SEM_NAME) != NULL);
    Permit();
    return present;
}

/* Attachment state: which driver (if any) we are reading the log from. */
enum { ST_WAIT = 0, ST_MNI, ST_SANA };

static int run_daemon(void)
{
    struct MsgPort   *namePort = NULL, *devPort = NULL, *evPort = NULL, *tmPort = NULL;
    struct IOSana2Req *devio = NULL, *evio = NULL;
    struct timerequest *treq = NULL;
    BPTR  fh = 0;
    ULONG cursor = 0;
    int   timerOpen = 0, devOpen = 0, evArmed = 0, tmArmed = 0, portAdded = 0;
    int   state = ST_WAIT;
    int   rc = RETURN_FAIL;

    /* Single instance. */
    Forbid();
    if (FindPort((CONST_STRPTR)PORTNAME)) { Permit(); return RETURN_OK; }
    Permit();

    namePort = CreateMsgPort();
    tmPort   = CreateMsgPort();
    if (!namePort || !tmPort)
        goto cleanup;

    treq = (struct timerequest *)CreateIORequest(tmPort, sizeof(struct timerequest));
    if (!treq) goto cleanup;
    if (OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, (struct IORequest *)treq, 0) != 0)
        goto cleanup;
    timerOpen = 1;

    fh = Open((CONST_STRPTR)LOGFILE, MODE_NEWFILE);
    if (!fh) goto cleanup;
    {
        char ts[12];
        LONG a[1];
        timestr(ts);
        a[0] = (LONG)ts;
        VFPrintf(fh, (CONST_STRPTR)"=== wifilog started %s - waiting for WiFiPi driver ===\n", a);
        Flush(fh);
    }

    /* Publish the control port LAST, once all critical init has succeeded: its
     * presence is the "daemon started OK" signal the parent (do_start) polls for
     * to decide its exit code.  It is also used for discovery and "stop". */
    namePort->mp_Node.ln_Name = (char *)PORTNAME;
    namePort->mp_Node.ln_Pri  = 0;
    namePort->mp_Node.ln_Type = NT_MSGPORT;
    AddPort(namePort);
    portAdded = 1;

    /* Drive everything off the periodic poll: while ST_WAIT, look (cheaply, no
     * chip access) for either the MNI anchor or an already-loaded SANA device
     * and attach to whichever appears.  We NEVER cold-load a driver ourselves
     * (that would grab the chip and deadlock a subsequent MNI bring-up). */
    treq->tr_node.io_Command = TR_ADDREQUEST;
    treq->tr_time.tv_secs    = POLL_SECS;
    treq->tr_time.tv_micro   = 0;
    SendIO((struct IORequest *)treq);
    tmArmed = 1;

    for (;;)
    {
        ULONG evMask = (state == ST_SANA && evPort) ? (1UL << evPort->mp_SigBit) : 0UL;
        ULONG sigs = Wait((1UL << tmPort->mp_SigBit) | evMask | SIGBREAKF_CTRL_C);

        if (sigs & SIGBREAKF_CTRL_C)
            break;

        if (sigs & (1UL << tmPort->mp_SigBit))
        {
            WaitIO((struct IORequest *)treq);
            tmArmed = 0;

            /* While unattached, look (no chip access) for a driver and latch on. */
            if (state == ST_WAIT)
            {
                if (mni_connlog_present())
                {
                    state = ST_MNI;
                    FPuts(fh, (CONST_STRPTR)"=== attached: CAOSwifi.mni (MNI) ===\n");
                    Flush(fh);
                }
                else if (sana_device_loaded())
                {
                    /* Open the already-loaded device (no cold-load) + arm events. */
                    devPort = CreateMsgPort();
                    evPort  = CreateMsgPort();
                    if (devPort && evPort)
                    {
                        devio = (struct IOSana2Req *)CreateIORequest(devPort, sizeof(struct IOSana2Req));
                        evio  = (struct IOSana2Req *)CreateIORequest(evPort,  sizeof(struct IOSana2Req));
                    }
                    if (devio && evio && open_loaded_sana(devio))
                    {
                        devOpen = 1;
                        evio->ios2_Req.io_Device    = devio->ios2_Req.io_Device;
                        evio->ios2_Req.io_Unit      = devio->ios2_Req.io_Unit;
                        evio->ios2_BufferManagement = devio->ios2_BufferManagement;
                        evio->ios2_Req.io_Command   = S2_ONEVENT;
                        evio->ios2_WireError        = WAKE_EVENTS;
                        SendIO((struct IORequest *)evio);
                        evArmed = 1;
                        state = ST_SANA;
                        FPuts(fh, (CONST_STRPTR)"=== attached: " DEVNAME " (SANA-II) ===\n");
                        Flush(fh);
                    }
                    else
                    {
                        /* 1.3: not attached - give the ports and requests back
                         * (up to 1.2 they were lost and made anew every tick). */
                        if (evio)    { DeleteIORequest((struct IORequest *)evio);  evio  = NULL; }
                        if (devio)   { DeleteIORequest((struct IORequest *)devio); devio = NULL; }
                        if (evPort)  { DeleteMsgPort(evPort);   evPort  = NULL; }
                        if (devPort) { DeleteMsgPort(devPort);  devPort = NULL; }
                    }
                }
            }

            if (state == ST_MNI)
            {
                /* Anchor can vanish (driver expunged); flush_new_mni tolerates it
                 * and we simply keep polling until it reappears. */
                flush_new_mni(fh, &cursor);
            }
            else if (state == ST_SANA)
            {
                flush_new(fh, devio, &cursor);
            }

            treq->tr_node.io_Command = TR_ADDREQUEST;
            treq->tr_time.tv_secs    = POLL_SECS;
            treq->tr_time.tv_micro   = 0;
            SendIO((struct IORequest *)treq);
            tmArmed = 1;
        }

        if (state == ST_SANA && evPort && (sigs & (1UL << evPort->mp_SigBit)))
        {
            while (GetMsg(evPort)) ;
            evArmed = 0;
            flush_new(fh, devio, &cursor);
            /* Re-arm only on a clean async completion (not a config error). */
            if (evio->ios2_Req.io_Error == 0 || evio->ios2_Req.io_Error == IOERR_ABORTED)
            {
                evio->ios2_Req.io_Command = S2_ONEVENT;
                evio->ios2_WireError      = WAKE_EVENTS;
                SendIO((struct IORequest *)evio);
                evArmed = 1;
            }
        }
    }

    rc = RETURN_OK;

cleanup:
    if (tmArmed) { AbortIO((struct IORequest *)treq); WaitIO((struct IORequest *)treq); }
    if (evArmed) { AbortIO((struct IORequest *)evio); WaitIO((struct IORequest *)evio); }

    if (fh)
    {
        if (state == ST_MNI)       flush_new_mni(fh, &cursor);
        else if (state == ST_SANA) flush_new(fh, devio, &cursor);
        FPuts(fh, (CONST_STRPTR)"=== wifilog stopped ===\n");
        Close(fh);
    }

    if (devOpen)   CloseDevice((struct IORequest *)devio);
    if (timerOpen) CloseDevice((struct IORequest *)treq);
    if (evio)      DeleteIORequest((struct IORequest *)evio);
    if (devio)     DeleteIORequest((struct IORequest *)devio);
    if (treq)      DeleteIORequest((struct IORequest *)treq);
    if (portAdded) RemPort(namePort);
    if (namePort)  DeleteMsgPort(namePort);
    if (tmPort)    DeleteMsgPort(tmPort);
    if (evPort)    DeleteMsgPort(evPort);
    if (devPort)   DeleteMsgPort(devPort);
    return rc;
}

/* ---- connection-result gate ('wifilog wait') ------------------------------ *
 * Block until the driver reports a Wi-Fi connection verdict, then exit with a
 * shell return code a script can test:
 *     $rc = 0  (OK)    -> connected
 *     $rc = 20 (FAIL)  -> connection failed, or no result before the timeout
 *     $rc = 5  (WARN)  -> Ctrl-C
 * Used after starting the TCP stack (MiamiDx / Roadshow / ...): if the AP
 * connection fails the script can `IF $RC EQ 20` and abort.  Reads the same
 * connection log as the daemon (MNI anchor or already-loaded wifipi.device).
 * --------------------------------------------------------------------------- */

static int str_len(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* TRUE if 'needle' occurs in hay[0..haylen). */
static int mem_has(const char *hay, ULONG haylen, const char *needle)
{
    int nl = str_len(needle), j;
    ULONG i;
    if (nl == 0 || (ULONG)nl > haylen) return 0;
    for (i = 0; i + (ULONG)nl <= haylen; i++)
    {
        for (j = 0; j < nl; j++)
            if (hay[i + j] != needle[j]) break;
        if (j == nl) return 1;
    }
    return 0;
}

/* Classify a batch of newline-separated log lines:  1 = connected,
 * -1 = failed, 0 = no verdict yet.  Checks failure first per line so that
 * "Wi-Fi DISCONNECTED" is not mistaken for "Wi-Fi CONNECTED". */
static int scan_verdict(const char *buf, ULONG len)
{
    ULONG i = 0;
    while (i < len)
    {
        ULONG s = i;
        while (i < len && buf[i] != '\n') i++;
        {
            ULONG ll = i - s;
            if (mem_has(buf + s, ll, "FAILED") ||
                mem_has(buf + s, ll, "DISCONNECTED") ||
                mem_has(buf + s, ll, "Cannot connect"))
                return -1;
            if (mem_has(buf + s, ll, "Wi-Fi CONNECTED"))
                return 1;
        }
        if (i < len) i++;                       /* skip the newline */
    }
    return 0;
}

/* Get new log lines since *cursor into buf (advancing *cursor).  Returns the
 * byte count.  Works for both attach states. */
static ULONG get_new_lines(int state, struct IOSana2Req *devio, ULONG *cursor,
                           char *buf, ULONG cap)
{
    if (state == ST_MNI)
    {
        struct WiFiPiConnLogPublic *pub;
        ULONG textlen = 0, lost = 0;
        Forbid();
        pub = (struct WiFiPiConnLogPublic *)FindSemaphore((STRPTR)WIFIPI_CONNLOG_SEM_NAME);
        if (pub && pub->clp_Magic == WIFIPI_CONNLOG_MAGIC && pub->clp_Log)
            textlen = extract_lines(pub->clp_Log, buf, cap, cursor, &lost);
        Permit();
        return textlen;
    }
    if (state == ST_SANA && devio)
    {
        struct ConnLogReq *req = (struct ConnLogReq *)logbuf;
        ULONG n;
        req->clr_Cursor          = *cursor;
        devio->ios2_Req.io_Command = WIFIPI_GETCONNLOG;
        devio->ios2_Data          = logbuf;
        devio->ios2_DataLength    = sizeof(logbuf);
        devio->ios2_Req.io_Error  = 0;
        DoIO((struct IORequest *)devio);
        if (devio->ios2_Req.io_Error != 0)
            return 0;
        *cursor = req->clr_Cursor;
        n = req->clr_TextLen;
        if (n > cap) n = cap;
        if (n) CopyMem(req->clr_Text, buf, n);
        return n;
    }
    return 0;
}

static int do_wait(LONG timeout_secs)
{
    struct MsgPort   *devPort = NULL, *tmPort = NULL;
    struct IOSana2Req *devio = NULL;
    struct timerequest *treq = NULL;
    int   state = ST_WAIT, devOpen = 0, timerOpen = 0, tmArmed = 0;
    int   rc = RETURN_FAIL;                 /* default: not connected -> fail */
    ULONG cursor = 0;
    LONG  elapsed = 0;
    static char wbuf[sizeof(struct ConnLogReq) + 4096];
    BPTR  out = Output();

    if (timeout_secs <= 0) timeout_secs = 30;

    tmPort = CreateMsgPort();
    if (!tmPort) return RETURN_FAIL;
    treq = (struct timerequest *)CreateIORequest(tmPort, sizeof(struct timerequest));
    if (!treq) goto cleanup;
    if (OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, (struct IORequest *)treq, 0) != 0)
        goto cleanup;
    timerOpen = 1;

    Printf((CONST_STRPTR)"wifilog: waiting up to %ld s for the Wi-Fi connection result...\n",
           (ULONG)timeout_secs);

    for (;;)
    {
        ULONG sigs;

        treq->tr_node.io_Command = TR_ADDREQUEST;
        treq->tr_time.tv_secs    = 1;
        treq->tr_time.tv_micro   = 0;
        SendIO((struct IORequest *)treq);
        tmArmed = 1;

        sigs = Wait((1UL << tmPort->mp_SigBit) | SIGBREAKF_CTRL_C);

        if (sigs & SIGBREAKF_CTRL_C)
        {
            AbortIO((struct IORequest *)treq);
            WaitIO((struct IORequest *)treq);
            tmArmed = 0;
            rc = RETURN_WARN;
            break;
        }
        WaitIO((struct IORequest *)treq);
        tmArmed = 0;

        if (state == ST_WAIT)
        {
            /* Latch onto whichever driver appears (no cold-load), then DISCARD
             * any pre-existing log lines so only the new connection attempt's
             * verdict counts (avoids a stale CONNECTED/FAILED from before). */
            if (mni_connlog_present())
            {
                state = ST_MNI;
                while (get_new_lines(state, NULL, &cursor, wbuf, sizeof(wbuf)) > 0) ;
            }
            else if (sana_device_loaded())
            {
                devPort = CreateMsgPort();
                if (devPort)
                    devio = (struct IOSana2Req *)CreateIORequest(devPort, sizeof(struct IOSana2Req));
                if (devio && open_loaded_sana(devio))
                {
                    devOpen = 1;
                    state = ST_SANA;
                    while (get_new_lines(state, devio, &cursor, wbuf, sizeof(wbuf)) > 0) ;
                }
                else
                {
                    if (devio)   { DeleteIORequest((struct IORequest *)devio); devio = NULL; }
                    if (devPort) { DeleteMsgPort(devPort); devPort = NULL; }
                }
            }
        }
        else
        {
            ULONG n = get_new_lines(state, devio, &cursor, wbuf, sizeof(wbuf));
            if (n)
            {
                int v;
                if (out) Write(out, wbuf, n);          /* echo the live trace */
                v = scan_verdict(wbuf, n);
                if (v == 1)
                {
                    Printf((CONST_STRPTR)"wifilog: Wi-Fi CONNECTED.\n");
                    rc = RETURN_OK;
                    break;
                }
                if (v == -1)
                {
                    Printf((CONST_STRPTR)"wifilog: Wi-Fi connection FAILED.\n");
                    rc = RETURN_FAIL;
                    break;
                }
            }
        }

        if (++elapsed >= timeout_secs)
        {
            Printf((CONST_STRPTR)"wifilog: timed out -- no Wi-Fi connection.\n");
            rc = RETURN_FAIL;
            break;
        }
    }

cleanup:
    if (tmArmed)   { AbortIO((struct IORequest *)treq); WaitIO((struct IORequest *)treq); }
    if (devOpen)   CloseDevice((struct IORequest *)devio);
    if (timerOpen) CloseDevice((struct IORequest *)treq);
    if (devio)     DeleteIORequest((struct IORequest *)devio);
    if (treq)      DeleteIORequest((struct IORequest *)treq);
    if (devPort)   DeleteMsgPort(devPort);
    if (tmPort)    DeleteMsgPort(tmPort);
    return rc;
}

/* ---- control front-end ---------------------------------------------------- */

static int do_stop(void)
{
    struct MsgPort *p;

    Forbid();
    p = FindPort((CONST_STRPTR)PORTNAME);
    if (p)
        Signal(p->mp_SigTask, SIGBREAKF_CTRL_C);
    Permit();

    if (p)
    {
        Printf((CONST_STRPTR)"wifilog stopped.\n");
        return RETURN_OK;
    }
    Printf((CONST_STRPTR)"wifilog is not running.\n");
    return RETURN_WARN;          /* nothing to stop -> non-zero $rc */
}

static int do_start(void)
{
    char self[256];
    char cmd[320];
    LONG i, j;
    int running;

    /* FindPort walks the public port list other tasks mutate -> must run under
     * Forbid(); we only need the boolean, so capture it inside. */
    Forbid();
    running = (FindPort((CONST_STRPTR)PORTNAME) != NULL);
    Permit();
    if (running)
    {
        Printf((CONST_STRPTR)"wifilog is already running (logging to %s).\n", (ULONG)LOGFILE);
        return RETURN_OK;
    }

    /* Relaunch ourselves detached via `run`, so the shell returns and the
     * logger survives the shell being closed. */
    self[0] = 0;
    GetProgramName((STRPTR)self, sizeof(self));
    if (self[0] == 0)
    {
        /* Fall back to the command name if GetProgramName gave nothing. */
        self[0] = 'w'; self[1] = 'i'; self[2] = 'f'; self[3] = 'i';
        self[4] = 'l'; self[5] = 'o'; self[6] = 'g'; self[7] = 0;
    }

    /* Build:  run >NIL: "<self>" CHILD  */
    {
        const char *pfx = "run >NIL: \"";
        i = 0;
        for (j = 0; pfx[j]; j++) cmd[i++] = pfx[j];
        for (j = 0; self[j] && i < (LONG)sizeof(cmd) - 16; j++) cmd[i++] = self[j];
        cmd[i++] = '"'; cmd[i++] = ' ';
        cmd[i++] = 'C'; cmd[i++] = 'H'; cmd[i++] = 'I'; cmd[i++] = 'L'; cmd[i++] = 'D';
        cmd[i] = 0;
    }

    if (!Execute((CONST_STRPTR)cmd, 0, 0))
    {
        Printf((CONST_STRPTR)"wifilog: could not launch background process (run failed).\n"
                             "Running in the foreground instead; press Ctrl-C to stop.\n");
        return run_daemon();
    }

    /* The detached daemon publishes its control port only after it has created
     * its resources and opened the log file (see run_daemon).  Poll for that
     * port: if it appears the logger is up (RETURN_OK); if it never does within
     * the timeout the daemon failed to start, so report failure ($rc) -- this is
     * the whole point, since `run` discards the child's own exit code. */
    {
        struct MsgPort *p = NULL;
        int tries;

        for (tries = 0; tries < 40; tries++)    /* up to ~4s (40 * 0.1s) */
        {
            Delay(5);                            /* 5 ticks @ 50Hz = 0.1s */
            Forbid();
            p = FindPort((CONST_STRPTR)PORTNAME);
            Permit();
            if (p)
                break;
        }

        if (!p)
        {
            Printf((CONST_STRPTR)"wifilog: the background logger failed to start "
                                 "(could not open %s?).\n", (ULONG)LOGFILE);
            return RETURN_FAIL;
        }
    }

    Printf((CONST_STRPTR)"wifilog started -> logging to %s\n"
                         "Stop it with:  wifilog stop\n", (ULONG)LOGFILE);
    return RETURN_OK;
}

static int streq_ci(const char *a, const char *b)
{
    while (*a && *b)
    {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
    }
    return *a == 0 && *b == 0;
}

int main(int argc, char **argv)
{
    SysBase = *(struct ExecBase **)4UL;
    DOSBase = (struct DosLibrary *)OpenLibrary((CONST_STRPTR)"dos.library", 37);
    if (!DOSBase)
        return RETURN_FAIL;

    int rc;
    if (argc > 1 && argv[1])
    {
        if (streq_ci(argv[1], "CHILD"))
            rc = run_daemon();
        else if (streq_ci(argv[1], "stop") || streq_ci(argv[1], "off"))
            rc = do_stop();
        else if (streq_ci(argv[1], "start"))
            rc = do_start();
        else if (streq_ci(argv[1], "wait"))
        {
            LONG secs = 0;
            if (argc > 2 && argv[2])
            {
                const char *p = argv[2];
                while (*p >= '0' && *p <= '9') { secs = secs * 10 + (*p - '0'); p++; }
            }
            rc = do_wait(secs);
        }
        else
        {
            Printf((CONST_STRPTR)"Usage: wifilog [start|stop|wait [secs]]\n"
                                 "  (no argument) start the background logger -> %s\n"
                                 "  stop          stop the running logger\n"
                                 "  wait [secs]   block until the Wi-Fi connection result;\n"
                                 "                $rc 0 = connected, 20 = failed/timeout (default 30s)\n",
                                 (ULONG)LOGFILE);
            rc = RETURN_WARN;
        }
    }
    else
    {
        rc = do_start();
    }

    CloseLibrary((struct Library *)DOSBase);
    return rc;
}
