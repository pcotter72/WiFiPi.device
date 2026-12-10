#include <exec/resident.h>
#include <exec/nodes.h>
#include <exec/devices.h>
#include <exec/errors.h>
#include <exec/execbase.h>

#include <utility/tagitem.h>

#include <devices/timer.h>
#include <devices/sana2.h>
#include <devices/sana2specialstats.h>
#include <devices/newstyle.h>

#include <common/compiler.h>

#if defined(__INTELLISENSE__)
#include <clib/exec_protos.h>
#include <clib/utility_protos.h>
#else
#include <proto/exec.h>
#include <proto/utility.h>
#endif

#include <stdint.h>

#include "wifipi.h"
#include "mbox.h"

#ifdef WIFI_QUIET
#define D(x) do { if (0) { x; } } while (0)   /* compiled out, no logging */
#else
#define D(x) x
#endif

extern const char deviceEnd;
extern const char deviceName[];
extern const char deviceIdString[];
extern const uint32_t InitTable[];

const struct Resident RomTag __attribute__((used)) = {
    RTC_MATCHWORD,
    (struct Resident *)&RomTag,
    (APTR)&deviceEnd,
    RTF_AUTOINIT | RTF_AFTERDOS,
    WIFIPI_VERSION,
    NT_DEVICE,
    WIFIPI_PRIORITY,
    (APTR)deviceName,
    (APTR)deviceIdString,
    (APTR)InitTable,
};

const char deviceName[] = "CAOSwifi.device";   /* renamed 2026-10-25: no clash with upstream wifipi.device */
const char deviceIdString[] = VERSION_STRING;

static uint32_t WiFi_ExtFunc()
{
    return 0;
}

void _NewList(APTR listPTR)
{
    struct List *lh = listPTR;
    lh->lh_Head = (struct Node *)&(lh->lh_Tail);
    lh->lh_Tail = NULL;
    lh->lh_TailPred = (struct Node *)&(lh->lh_Head);
}

#ifdef WIFI_DEBUG_SASHIMI
/* Close and Expunge run under exec's Forbid (CloseDevice, RemDevice and the
 * low-memory flush all hold it).  Sashimi's task can only show what was
 * printed once this task gives up the CPU, so after every step of the
 * teardown wait 100 ms: the last line on screen is then the last step
 * reached, not the last task switch.  Debug build only. */
static void dbg_sync(struct ExecBase *SysBase, struct timerequest *tr, BYTE tr_open)
{
    if (!tr_open)
        return;
    tr->tr_time.tv_micro = 100000;
    tr->tr_time.tv_secs = 0;
    tr->tr_node.io_Command = TR_ADDREQUEST;
    DoIO(&tr->tr_node);
}
#define DSYNC() dbg_sync(SysBase, tr, tr_open)
#else
#define DSYNC() do { } while (0)
#endif

static const char *TaskName(struct ExecBase *SysBase)
{
    const char *n = FindTask(NULL)->tc_Node.ln_Name;
    return n ? n : "(unnamed)";
}

