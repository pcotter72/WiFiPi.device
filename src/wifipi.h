#ifndef _WIFIPI_H
#define _WIFIPI_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/devices.h>
#include <common/compiler.h>

#include <dos/dos.h>
#include <libraries/dos.h>
#include <intuition/intuitionbase.h>
#include <libraries/expansionbase.h>
#include <devices/timer.h>

#include <stdint.h>

#include "sdio.h"
#include "d11.h"
#include "packet.h"

#define STR(s) #s
#define XSTR(s) STR(s)

#define WIFIPI_VERSION  1     /* fork: deviates from upstream 0.x line */
#define WIFIPI_REVISION 10
#define WIFIPI_PRIORITY -100

struct WiFiUnit;

/* nc_KeyMgmt values (parsed from the prefs "key_mgmt=" line) */
#define NC_KEYMGMT_NONE     0   /* open network                          */
#define NC_KEYMGMT_WPA_PSK  1   /* WPA / WPA2 PSK (firmware supplicant)   */
#define NC_KEYMGMT_SAE      2   /* WPA3 SAE (reserved, not yet wired up)  */

struct NetworkConfig {
    UBYTE *     nc_SSID;
    UBYTE *     nc_PSK;
    UBYTE       nc_Open;        /* TRUE only when key_mgmt=NONE was given  */
    UBYTE       nc_KeyMgmt;     /* NC_KEYMGMT_*                            */
    UBYTE       nc_Country[4];  /* ISO ccode; empty => firmware/CLM default */
};

/* Auto-rejoin: when the AP drops a link we still want (e.g. deauth reason 2
 * "previous session expired" left over from a stale AP-side session), the
 * receiver loop re-issues the saved join after a short grace period.  Wrong-
 * password drops (reason 15 / supplicant timeout) are never retried. */
#define WIFI_REJOIN_DELAY_SECS  1   /* grace before each retry (must beat
                                       Miami's DHCP give-up, ~3 s after the
                                       kick; the AP has already flushed its
                                       stale session by kicking us)          */
#define WIFI_REJOIN_MAX         3   /* retries per confirmed association    */

/* Persistent reconnect (WirelessManager-like): when a retry finds no network
 * (AP rebooting / switched off for a while), or the fast retries above are
 * spent on a network whose password has already worked since Connect(), keep
 * re-issuing the join with a growing pause for as long as the interface is
 * wanted online.  Design choices, not measurements: pauses 2 s, 5 s, then
 * every 10 s (one join scan every 10 s while the AP is gone); a join with no
 * result event at all is written off after 20 s (a normal scan + join +
 * handshake took ~5 s in our logs).  A wrong password still stops at once. */
#define WIFI_REJOIN_PAUSE1_SECS     2
#define WIFI_REJOIN_PAUSE2_SECS     5
#define WIFI_REJOIN_PAUSE_SECS      10
#define WIFI_REJOIN_WATCHDOG_SECS   20

/* Connection-event log ring (struct ConnLog, CONNLOG_LINES/LINELEN) — filled by
 * ProcessEvent / Connect, drained by the 'wifilog' tool.  The canonical layout
 * now lives in the shared wifipi_connlog.h so wifilog can read the MNI driver's
 * ring directly (the MNI driver also publishes a WiFiPiConnLogPublic anchor). */
#include "wifipi_connlog.h"

struct WiFiBase
{
    struct Device       w_Device;
    BPTR                w_SegList;
    struct ExecBase *   w_SysBase;
    struct Library *    w_UtilityBase;
    struct WiFiUnit *   w_Unit;
    struct Library *    w_DosBase;
    APTR                w_DeviceTreeBase;
    APTR                w_SDIOBase;
    APTR                w_MailBox;
    APTR                w_GPIOBase;
    APTR                w_RequestOrig;
    APTR                w_MemPool;
    ULONG *             w_Request;
    ULONG               w_SDIOClock;
    struct SDIO *       w_SDIO;
    UBYTE *             w_NetworkConfigVar;
    ULONG               w_NetworkConfigLength;
    struct NetworkConfig    w_NetworkConfig;
    struct ConnLog      w_ConnLog;          /* connection-diagnostics ring */