static BPTR WiFi_Expunge(REGARG(struct WiFiBase * WiFiBase, "a6"))
{
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    BPTR segList = 0;

    D(bug("[WiFi] WiFi_Expunge() from task '%s' pri %ld, opencnt %ld, expunging %ld\n",
          (ULONG)TaskName(SysBase), (LONG)FindTask(NULL)->tc_Node.ln_Pri,
          (ULONG)WiFiBase->w_Device.dd_Library.lib_OpenCnt, (ULONG)WiFiBase->w_Expunging));
    TRACE(WiFiBase, "expunge, opencnt %ld", (ULONG)WiFiBase->w_Device.dd_Library.lib_OpenCnt);

    /* If device's open count is 0, remove it from list and free memory */
    if (WiFiBase->w_Device.dd_Library.lib_OpenCnt == 0)
    {
        struct MsgPort *port;
        struct timerequest *tr;
        BYTE tr_open = 0;

        UWORD negSize = WiFiBase->w_Device.dd_Library.lib_NegSize;
        UWORD posSize = WiFiBase->w_Device.dd_Library.lib_PosSize;

        /* The teardown below waits (firmware replies, the tasks' exit), and
         * while it waits exec can call Expunge again: a memory flush (the
         * stop scripts run "Avail FLUSH" seconds after Miami's QUIT, while
         * Miami's CloseDevice may still be in here) or a second flush.  A
         * second teardown would stop tasks already gone, remove the node
         * twice and free the pool and the base twice.  Only the first call
         * tears down; exec holds Forbid on every path into Expunge, the
         * Forbid pair just makes that explicit. */
        Forbid();
        if (WiFiBase->w_Expunging)
        {
            Permit();
            D(bug("[WiFi] WiFi_Expunge() re-entered from task '%s' while expunging, ignored\n",
                  (ULONG)TaskName(SysBase)));
            TRACE(WiFiBase, "expunge re-entered, ignored");
            return 0;
        }
        WiFiBase->w_Expunging = 1;
        Permit();

        port = CreateMsgPort();
        tr = port ? CreateIORequest(port, sizeof(struct timerequest)) : NULL;

        if (tr != NULL)
        {
            tr_open = (OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, (struct IORequest *)tr, 0) == 0);
        }
        D(bug("[WiFi] Expunge: timer %s, sigalloc %08lx, TDNest %ld IDNest %ld\n",
              (ULONG)(tr_open ? "open" : "NOT open"), FindTask(NULL)->tc_SigAlloc,
              (LONG)SysBase->TDNestCnt, (LONG)SysBase->IDNestCnt));
        DSYNC();

        /* Leave the AP cleanly BEFORE stopping the tasks: disarm the
         * auto-rejoin (its connect intent survives the openers closing, and
         * a fired retry may have just re-associated during Miami's shutdown)
         * and drop the association.  Expunging while still associated leaves
         * a stale session on the AP, which then kicks the NEXT bring-up --
         * ours or another driver's -- with deauth reason 2 "previous session
         * expired".  Mirrors the MNI driver's wm_hw_offline. */
        WiFiBase->w_RejoinIntent = 0;
        WiFiBase->w_RejoinPending = 0;
        if (WiFiBase->w_SDIO && WiFiBase->w_SDIO->s_ReceiverTask)
        {
            LONG err;
            D(bug("[WiFi] Expunge: disassoc\n"));
            DSYNC();
            err = PacketCmdInt(WiFiBase->w_SDIO, BRCMF_C_DISASSOC, 0);
            D(bug("[WiFi] Expunge: disassoc -> %ld, down\n", err));
            DSYNC();
            err = PacketCmdInt(WiFiBase->w_SDIO, BRCMF_C_DOWN, 0);
            D(bug("[WiFi] Expunge: down -> %ld\n", err));
            DSYNC();
        }

        /* Stop tasks.  After a failed WiFi_Init (sdio_init or chip_init
         * failed) w_SDIO and/or w_Unit are NULL and the tasks were never
         * started: signalling through the NULL pointers, and polling their
         * fields in the loop below, used to hang Expunge (Avail FLUSH froze). */
        D(bug("[WiFi] Killing receiver task\n"));
        DSYNC();
        if (WiFiBase->w_SDIO && WiFiBase->w_SDIO->s_ReceiverTask)
            Signal(WiFiBase->w_SDIO->s_ReceiverTask, SIGBREAKF_CTRL_C);
        D(bug("[WiFi] Killing unit task\n"));
        DSYNC();
        if (WiFiBase->w_Unit && WiFiBase->w_Unit->wu_Task)
            Signal(WiFiBase->w_Unit->wu_Task, SIGBREAKF_CTRL_C);

        /* Wait for unit and receiver tasks to finish */
        while ((WiFiBase->w_SDIO && WiFiBase->w_SDIO->s_ReceiverTask != 0) ||
               (WiFiBase->w_Unit && WiFiBase->w_Unit->wu_Task != 0))
        {
            if (tr_open) {
                tr->tr_time.tv_micro = 250000;
                tr->tr_time.tv_secs = 0;
                tr->tr_node.io_Command = TR_ADDREQUEST;
                DoIO(&tr->tr_node);
            }
            D(bug("[WiFi] Receiver: %08lx, Unit: %08lx\n",
                  WiFiBase->w_SDIO ? (ULONG)WiFiBase->w_SDIO->s_ReceiverTask : 0,
                  WiFiBase->w_Unit ? (ULONG)WiFiBase->w_Unit->wu_Task : 0));
        }

        D(bug("[WiFi] Both tasks finished\n"));
        DSYNC();

        /* Power the radio off (WL_ON = ext GPIO 1 low) while unloading.  WiFi_Init's
         * reset is an off/on pair of mailbox calls that keeps WL_ON low for only
         * ~200 us (measured, A500/Pi3, 2026-10-12): on a reload that did not
         * reliably reset a chip still running from the previous session -- CMD5
         * then timed out (sdio_init "Not a SDIO card") or answered with an OCR
         * different from cold boot.  Off here, the chip stays unpowered until
         * the next WiFi_Init switches it on.  Needs only the mailbox; both
         * tasks are stopped, so nothing talks to the chip any more. */
#ifndef WIFI_KEEP_WLON     /* off since 1.13 (default WIFI_KEEP_WLON): the line also powers Bluetooth on the 3A+ */
        if (WiFiBase->w_Request && WiFiBase->w_MailBox)
#else
        if (0)
#endif
        {
            set_extgpio_state(1, 0, WiFiBase);
            TRACE(WiFiBase, "expunge: wl_on off, now %ld", get_extgpio_state(1, WiFiBase));
            D(bug("[WiFi] Expunge: WL_ON off\n"));
            DSYNC();
        }

        if (WiFiBase->w_UtilityBase != NULL)
        {
            CloseLibrary(WiFiBase->w_UtilityBase);
        }
        if (WiFiBase->w_DosBase != NULL)
        {
            CloseLibrary(WiFiBase->w_DosBase);
        }

        D(bug("[WiFi] Expunge: libraries closed, removing node and freeing\n"));
        DSYNC();

        if (tr_open)
            CloseDevice(&tr->tr_node);
        if (tr)
            DeleteIORequest(tr);
        if (port)
            DeleteMsgPort(port);

        /* Return SegList so that DOS can unload the binary */
        segList = WiFiBase->w_SegList;

        Disable();
        /* Remove device node */
        Remove(&WiFiBase->w_Device.dd_Library.lib_Node);
        Enable();

        /* Free memory */
        DeletePool(WiFiBase->w_MemPool);
        FreeMem((APTR)((ULONG)WiFiBase - negSize), negSize + posSize);
    }
    else
    {
        WiFiBase->w_Device.dd_Library.lib_Flags |= LIBF_DELEXP;
    }

    D(bug("[WiFi] WiFi_Expunge() returns %08lx\n", segList));

    return segList;
}