    /* Auto-rejoin state.  Armed by ProcessEvent (receiver task) on link-down,
     * fired by the receiver loop via the async "join" setter; Connect() saves
     * the join and (re)sets the intent, the offline seams clear it. */
    struct ExtJoinParams w_RejoinParams;    /* last join issued by Connect() */
    struct timeval      w_RejoinTime;       /* not-before time of the retry  */
    struct timeval      w_RejoinFiredAt;    /* when the in-flight join left  */
    UBYTE               w_RejoinValid;      /* w_RejoinParams is usable      */
    UBYTE               w_RejoinIntent;     /* we should be associated       */
    UBYTE               w_RejoinBlocked;    /* wrong password: never retry   */
    UBYTE               w_RejoinPending;    /* retry armed, not yet fired    */
    UBYTE               w_RejoinTimeValid;  /* w_RejoinTime computed         */
    UBYTE               w_RejoinAttempts;   /* retries used since success    */
    UBYTE               w_RejoinInFlight;   /* a retry join awaits its result*/
    UBYTE               w_RejoinMisses;     /* persistent-phase tries so far */
    UBYTE               w_RejoinDelay;      /* pause of the armed retry (s)  */
    UBYTE               w_Expunging;        /* WiFi_Expunge is tearing down:
                                               a second call (Avail FLUSH
                                               while Miami's CloseDevice is
                                               already expunging) must not
                                               tear down again             */
    UBYTE               w_SupKeyed;         /* 4-way handshake completed at
                                               least once since Connect().
                                               Kicks BEFORE it are flagged in
                                               the log: on a retry they mean
                                               "wrong password" (some APs
                                               kick with reason 2, not 15)   */
    UBYTE               w_JoinDone;         /* E_SET_SSID success seen for
                                               this Connect(): the firmware
                                               has completed the join       */
    UBYTE               w_ConnectReported;  /* S2EVENT_CONNECT sent for this
                                               link-up. It goes out once the
                                               link is up, the keys are in
                                               (WPA) and the join is done -
                                               whichever comes last (see
                                               ReportConnectIfReady)        */
    struct TimerBase *  w_TimerBase;        /* published by the receiver task
                                               so ArmRejoin (same task) can
                                               stamp w_RejoinTime at the kick
                                               itself, not a wakeup later    */
    UBYTE               w_Width5G;          /* widest 5 GHz channel to use:
                                               20, 40 or 80 MHz (1.10).  Set
                                               by wifi_load_prefs from
                                               ENV:CAOSwifi/Width5G, default
                                               20; 0 = prefs never loaded,
                                               taken as 20                  */
    UBYTE               w_Width5GFromEnv;   /* w_Width5G came from the ENV
                                               variable (for the log line)  */
};

struct WiFiNetwork {
    struct MinNode      wn_Node;
    UBYTE               wn_BSID[6];         // MAC of broadcast station
    WORD                wn_RSSI;            // Relative signal strength
    UBYTE               wn_SSIDLength;      // Length of network SSID
    UBYTE               wn_SSID[33];        // SSID
    UBYTE               wn_LastUpdated;     // Cleared on update, increased of not updated
    UWORD               wn_BeaconPeriod;
    struct ChannelInfo  wn_ChannelInfo;     // Channel spec and info
    ULONG               wn_IELength;
    UBYTE *             wn_IE;
};

struct Chip;

struct Core {
    struct MinNode      c_Node;
    struct Chip *       c_Chip;
    ULONG               c_BaseAddress;
    ULONG               c_WrapBase;
    UWORD               c_CoreID;
    UBYTE               c_CoreREV;
};

struct Chip {
    struct WiFiBase     *c_WiFiBase;
    struct SDIO         *c_SDIO;

    UWORD               c_ChipID;
    UWORD               c_ChipREV;

    ULONG               c_Caps;
    ULONG               c_CapsExt;
    ULONG               c_PMUCaps;
    ULONG               c_PMURev;

    APTR                c_FirmwareBase;
    ULONG               c_FirmwareSize;

    APTR                c_CLMBase;
    ULONG               c_CLMSize;

    APTR                c_ConfigBase;
    ULONG               c_ConfigSize;

    ULONG               c_RAMBase;
    ULONG               c_RAMSize;
    ULONG               c_SRSize;

    struct MinList      c_Cores;

    UBYTE               c_D11Type;

    struct Core *       (*GetCore)(struct Chip *chip, UWORD coreID);
    void                (*SetPassive)(struct Chip *);
    BOOL                (*SetActive)(struct Chip *, ULONG resetVector);
    BOOL                (*IsCoreUp)(struct Chip *, struct Core *);
    void                (*DisableCore)(struct Chip *, struct Core *, ULONG preReset, ULONG reset);
    void                (*ResetCore)(struct Chip *, struct Core *, ULONG preReset, ULONG reset, ULONG postReset);
};

#define ForeachNode(list, node)                        \
for                                                    \
(                                                      \
    node = (void *)(((struct MinList *)(list))->mlh_Head); \
    ((struct MinNode *)(node))->mln_Succ;                  \
    node = (void *)(((struct MinNode *)(node))->mln_Succ)  \
)

#define ForeachNodeSafe(list, node, next)              \
for                                                       \
(                                                         \
    *(void **)&node = (void *)(((struct MinList *)(list))->mlh_Head); \
    (*(void **)&next = (void *)((struct MinNode *)(node))->mln_Succ); \
    *(void **)&node = (void *)next                                \
)

struct Key
{
    ULONG k_Type;
    ULONG k_Length;
    APTR  k_Key;
    ULONG k_RXCount;
};

struct WiFiUnit
{
    struct Unit             wu_Unit;
    struct MinList          wu_Openers;
    struct MinList          wu_MulticastRanges;
    struct MinList          wu_TypeTrackers;
    struct WiFiBase *       wu_Base;
    struct Task *           wu_Task;
    struct SignalSemaphore  wu_Lock;
    struct MsgPort *        wu_CmdQueue;
    struct MsgPort *        wu_ScanQueue;
    struct IOSana2Req *     wu_ScanRequest;
    struct Sana2DeviceStats wu_Stats;
    struct TimerBase *      wu_TimerBase;
    ULONG                   wu_Flags;
    UBYTE                   wu_OrigEtherAddr[6];
    UBYTE                   wu_EtherAddr[6];

    struct Key              wu_Keys[4];
    struct ExtJoinParams    wu_JoinParams;
    UBYTE *                 wu_AssocIE;
    UWORD                   wu_AssocIELength;
    UBYTE *                 wu_WPAInfo;
};

struct MulticastRange {
    struct MinNode  mr_Node;
    ULONG           mr_UseCount;
    uint64_t        mr_LowerBound;
    uint64_t        mr_UpperBound;
};

struct Opener
{
    struct MinNode      o_Node;
    struct MsgPort      o_ReadPort;
    struct MsgPort      o_OrphanListeners;
    struct MsgPort      o_EventListeners;
    struct Hook *       o_FilterHook;
    BOOL              (*o_RXFunc)(REGARG(APTR, "a0"), REGARG(APTR, "a1"), REGARG(ULONG, "d0"));
    BOOL              (*o_TXFunc)(REGARG(APTR, "a0"), REGARG(APTR, "a1"), REGARG(ULONG, "d0"));
};

/* Standard interface flags (netdevice->flags). */
#define IFF_UP          0x1             /* interface is up              */
#define IFF_BROADCAST   0x2             /* broadcast address valid      */
#define IFF_DEBUG       0x4             /* turn on debugging            */
#define IFF_LOOPBACK    0x8             /* is a loopback net            */
#define IFF_POINTOPOINT 0x10            /* interface is has p-p link    */
#define IFF_NOTRAILERS  0x20            /* avoid use of trailers        */
#define IFF_RUNNING     0x40            /* resources allocated          */
#define IFF_NOARP       0x80            /* no ARP protocol              */
#define IFF_PROMISC     0x100           /* receive all packets          */
#define IFF_ALLMULTI    0x200           /* receive all multicast packets*/