void WiFi_Open(REGARG(struct IOSana2Req * io, "a1"), REGARG(LONG unitNumber, "d0"), REGARG(ULONG flags, "d1"))
{
    struct WiFiBase *WiFiBase = (struct WiFiBase *)io->ios2_Req.io_Device;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct Library *UtilityBase = WiFiBase->w_UtilityBase;

    struct TagItem *tags;
    struct WiFiUnit *unit = WiFiBase->w_Unit;
    struct Opener *opener;
    BYTE error=0;

    D(bug("[WiFi] WiFi_Open(%08lx, %ld, %lx)\n", (ULONG)io, unitNumber, flags));

    /* WiFi_Init leaves w_Unit NULL when the SDIO or chip bring-up failed (it
     * still returns the base, so the device stays in the list).  Every path
     * below dereferences the unit -- with NULL that read/wrote exception-vector
     * memory and could report the unit busy.  Refuse the open instead; an
     * Avail FLUSH then expunges the device and the next open retries init. */
    if (unit == NULL)
    {
        io->ios2_Req.io_Unit = NULL;
        io->ios2_Req.io_Error = IOERR_OPENFAIL;
        bug("[WiFi] OpenDevice refused: hardware init failed\n");
        TRACE(WiFiBase, "open refused: no unit (init failed), sdio %lx",
              (ULONG)WiFiBase->w_SDIO);
        return;
    }

    if (unitNumber != 0)
    {
        error = IOERR_OPENFAIL;
    }
    
    if (io->ios2_Req.io_Message.mn_Length < sizeof(struct IOSana2Req))
    {
        D(bug("[WiFi] Opening device with ordinary IORequest. Allowing limited mode only\n"));
        if (io->ios2_Req.io_Message.mn_Length < sizeof(struct IOStdReq))
        {
            /* Message smaller than regular IORequest? Too bad, break now. */
            error = IOERR_OPENFAIL;
        }
        else
        {
            /* Small IOReqest, only NSCMD command will be allowed. Check sharing now */
            if (unit->wu_Unit.unit_OpenCnt != 0 && 
            ((unit->wu_Flags & IFF_SHARED) == 0 || (flags & SANA2OPF_MINE) != 0))
            {
                error = IOERR_UNITBUSY;
            }
            else
            {
                WiFiBase->w_Device.dd_Library.lib_Flags &= ~LIBF_DELEXP;
                WiFiBase->w_Device.dd_Library.lib_OpenCnt++;
                unit->wu_Unit.unit_OpenCnt++;
                /* Limited-mode opens must still get a valid unit so that
                   WiFi_BeginIO (NSCMD_DEVICEQUERY) and WiFi_Close do not
                   dereference a NULL io_Unit. Tools such as Scout open with a
                   plain IOStdReq and then issue NSCMD_DEVICEQUERY; without this
                   the machine crashed (illegal instruction) on the NULL unit. */
                io->ios2_Req.io_Unit = &unit->wu_Unit;
                io->ios2_Req.io_Error = 0;
                return;
            }
        }
    }

    io->ios2_Req.io_Unit = NULL;
    tags = io->ios2_BufferManagement;
    io->ios2_BufferManagement = NULL;

    /* Device sharing */
    if (error == 0)
    {
        if (unit->wu_Unit.unit_OpenCnt != 0 && 
            ((unit->wu_Flags & IFF_SHARED) == 0 || (flags & SANA2OPF_MINE) != 0))
        {
            error = IOERR_UNITBUSY;
        }
    }    

    /* Set flags, alloc opener */
    if (error == 0)
    {
        opener = AllocMem(sizeof(struct Opener), MEMF_PUBLIC | MEMF_CLEAR);
        io->ios2_BufferManagement = opener;

        if (opener != NULL)
        {
            if ((flags & SANA2OPF_MINE) == 0)
                unit->wu_Flags |= IFF_SHARED;
            if ((flags & SANA2OPB_PROM) != 0)
                unit->wu_Flags |= IFF_PROMISC;
        }
        else
        {
            error = IOERR_OPENFAIL;
        }
    }

    /* No errors so far, increase open counters, handle buffer management etc */
    if (error == 0)
    {
        WiFiBase->w_Device.dd_Library.lib_Flags &= ~LIBF_DELEXP;
        WiFiBase->w_Device.dd_Library.lib_OpenCnt++;
        unit->wu_Unit.unit_OpenCnt++;

        io->ios2_Req.io_Unit = &unit->wu_Unit;

        _NewList(&opener->o_ReadPort.mp_MsgList);
        opener->o_ReadPort.mp_Flags = PA_IGNORE;

        _NewList(&opener->o_OrphanListeners.mp_MsgList);
        opener->o_OrphanListeners.mp_Flags = PA_IGNORE;

        _NewList(&opener->o_EventListeners.mp_MsgList);
        opener->o_EventListeners.mp_Flags = PA_IGNORE;

        opener->o_RXFunc = (APTR)GetTagData(S2_CopyToBuff, (ULONG)opener->o_RXFunc, tags);
        opener->o_TXFunc = (APTR)GetTagData(S2_CopyFromBuff, (ULONG)opener->o_TXFunc, tags);
/*
        opener->o_TXFuncDMA = (APTR)GetTagData(S2_DMACopyFromBuff32, 0, tags);
        opener->o_RXFuncDMA = (APTR)GetTagData(S2_DMACopyToBuff32, 0, tags);
*/
        opener->o_FilterHook = (APTR)GetTagData(S2_PacketFilter, 0, tags);
        
        Disable();
        AddTail((APTR)&unit->wu_Openers, (APTR)opener);
        Enable();

        /* Start unit here? */
        if (!(unit->wu_Flags & IFF_STARTED))
        {
            StartUnit(unit);
        }
    }

    D(bug("[WiFi] WiFi_Open ends with status %ld\n", error));
    TRACE(WiFiBase, "open unit %ld flags %lx len %ld -> err %ld opencnt %ld",
          unitNumber, flags, (ULONG)io->ios2_Req.io_Message.mn_Length, (LONG)error,
          (ULONG)WiFiBase->w_Device.dd_Library.lib_OpenCnt);

    io->ios2_Req.io_Error = error;
}