#define IFF_MASTER      0x400           /* master of a load balancer    */
#define IFF_SLAVE       0x800           /* slave of a load balancer     */

#define IFF_MULTICAST   0x1000          /* Supports multicast           */

#define IFF_VOLATILE    (IFF_LOOPBACK|IFF_POINTOPOINT|IFF_BROADCAST|IFF_MASTER|IFF_SLAVE|IFF_RUNNING)

#define IFF_PORTSEL     0x002000         /* can set media type           */
#define IFF_AUTOMEDIA   0x004000         /* auto media select active     */
#define IFF_DYNAMIC     0x008000         /* dialup device with changing addresses*/
#define IFF_SHARED      0x010000         /* interface may be shared */
#define IFF_CONFIGURED  0x020000         /* interface already configured */
#define IFF_STARTED     0x040000         /* interface already started */
#define IFF_ONLINE      0x080000         /* interface online */
#define IFF_CONNECTED   0x100000         /* interface connected to network */

static inline __attribute__((always_inline)) void putch(REGARG(UBYTE data, "d0"), REGARG(APTR ignore, "a3"))
{
    (void)ignore;
    if (data == 0)
        return;
#ifdef WIFI_DEBUG_SASHIMI
    /* Route through exec RawPutChar (LVO -516) so Sashimi (which patches
     * RawPutChar) can capture the log.  putch is a RawDoFmt callback, so a6
     * must be saved/restored explicitly around the call -- a named-register
     * a6 would not be restored and would corrupt RawDoFmt's base. */
    {
        APTR sb = *(APTR *)4UL;
        register UBYTE d0v asm("d0") = data;
        asm volatile(
            "move.l a6,-(sp)\n\t"
            "move.l %1,a6\n\t"
            "jsr    -516(a6)\n\t"
            "move.l (sp)+,a6"
            : "+d"(d0v)
            : "a"(sb)
            : "d1","a0","a1","cc","memory");
    }
#elif defined(WIFI_QUIET)
    /* Release builds print nothing (bug() is compiled out below as well). */
    (void)data;
#else
    /* Emu68 native debug console trap.  Only for builds without our flags
     * (e.g. upstream's CMake build): Emu68 9e69a86+ publishes this port in
     * /emu68/diag "debug-port" and plans to move it above RAM when RAM
     * reaches 0xdeadbeef ("prepare for moving debug address", b0ae764), where
     * a write here would land in memory. */
    *(UBYTE*)0xdeadbeef = data;
#endif
}


static inline uint64_t LE64(uint64_t x) { return __builtin_bswap64(x); }
static inline uint32_t LE32(uint32_t x) { return __builtin_bswap32(x); }
static inline uint16_t LE16(uint16_t x) { return __builtin_bswap16(x); }

static inline ULONG rd32(APTR addr, ULONG offset)
{
    APTR addr_off = (APTR)((ULONG)addr + offset);
    ULONG val = LE32(*(volatile ULONG *)addr_off);
    asm volatile("nop");
    return val;
}

static inline void wr32(APTR addr, ULONG offset, ULONG val)
{
    APTR addr_off = (APTR)((ULONG)addr + offset);
    *(volatile ULONG *)addr_off = LE32(val);
    asm volatile("nop");
}

static inline ULONG rd32be(APTR addr, ULONG offset)
{
    APTR addr_off = (APTR)((ULONG)addr + offset);
    ULONG val = *(volatile ULONG *)addr_off;
    asm volatile("nop");
    return val;
}

static inline void wr32be(APTR addr, ULONG offset, ULONG val)
{
    APTR addr_off = (APTR)((ULONG)addr + offset);
    *(volatile ULONG *)addr_off = val;
    asm volatile("nop");
}