ULONG WiFi_Close(REGARG(struct IOSana2Req * io, "a1"))
{
    struct WiFiBase *WiFiBase = (struct WiFiBase *)io->ios2_Req.io_Device;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct WiFiUnit *u = (struct WiFiUnit *)io->ios2_Req.io_Unit;
    struct Opener *opener = io->ios2_BufferManagement;

    D(bug("[WiFi] WiFi_Close(%08lx) from task '%s' pri %ld, opencnt %ld flags %02lx sigalloc %08lx\n",
          (ULONG)io, (ULONG)TaskName(SysBase), (LONG)FindTask(NULL)->tc_Node.ln_Pri,
          (ULONG)WiFiBase->w_Device.dd_Library.lib_OpenCnt,
          (ULONG)WiFiBase->w_Device.dd_Library.lib_Flags, FindTask(NULL)->tc_SigAlloc));
    TRACE(WiFiBase, "close len %ld", (ULONG)io->ios2_Req.io_Message.mn_Length);

    /* DO most of things **only** if request is larger than IORequest */
    if (io->ios2_Req.io_Message.mn_Length >= sizeof(struct IOSana2Req))
    {
        /* Stop unit? */

        // ...

        if (opener)
        {
            Disable();
            Remove((struct Node *)opener);
            Enable();

            FreeMem(opener, sizeof(struct Opener));
        }
    }

    u->wu_Unit.unit_OpenCnt--;
    WiFiBase->w_Device.dd_Library.lib_OpenCnt--;

    if (WiFiBase->w_Device.dd_Library.lib_OpenCnt == 0)
    {
        if (WiFiBase->w_Device.dd_Library.lib_Flags & LIBF_DELEXP)
        {
            return WiFi_Expunge(WiFiBase);
        }
    }
    
    return 0;
}