struct WiFiBase * WiFi_Init(REGARG(struct WiFiBase *base, "d0"), REGARG(BPTR seglist, "a0"),
                            REGARG(struct ExecBase *SysBase, "a6"));

#if defined(WIFI_QUIET) && !defined(WIFI_DEBUG_SASHIMI)
/* Release: the bare bug() diagnostics went to the Emu68 serial console via
 * 0xdeadbeef, which no user sees and whose address newer kernels may move.
 * Compiled out (arguments are type-checked but not evaluated); 'wifilog' (RAM
 * connection log) and the Sashimi builds are the diagnostic channels. */
#define bug(string, ...) \
    do { if (0) { ULONG args[] = {0, __VA_ARGS__}; RawDoFmt((CONST_STRPTR)string, &args[1], (APTR)putch, NULL); } } while(0)
#else
#define bug(string, ...) \
    do { ULONG args[] = {0, __VA_ARGS__}; RawDoFmt((CONST_STRPTR)string, &args[1], (APTR)putch, NULL); } while(0)
#endif

/* Append one human-readable line to the connection-event log ring.  Always
 * compiled in (unlike D(bug())) -- it writes to RAM only, never serial/DOS, and
 * only fires on connection control-plane events.  Retrieved via the 'wifilog'
 * tool (WIFIPI_GETCONNLOG). */
void ConnLog(struct WiFiBase *base, CONST_STRPTR fmt, ULONG *args);

#define CLOG(base, string, ...) \
    do { ULONG _cla[] = {0, __VA_ARGS__}; ConnLog((base), (CONST_STRPTR)(string), &_cla[1]); } while(0)

/* Diagnostic trace (build.py --trace): a CLOG line prefixed with the BCM
 * system-timer CLO in ms (0xf2003004, as delay_us uses).  RAM ring only, so it
 * barely changes timing; read it with 'wifilog' (T:wifidebug).  Compiled out
 * in every normal build. */
#if defined(WIFI_TRACE) && defined(WIFI_TRACE_SERIAL)
/* build.py --trace-serial: same lines, printed through bug() (RawPutChar ->
 * Sashimi) so they survive a device that never finishes its init. */
#define TRACE(base, string, ...) \
    do { (void)(base); bug("[T %ld] " string "\n", LE32(*(volatile ULONG *)0xf2003004) / 1000, __VA_ARGS__); } while (0)
#elif defined(WIFI_TRACE)
#define TRACE(base, string, ...) \
    CLOG((base), "%ld " string, LE32(*(volatile ULONG *)0xf2003004) / 1000, __VA_ARGS__)
#else
#define TRACE(base, string, ...) do { } while (0)
#endif


BOOL LoadFirmware(struct Chip *chip);

int chip_init(struct SDIO *sdio);

void _NewList(APTR listPTR);
void _bzero(APTR ptr, ULONG sz);
APTR _memcpy(APTR dst, CONST_APTR src, ULONG sz);
ULONG _strlen(CONST_STRPTR c);
STRPTR _strncpy(STRPTR dst, CONST_STRPTR src, ULONG len);
STRPTR _strcpy(STRPTR dst, CONST_STRPTR src);
int _strcmp(CONST_STRPTR s1, CONST_STRPTR s2);
int _strncmp(CONST_STRPTR s1, CONST_STRPTR s2, ULONG n);
void StartUnit(struct WiFiUnit *unit);
void StartUnitTask(struct WiFiUnit *unit);
void HandleRequest(struct IOSana2Req *io);
APTR AllocPooledClear(APTR pool, ULONG byteSize);
APTR AllocVecPooledClear(APTR pool, ULONG byteSize);
APTR AllocVecPooled(APTR pool, ULONG byteSize);
void FreeVecPooled(APTR pool, APTR buf);
void ProcessDataPacket(struct SDIO *, UBYTE *, ULONG);
void ParseConfig(struct WiFiBase *WiFiBase);
void ReportEvents(struct WiFiUnit *unit, ULONG eventSet);

#endif