void WiFi_BeginIO(REGARG(struct IOSana2Req * io, "a1"))
{
    struct WiFiBase *WiFiBase = (struct WiFiBase *)io->ios2_Req.io_Device;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct WiFiUnit *unit = (struct WiFiUnit *)io->ios2_Req.io_Unit;

    /* Belt-and-suspenders: never dereference a NULL unit. A request can reach
       BeginIO without a valid io_Unit if the open failed or a caller reuses a
       stale request; fail it cleanly instead of crashing the machine. */
    if (unit == NULL)
    {
        io->ios2_Req.io_Error = IOERR_OPENFAIL;
        if (!(io->ios2_Req.io_Flags & IOF_QUICK))
            ReplyMsg((struct Message *)io);
        return;
    }

    // Try to do the request directly by obtaining the lock, otherwise put in unit's CMD queue
    if (AttemptSemaphore(&unit->wu_Lock))
    {
        HandleRequest(io);
        ReleaseSemaphore(&unit->wu_Lock);
    }
    else
    {
        /* Unit was busy, remove QUICK flag so that Exec will wait for completion properly */
        io->ios2_Req.io_Error = 0;
        io->ios2_Req.io_Flags &= ~IOF_QUICK;
        PutMsg(unit->wu_CmdQueue, (struct Message *)io);
    }
}

LONG WiFi_AbortIO(REGARG(struct IOSana2Req *io, "a1"))
{
    struct WiFiBase *WiFiBase = (struct WiFiBase *)io->ios2_Req.io_Device;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;

    /* AbortIO is a *wish* call. Someone would like to abort current IORequest */
    if (io->ios2_Req.io_Unit != NULL)
    {
        Forbid();
        /* If the IO was not quick and is of type message (not handled yet or in process), abord it and remove from queue */
        if ((io->ios2_Req.io_Flags & IOF_QUICK) == 0 && io->ios2_Req.io_Message.mn_Node.ln_Type == NT_MESSAGE)
        {
            Remove(&io->ios2_Req.io_Message.mn_Node);
            io->ios2_Req.io_Error = IOERR_ABORTED;
            io->ios2_WireError = S2WERR_GENERIC_ERROR;
            ReplyMsg(&io->ios2_Req.io_Message);
        }
        Permit();
    }

    return 0;
}

static const uint32_t wifipi_functions[] = {
    (uint32_t)WiFi_Open,
    (uint32_t)WiFi_Close,
    (uint32_t)WiFi_Expunge,
    (uint32_t)WiFi_ExtFunc,
    (uint32_t)WiFi_BeginIO,
    (uint32_t)WiFi_AbortIO,
    -1
};

const uint32_t InitTable[4] = {
    sizeof(struct WiFiBase), 
    (uint32_t)wifipi_functions, 
    0, 
    (uint32_t)WiFi_Init
};
