#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <exec/io.h>
#include <exec/alerts.h>
#include <devices/timer.h>
#include <devices/sana2wireless.h>

#if defined(__INTELLISENSE__)
#include <clib/exec_protos.h>
#include <clib/utility_protos.h>
#include <clib/timer_protos.h>
#else
#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/timer.h>
#endif

#include "d11.h"
#include "sdio.h"
#include "brcm.h"
#include "wifipi.h"
#include "packet.h"
#include "brcm_wifi.h"

#ifndef	PAD
#define	_PADLINE(line)	pad ## line
#define	_XSTR(line)	_PADLINE(line)
#define	PAD		_XSTR(__LINE__)
#endif

/*
 * brcmfmac sdio bus specific header
 * This is the lowest layer header wrapped on the packets transmitted between
 * host and WiFi dongle which contains information needed for SDIO core and
 * firmware
 *
 * It consists of 3 parts: hardware header, hardware extension header and
 * software header
 * hardware header (frame tag) - 4 bytes
 * Byte 0~1: Frame length
 * Byte 2~3: Checksum, bit-wise inverse of frame length
 * hardware extension header - 8 bytes
 * Tx glom mode only, N/A for Rx or normal Tx
 * Byte 0~1: Packet length excluding hw frame tag
 * Byte 2: Reserved
 * Byte 3: Frame flags, bit 0: last frame indication
 * Byte 4~5: Reserved
 * Byte 6~7: Tail padding length
 * software header - 8 bytes
 * Byte 0: Rx/Tx sequence number
 * Byte 1: 4 MSB Channel number, 4 LSB arbitrary flag
 * Byte 2: Length of next data frame, reserved for Tx
 * Byte 3: Data offset
 * Byte 4: Flow control bits, reserved for Tx
 * Byte 5: Maximum Sequence number allowed by firmware for Tx, N/A for Rx packet
 * Byte 6~7: Reserved
 */
#define SDPCM_HWHDR_LEN			4
#define SDPCM_HWEXT_LEN			8
#define SDPCM_SWHDR_LEN			8
#define SDPCM_HDRLEN			(SDPCM_HWHDR_LEN + SDPCM_SWHDR_LEN)
/* software header */
#define SDPCM_SEQ_MASK			0x000000ff
#define SDPCM_SEQ_WRAP			256
#define SDPCM_CHANNEL_MASK		0x00000f00
#define SDPCM_CHANNEL_SHIFT		8
#define SDPCM_CONTROL_CHANNEL	0	/* Control */
#define SDPCM_EVENT_CHANNEL		1	/* Asyc Event Indication */
#define SDPCM_DATA_CHANNEL		2	/* Data Xmit/Recv */
#define SDPCM_GLOM_CHANNEL		3	/* Coalesced packets */
#define SDPCM_TEST_CHANNEL		15	/* Test/debug packets */
#define SDPCM_GLOMDESC(p)		(((u8 *)p)[1] & 0x80)
#define SDPCM_NEXTLEN_MASK		0x00ff0000
#define SDPCM_NEXTLEN_SHIFT		16
#define SDPCM_DOFFSET_MASK		0xff000000
#define SDPCM_DOFFSET_SHIFT		24
#define SDPCM_FCMASK_MASK		0x000000ff
#define SDPCM_WINDOW_MASK		0x0000ff00
#define SDPCM_WINDOW_SHIFT		8

struct PacketHeaderHW {
    UWORD ph_Length;
    UWORD ph_ChkSum;
} __attribute__((packed));

struct GlomHeader {
    UWORD gh_Length;
    UBYTE gh_ReservedB;
    UBYTE gh_LastItem;
    UWORD gh_ReservedW;
    UWORD gh_TailPad;
} __attribute__((packed));

struct PacketHeaderSW {
    UBYTE c_Seq;
    UBYTE c_ChannelFlag;
    UBYTE c_NextLength;
    UBYTE c_DataOffset;
    UBYTE c_FlowControl;
    UBYTE c_MaxSeq;
    UBYTE c_Reserved[2];
} __attribute__((packed));

struct Packet {
    // Hardware header
    UWORD p_Length;
    UWORD c_ChkSum;
    // Software header
    UBYTE c_Seq;
    UBYTE c_ChannelFlag;
    UBYTE c_NextLength;
    UBYTE c_DataOffset;
    UBYTE c_FlowControl;
    UBYTE c_MaxSeq;
    UBYTE c_Reserved[2];
} __attribute__((packed));

#define BCDC_DCMD_ERROR		0x01		/* 1=cmd failed */
#define BCDC_DCMD_SET		0x02		/* 0=get, 1=set cmd */

struct PacketCmd {
    ULONG c_Command;
    ULONG c_Length;
    UWORD c_Flags;
    UWORD c_ID;
    ULONG c_Status;
} __attribute__((packed));

struct EtherHeader {
    UBYTE eh_Dest[6];
    UBYTE eh_Src[6];
    UWORD eh_Type;
} __attribute__((packed));

#define ETHERHDR_TYPE_LINK_CTL  0x886c

struct BCMEtherHeader {
    UWORD beh_Subtype;
    UWORD beh_Length;
    UBYTE beh_Version;
    UBYTE beh_OUI[3];
    UWORD beh_UsrSubtype;
} __attribute__((packed));

#define BCMETHHDR_OUI   "\0x00\0x10\0x18"
#define BCMETHHDR_SUBTYPE_EVENT 1

struct EtherAddr {
    UBYTE ea_Addr[6];
} __attribute__((packed));

struct PacketEvent {
    struct EtherHeader      e_EthHeader;
    struct BCMEtherHeader   e_Header;
    UWORD                   e_Version;
    UWORD                   e_Flags;
    ULONG                   e_EventType;
    ULONG                   e_Status;
    ULONG                   e_Reason;
    ULONG                   e_AuthType;
    ULONG                   e_DataLen;
    struct EtherAddr        e_Address;
    char                    e_IFName[16];
    UBYTE                   e_IFIdx;
    UBYTE                   e_BSSCFgIdx;
} __attribute__((packed));

struct BSSInfo {
    ULONG   bssi_Version;
    ULONG   bssi_Length;
    UBYTE   bssi_ID[6];
    UWORD   bssi_BeaconPeriod;
    UWORD   bssi_Capability;
    UBYTE   bssi_SSIDLength;
    UBYTE   bssi_SSID[32];
    UBYTE   PAD;
    ULONG   bssi_NRates;
    UBYTE   bssi_Rates[16];
    UWORD   bssi_ChanSpec;      // 72
    UWORD   bssi_ATimWindow;
    UBYTE   bssi_DTimPeriod;
    UBYTE   PAD;
    UWORD   bssi_RSSI;
    UBYTE   bssi_PHYNoise;
    UBYTE   bssi_NCap;
    UWORD   PAD;
    ULONG   bssi_NBSSCap;
    UBYTE   bssi_CtlCh;
    UBYTE   PAD[3];
    ULONG   bssi_Reserved32[1];
    UBYTE   bssi_Flags;
    UBYTE   bssi_Reserved[3];
    UBYTE   bssi_BasicMCS[16];
    UWORD   bssi_IEOffset;
    UWORD   PAD;
    ULONG   bssi_IELength;
    UWORD   bssi_SNR;
} __attribute__((packed));

struct EScanResult {
    ULONG   esr_Length;
    ULONG   esr_Version;
    UWORD   esr_SyncID;
    UWORD   esr_BSSCount;
    struct BSSInfo esr_BSSInfo[];
} __attribute__((packed));

struct PacketMessage {
    struct Message  pm_Message;
    APTR            pm_RecvBuffer;
    ULONG           pm_RecvSize;
    APTR            pm_PacketData;
    /* 1.9, receiver task only: when the command went to the firmware, and
     * set when it was written off unanswered (FWCMD_TIMEOUT).  16 bytes, so
     * the frame below stays at offset 48 (a multiple of 16, as 32 was). */
    struct timeval  pm_SentAt;
    ULONG           pm_TimedOut;
    ULONG           pm_Pad;
    struct Packet   pm_PacketHeader[];
};


#ifdef WIFI_QUIET
#define D(x) do { if (0) { x; } } while (0)   /* compiled out, no logging */
#else
#define D(x) x
#endif

#define VENDOR_SPECIFIC_IE  221
#define WLAN_EID_RSN 48

/* ---- Connection-event log -------------------------------------------------
 * ConnLog() formats one line (RawDoFmt) into a stack buffer and copies it into
 * the WiFiBase ring under Forbid (the writer is the packet-receiver task; the
 * reader is the unit task servicing WIFIPI_GETCONNLOG).  RAM only -- no serial,
 * no DOS, no allocation -- and only ever called from control-plane event paths,
 * so it never touches the data fast-path. */
struct LogPut { char *lp_Pos; char *lp_End; };

static void logputch(REGARG(UBYTE c, "d0"), REGARG(struct LogPut *ctx, "a3"))
{
    if (ctx->lp_Pos < ctx->lp_End)
        *ctx->lp_Pos++ = (char)c;
}

void ConnLog(struct WiFiBase *base, CONST_STRPTR fmt, ULONG *args)
{
    struct ExecBase *SysBase = base->w_SysBase;
    struct ConnLog *cl = &base->w_ConnLog;
    char line[CONNLOG_LINELEN];
    struct LogPut ctx;
    ULONG slot;
    char *d;
    const char *s;
    int n;

    ctx.lp_Pos = line;
    ctx.lp_End = line + CONNLOG_LINELEN - 1;
    RawDoFmt((CONST_STRPTR)fmt, args, (APTR)logputch, &ctx);
    *ctx.lp_Pos = 0;

    Forbid();
    slot = cl->cl_NextSeq % CONNLOG_LINES;
    d = cl->cl_Lines[slot];
    s = line;
    n = CONNLOG_LINELEN - 1;
    while (n-- && (*d++ = *s++))
        ;
    cl->cl_Lines[slot][CONNLOG_LINELEN - 1] = 0;
    cl->cl_NextSeq++;
    Permit();
}

/* 802.11 deauth/disassoc reason code -> plain-English explanation. */
static CONST_STRPTR reason_str(ULONG r)
{
    switch (r)
    {
        case 0:  return (CONST_STRPTR)"no reason given";
        case 1:  return (CONST_STRPTR)"unspecified reason";
        case 2:  return (CONST_STRPTR)"previous session expired";
        case 3:  return (CONST_STRPTR)"the access point is shutting down";
        case 4:  return (CONST_STRPTR)"disconnected for being idle too long";
        case 5:  return (CONST_STRPTR)"the access point is too busy";
        case 6:  return (CONST_STRPTR)"protocol error (out of sequence)";
        case 7:  return (CONST_STRPTR)"protocol error (out of sequence)";
        case 8:  return (CONST_STRPTR)"the access point is leaving";
        case 9:  return (CONST_STRPTR)"not authenticated";
        case 13: return (CONST_STRPTR)"invalid security settings";
        case 14: return (CONST_STRPTR)"data security (MIC) check failed";
        case 15: return (CONST_STRPTR)"wrong password (security handshake timed out)";
        case 16: return (CONST_STRPTR)"group-key handshake timed out";
        case 17: return (CONST_STRPTR)"security settings do not match the network";
        case 18: return (CONST_STRPTR)"incompatible encryption (group cipher)";
        case 19: return (CONST_STRPTR)"incompatible encryption (pairwise cipher)";
        case 20: return (CONST_STRPTR)"incompatible key management";
        case 23: return (CONST_STRPTR)"802.1X authentication failed";
        case 24: return (CONST_STRPTR)"encryption type rejected by the access point";
        default: return (CONST_STRPTR)"unknown reason";
    }
}

/* BRCMF_E_STATUS_* (join / set-ssid result) -> plain-English explanation. */
static CONST_STRPTR setssid_status_str(ULONG s)
{
    switch (s)
    {
        case 0:  return (CONST_STRPTR)"success";
        case 1:  return (CONST_STRPTR)"the attempt failed";
        case 2:  return (CONST_STRPTR)"timed out";
        case 3:  return (CONST_STRPTR)"the network was not found";
        case 4:  return (CONST_STRPTR)"cancelled";
        case 5:  return (CONST_STRPTR)"no response from the access point";
        default: return (CONST_STRPTR)"the attempt failed";
    }
}

/* BWFM_E_STATUS_* name (include/bwfmreg.h 736-751), for log lines that give
 * the raw status (1.12: E_AUTH, so a refusal can be told from a timeout). */
static CONST_STRPTR event_status_name(ULONG s)
{
    switch (s)
    {
        case 0:  return (CONST_STRPTR)"SUCCESS";
        case 1:  return (CONST_STRPTR)"FAIL";
        case 2:  return (CONST_STRPTR)"TIMEOUT";
        case 3:  return (CONST_STRPTR)"NO_NETWORKS";
        case 4:  return (CONST_STRPTR)"ABORT";
        case 5:  return (CONST_STRPTR)"NO_ACK";
        case 6:  return (CONST_STRPTR)"UNSOLICITED";
        case 7:  return (CONST_STRPTR)"ATTEMPT";
        default: return (CONST_STRPTR)"other";
    }
}

/* Firmware WPA-supplicant state (BRCMF_E_PSK_SUP status) -> plain text.
 * KEYED (6) = the 4-way handshake completed (password accepted); TIMEOUT (7)
 * almost always means the Wi-Fi password is wrong. */
static CONST_STRPTR sup_status_str(ULONG s)
{
    switch (s)
    {
        case 0:  return (CONST_STRPTR)"idle";
        case 1:  return (CONST_STRPTR)"starting";
        case 2:  return (CONST_STRPTR)"requesting identity";
        case 3:  return (CONST_STRPTR)"authenticating";
        case 4:  return (CONST_STRPTR)"authenticated";
        case 5:  return (CONST_STRPTR)"exchanging keys";
        case 6:  return (CONST_STRPTR)"password accepted";
        case 7:  return (CONST_STRPTR)"FAILED - the password is probably wrong";
        default: return (CONST_STRPTR)"in progress";
    }
}



/*
static const UBYTE WPA_OUI_TYPE[] = {0x00, 0x50, 0xf2, 1};
static const UBYTE WPA_CIPHER_SUITE_NONE[] = {0x00, 0x50, 0xf2, 0};
static const UBYTE WPA_CIPHER_SUITE_WEP40[] = {0x00, 0x50, 0xf2, 1};
static const UBYTE WPA_CIPHER_SUITE_TKIP[] = {0x00, 0x50, 0xf2, 2};
static const UBYTE WPA_CIPHER_SUITE_CCMP[] = {0x00, 0x50, 0xf2, 4};
static const UBYTE WPA_CIPHER_SUITE_WEP104[] = {0x00, 0x50, 0xf2, 5};

static const UBYTE RSN_CIPHER_SUITE_NONE[] = {0x00, 0x0f, 0xac, 0};
static const UBYTE RSN_CIPHER_SUITE_WEP40[] = {0x00, 0x0f, 0xac, 1};
static const UBYTE RSN_CIPHER_SUITE_TKIP[] = {0x00, 0x0f, 0xac, 2};
static const UBYTE RSN_CIPHER_SUITE_CCMP[] = {0x00, 0x0f, 0xac, 4};
static const UBYTE RSN_CIPHER_SUITE_WEP104[] = {0x00, 0x0f, 0xac, 5};
*/



/* Traverse a string of 1-byte tag/1-byte length/variable-length value
 * triples, returning a pointer to the substring whose first element
 * matches tag
 */
struct TLV * brcmf_parse_tlvs(void *buf, ULONG buflen, UBYTE key)
{
    struct TLV *elt = buf;
    ULONG totlen = buflen;

    /* find tagged parameter */
    while (totlen >= TLV_HDR_LEN) {
        ULONG len = elt->len;

        /* validate remaining totlen */
        if ((elt->id == key) && (totlen >= (len + TLV_HDR_LEN)))
            return elt;

        elt = (struct TLV*)((UBYTE *)elt + (len + TLV_HDR_LEN));
        totlen -= (len + TLV_HDR_LEN);
    }

    return NULL;
}

int my_memcmp(const UBYTE *s1, const UBYTE *s2, ULONG len)
{
    for (ULONG i=0; i < len; i++)
    {
        if (s1[i] > s2[i]) return 1;
        else if (s1[i] < s2[i]) return -1;
    }
    return 0;
}

static int brcmf_tlv_has_ie(UBYTE *ie, UBYTE **tlvs, ULONG *tlvs_len,
		 const UBYTE *oui, ULONG oui_len, UBYTE type)
{
    /* If the contents match the OUI and the type */
    if (ie[TLV_LEN_OFF] >= oui_len + 1 &&
        !my_memcmp(&ie[TLV_BODY_OFF], oui, oui_len) &&
        type == ie[TLV_BODY_OFF + oui_len]) {
        return TRUE;
    }

    if (tlvs == NULL)
        return FALSE;

    /* point to the next ie */
    ie += ie[TLV_LEN_OFF] + TLV_HDR_LEN;
    /* calculate the length of the rest of the buffer */
    *tlvs_len -= (int)(ie - *tlvs);
    /* update the pointer to the start of the buffer */
    *tlvs = ie;

    return FALSE;
}

struct VsTLV * FindWPAIE(UBYTE *data, ULONG len)
{
    const struct TLV *ie;

    while ((ie = brcmf_parse_tlvs(data, len, VENDOR_SPECIFIC_IE)))
    {
        if (brcmf_tlv_has_ie((UBYTE *)ie, &data, &len,
                        WPA_OUI, TLV_OUI_LEN, WPA_OUI_TYPE))
            return (struct VsTLV *)ie;
    }
    return NULL;
}

#define WPA_VERSION_1   1
#define WPA_VERSION_2   2
#define WPA_VERSION_3   4

int SetWPAVersion(struct SDIO *sdio, struct WiFiNetwork *network, ULONG wpa_versions)
{
    ULONG val = 0;
    (void)network;
    (void)wpa_versions;

    if (wpa_versions & WPA_VERSION_1)
        val = WPA_AUTH_PSK | WPA_AUTH_UNSPECIFIED;
    else if (wpa_versions & WPA_VERSION_2)
        val = WPA2_AUTH_PSK | WPA2_AUTH_UNSPECIFIED;
    else if (wpa_versions & WPA_VERSION_3)
        val = WPA3_AUTH_SAE_PSK;
    else
        val = WPA_AUTH_DISABLED;

    return PacketSetVarInt(sdio, "wpa_auth", val);
}

#define SCANNER_STACKSIZE       (16384 / sizeof(ULONG))
#define SCANNER_PRIORITY         0


#define PACKET_RECV_STACKSIZE   (65536 / sizeof(ULONG))
#define PACKET_RECV_PRIORITY    5

/*
 * Receiver timing, after Tinic Uro's WiFiPi fork (commits 7f98752, 1df41b3,
 * f97a098, 4695bf8; measured on an A1200 + PiStorm32 Lite, 5 GHz,
 * 2026-09-18/19).  The fast path is the poller (PacketPoller below), which
 * wakes the receiver the moment the card's line is up or a write has waited
 * POLL_WRITE_US.  The timer tick is the fallback that wakes everything when
 * the machine was idle, in three steps: PACKET_WAIT_DELAY_MIN (2 ms) right
 * after a frame in or out -- TX credits ride the header of the next frame
 * read, and a 10 ms tick there halved TX (61 -> 29 Mbit/s); while an exchange
 * is recent (PACKET_QUIET_US) a PACKET_WAIT_DELAY_MAX MICROHZ tick; after
 * that a PACKET_WAIT_DELAY_IDLE VBLANK tick, which rides the vertical-blank
 * interrupt the machine takes anyway.  Each tick costs 155-220 us on Emu68
 * (timer.device + Exec dispatch + the header read), so the count is what is
 * spent: 500 ticks a second idle was 9.8% of the machine, the three-step
 * schedule 0.42%.  The old 1 ms .. 100 ms back-off made a lone ping after a
 * quiet second wait for the 100 ms tick (51 ms average at 1 s intervals).
 */
#define PACKET_WAIT_DELAY_MIN   2000
#define PACKET_WAIT_DELAY_MAX   10000
#define PACKET_WAIT_DELAY_IDLE  20000
#define PACKET_QUIET_US         1000000

/* The poller: lowest priority, a small stack, how long it keeps watching
 * after the last traffic, and how long a queued write may wait for more
 * writes to join it in one glom (long enough for a burst of the stack's
 * writes, short enough that a lone ACK does not wait for a tick). */
#define POLL_STACKSIZE          (8192 / sizeof(ULONG))
#define POLL_PRIORITY           -128
#define POLL_GRACE_US           10000
#define POLL_WRITE_US           200

#define PACKET_INITIAL_FETCH_SIZE   16

/* Reserve this many SDPCM TX credits for the control path.  The firmware's
 * credit window (s_MaxTXSeq - s_TXSeq) is shared by data AND control frames.
 * If the data path drains it to zero, the host cannot send a control frame and
 * host/card go out of sync -> the firmware stops granting credits -> TX wedges
 * (seen under the higher upload rate of the MNI front-end; SANA rarely hit it).
 * brcmfmac reserves 2 (TXCTL_CREDITS); it must not exceed the firmware's credit
 * update threshold (2) or both sides deadlock waiting for each other. */
#define TXCTL_CREDITS   2

void PacketDump(struct SDIO *sdio, APTR data, char *src);

struct TagItem * FindNetwork(struct WiFiUnit *unit, struct BSSInfo *info)
{
    struct WiFiBase *WiFiBase = unit->wu_Base;
    struct SDIO *sdio = WiFiBase->w_SDIO;
    struct Library *UtilityBase = WiFiBase->w_UtilityBase;
    struct IOSana2Req *io = unit->wu_ScanRequest;
    struct TagItem *found = NULL;
    struct TagItem **list = (struct TagItem **)io->ios2_StatData;
    
    if (list != NULL)
    {
        for (ULONG i=0; i < io->ios2_DataLength; i++)
        {
            struct TagItem *tags = list[i];
            UBYTE *bssid;
            UBYTE *ssid;
            /*
                Two networks are considered the same if:
                - SSID is same
                - BSSID is same
                - Channel and band are the same
            */

            /* Check SSID */
            ssid = (UBYTE*)GetTagData(S2INFO_SSID, 0, tags);
            
            /* Must not be null! */
            if (ssid == NULL)
                continue;

            /* SSID length must match */
            if (_strlen(ssid) != info->bssi_SSIDLength)
                continue;

            /* SSID must match */
            if (_strncmp(ssid, info->bssi_SSID, info->bssi_SSIDLength) != 0)
                continue;

            /* Check BSSID */
            bssid = (UBYTE*)GetTagData(S2INFO_BSSID, 0, tags);

            /* Must not be null */
            if (bssid == NULL)
                continue;
            
            /* Must be the same */
            if (bssid[0] != info->bssi_ID[0] ||
                bssid[1] != info->bssi_ID[1] ||
                bssid[2] != info->bssi_ID[2] ||
                bssid[3] != info->bssi_ID[3] ||
                bssid[4] != info->bssi_ID[4] ||
                bssid[5] != info->bssi_ID[5])
                continue;
            
            /* Finally, check channel */
            struct ChannelInfo ci;
            ci.ci_CHSpec = LE16(info->bssi_ChanSpec);
            DecodeChanSpec(&ci, sdio->s_Chip->c_D11Type);

            ULONG band = GetTagData(S2INFO_Band, -1, tags);
            if ((ci.ci_Band == BRCMU_CHAN_BAND_2G && band != S2BAND_B) ||
                (ci.ci_Band != BRCMU_CHAN_BAND_2G && band != S2BAND_A))
                continue;

            ULONG channel = GetTagData(S2INFO_Channel, 0, tags);
            if (channel != ci.ci_CHNum)
                continue;

            found = tags;
            break;
        }
    }

    return found;
}

/* 1.11 - who may answer a scan request.
 * wu_ScanRequest is the scan in flight.  It used to be replied from four places
 * with nothing that kept two of them apart (the end of the scan in ProcessEvent
 * tested the field, replied and only then cleared it).  Now there is one way to
 * get hold of the request: ScanTake() hands it out and clears the field in one
 * step, so whoever gets a non-NULL result owns the request and replies it, and
 * nobody else can.
 * The receiver task (ProcessEvent -> UpdateNetwork/FindNetwork, and the scan
 * watchdog in the receiver loop) works on the request and on the client's pool
 * behind it through local variables.  S2_OFFLINE and CMD_FLUSH run in the
 * caller's task or in the unit task, both of which can preempt the receiver;
 * the Miami build's wm_scan runs in the scanning tool's task.
 * So everybody who works on the scan in flight holds wu_ScanSem while doing it
 * and reads wu_ScanRequest afresh after getting the semaphore: the receiver
 * around the whole ESCAN_RESULT event and around the watchdog, the others
 * around their ScanTake().  A semaphore and not Forbid(), because UpdateNetwork
 * allocates from the client's pool, and exec.doc says of AllocPooled and
 * FreePooled (3.1, 3.9 and 3.2 alike): "Forbid() protection *will not work* in
 * the future ... AllocPooled() may well break a Forbid() and as such can only
 * be protected by a semaphore."
 * Lock order: wu_Lock (the unit's command lock, held by S2_OFFLINE/CMD_FLUSH)
 * before wu_ScanSem.  The receiver never takes wu_Lock and never waits for a
 * firmware command while it holds wu_ScanSem; the others hold wu_ScanSem only
 * for the ScanTake() itself.  Call ScanTake() with wu_ScanSem held. */
struct IOSana2Req *ScanTake(struct WiFiUnit *unit)
{
    struct IOSana2Req *io;

    io = unit->wu_ScanRequest;
    unit->wu_ScanRequest = NULL;
    return io;
}

/* The clock of the scan watchdog and of the drain time: timer.device's E-clock
 * (ReadEClock), low longword, plus its ticks per second in *freq.  Not the
 * system time, because that can be set while a scan hangs (SetSysTime; NetFinish
 * runs sntp at every network start) - a step back would hold the watchdog off
 * for as long as the step.  The low longword wraps after 2^32 / *freq seconds.
 * Returns 0 with *freq 0 while the receiver has not published the timer yet
 * (it does so before its loop starts and never takes it back, and scans are
 * started from that loop only - so a scan always gets a real reading). */
ULONG ScanClock(struct WiFiBase *base, ULONG *freq)
{
    struct TimerBase *TimerBase = base->w_TimerBase;
    struct EClockVal ev;

    if (TimerBase == NULL)
    {
        *freq = 0;
        return 0;
    }
    *freq = ReadEClock(&ev);
    return ev.ev_lo;
}

/* Whole seconds from the clock reading THEN to the reading NOW.  The difference
 * is taken as a SIGNED number: THEN can be later than NOW - a drain armed by
 * another task, or by the watchdog a few lines further up in the same pass,
 * after this pass read the clock - and that must count as "no time passed".
 * (The first 1.11 source took it unsigned: such a drain was nearly 2^32 ticks
 * old at once and ended in the pass that armed it.)  Right as long as the two
 * readings are less than 2^31 ticks apart, wrap of the counter included; the
 * intervals measured here are 12 s and the clock is read at least every 8th
 * pass of the receiver loop while one of them runs. */
ULONG ScanElapsedSecs(ULONG now, ULONG then, ULONG freq)
{
    LONG d = (LONG)(now - then);

    if (d <= 0 || freq == 0)
        return 0;
    return (ULONG)d / freq;
}

/* A scan was given up (watchdog, S2_OFFLINE, CMD_FLUSH) but the firmware was not
 * told to stop it - it may still send results and its final event.  The next
 * scan would take those for its own, so the receiver loop starts none until
 * that final event has come or WIFI_SCAN_DRAIN_SECS have passed. */
void ScanDrainArm(struct WiFiUnit *unit)
{
    ULONG freq;
    ULONG e = ScanClock(unit->wu_Base, &freq);

    if (freq == 0)              /* no clock, no deadline: do not block scans for ever */
        return;
    unit->wu_ScanDrainE = e;
    unit->wu_ScanDraining = 1;
}

void UpdateNetwork(struct WiFiUnit *unit, struct BSSInfo *info)
{
    struct WiFiBase *WiFiBase = unit->wu_Base;
    struct SDIO *sdio = WiFiBase->w_SDIO;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct IOSana2Req *io = unit->wu_ScanRequest;
    struct TagItem *net;

    /* Ignore event if no scan request is active */
    if (io == NULL)
    {
        return;
    }

    /* Ignore network duplicates, later maybe update them */
    if ((net = FindNetwork(unit, info)))
    {
        return;
    }

    /* Ignore networks with empty ssid */
    if (info->bssi_SSIDLength == 0)
        return;

    APTR memPool = io->ios2_Data;
    struct TagItem **networks = NULL;
    struct TagItem *tags;

    /* Increase tag list counter */
    io->ios2_DataLength++;

    /* Get memory for tag list's list */
    networks = AllocVecPooled(memPool, 4 * io->ios2_DataLength);
    if (networks == NULL)
    {
        io->ios2_WireError = S2WERR_BUFF_ERROR;
        io->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        unit->wu_ScanRequest = NULL;
        ScanDrainArm(unit);     /* 1.11: the firmware goes on scanning */
        ReplyMsg((struct Message *)io);
        return;
    }

    /* 
        If StatData is not null, copy it now and free. After copy networks[1..] will contain
        previous data, current network can be stored at networks[0]
    */
    if (io->ios2_StatData != NULL)
    {
        struct TagItem **src = io->ios2_StatData;
        for (ULONG i=0; i < io->ios2_DataLength - 1; i++)
        {
            networks[i+1] = src[i];
        }
        /* Get rid of old taglist */
        FreeVecPooled(memPool, src);
    }

    io->ios2_StatData = networks;
    
    /* Get memory for TagList, maximal number is number of S2INFO_TAGS plus one */
    tags = AllocPooled(memPool, sizeof(struct TagItem) * 16);
    
    if (tags == NULL)
    {
        io->ios2_WireError = S2WERR_BUFF_ERROR;
        io->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        unit->wu_ScanRequest = NULL;
        ScanDrainArm(unit);     /* 1.11: the firmware goes on scanning */
        ReplyMsg((struct Message *)io);
        return;
    }

    /* Ignore all tags for now */
    for (int i=0; i < 15; i++) tags[i].ti_Tag = TAG_IGNORE;
    
    /* Finish with DONE tag*/
    tags[15].ti_Tag = TAG_DONE;
    tags[15].ti_Data = 0;

    /* Put the taglist in place */
    networks[0] = tags;

    /* All is prepared to fill the necessary info */
    tags->ti_Tag = S2INFO_SSID;
    tags->ti_Data = (ULONG)AllocPooledClear(memPool, info->bssi_SSIDLength + 1);
    if (tags->ti_Data == 0)
    {
        io->ios2_WireError = S2WERR_BUFF_ERROR;
        io->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        unit->wu_ScanRequest = NULL;
        ScanDrainArm(unit);     /* 1.11: the firmware goes on scanning */
        ReplyMsg((struct Message *)io);
        return;
    }
    CopyMem(info->bssi_SSID, (APTR)tags->ti_Data, info->bssi_SSIDLength);
    tags++;

    tags->ti_Tag = S2INFO_BSSID;
    tags->ti_Data = (ULONG)AllocPooled(memPool, 6);
    if (tags->ti_Data == 0)
    {
        io->ios2_WireError = S2WERR_BUFF_ERROR;
        io->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
        unit->wu_ScanRequest = NULL;
        ScanDrainArm(unit);     /* 1.11: the firmware goes on scanning */
        ReplyMsg((struct Message *)io);
        return;
    }
    CopyMem(info->bssi_ID, (APTR)tags->ti_Data, 6);
    tags++;

    tags->ti_Tag = S2INFO_BeaconInterval;
    tags->ti_Data = LE16(info->bssi_BeaconPeriod);
    tags++;

    tags->ti_Tag = S2INFO_Signal;
    tags->ti_Data = (WORD)LE16(info->bssi_RSSI);
    tags++;

    if (info->bssi_PHYNoise != 0)
    {
        tags->ti_Tag = S2INFO_Noise;
        tags->ti_Data = (BYTE)info->bssi_PHYNoise;
        tags++;
    }

    if (info->bssi_IELength)
    {
        UWORD length = LE32(info->bssi_IELength);
        UWORD *data = AllocPooled(memPool, length + 2);
        if (data == NULL)
        {
            io->ios2_WireError = S2WERR_BUFF_ERROR;
            io->ios2_Req.io_Error = S2ERR_NO_RESOURCES;
            unit->wu_ScanRequest = NULL;
            ScanDrainArm(unit);     /* 1.11: the firmware goes on scanning */
            ReplyMsg((struct Message *)io);
            return;
        }

        *data = length;
        CopyMem(&((UBYTE*)info)[LE16(info->bssi_IEOffset)], data + 1, length);
        
        tags->ti_Tag = S2INFO_InfoElements;
        tags->ti_Data = (ULONG)data;
        tags++;
    }

    tags->ti_Tag = S2INFO_Capabilities;
    tags->ti_Data = LE16(info->bssi_Capability);
    tags++;

    struct ChannelInfo ci;
    ci.ci_CHSpec = LE16(info->bssi_ChanSpec);
    DecodeChanSpec(&ci, sdio->s_Chip->c_D11Type);

    tags->ti_Tag = S2INFO_Channel;
    tags->ti_Data = ci.ci_CHNum;
    tags++;

    tags->ti_Tag = S2INFO_Band;
    tags->ti_Data = ci.ci_Band == BRCMU_CHAN_BAND_2G ? S2BAND_B : S2BAND_A;
    tags++;

    /* Terminate the per-network taglist so clients can walk it with
     * GetTagData/NextTagItem (the 16 TagItems are AllocPooled, uncleared). */
    tags->ti_Tag = TAG_DONE;
    tags->ti_Data = 0;
}

/* Some APs kick a client whose 4-way handshake stalls with reason 2
 * ("previous session expired") instead of the standard reason 15 -- which is
 * also what a stale AP-side session looks like.  The discriminator is the
 * firmware supplicant: a WPA join that was kicked BEFORE "password accepted"
 * (w_SupKeyed) is suspect, and a RETRY kicked the same way almost certainly
 * means the password is wrong (a stale session resolves on the first retry).
 * These helpers word the connection log accordingly. */
static int wpa_unkeyed(struct WiFiBase *base)
{
    return base->w_NetworkConfig.nc_KeyMgmt == NC_KEYMGMT_WPA_PSK &&
           !base->w_SupKeyed;
}

/* Own log line (a suffix on the reason line overflows CONNLOG_LINELEN). */
static void unkeyed_hint(struct WiFiBase *base)
{
    if (wpa_unkeyed(base))
    {
        if (base->w_RejoinAttempts > 0)
            CLOG(base, "The reconnect attempt was dropped the same way - "
                       "the Wi-Fi password is probably wrong.");
        else
            CLOG(base, "The password check had not completed when the "
                       "connection dropped.");
    }
}

static void ScheduleRejoin(struct WiFiBase *base, ULONG secs)
{
    /* Stamp the not-before time right here at the event (the receiver
     * loop published w_TimerBase before any event can arrive), so the
     * pause runs from the drop/failure itself. */
    struct TimerBase *TimerBase = base->w_TimerBase;
    base->w_RejoinDelay = secs;
    if (TimerBase)
    {
        GetSysTime(&base->w_RejoinTime);
        base->w_RejoinTime.tv_secs += secs;
        base->w_RejoinTimeValid = 1;
    }
    else
        base->w_RejoinTimeValid = 0;   /* poll stamps on its first pass */
    base->w_RejoinPending = 1;
}

/* The password is known good: it completed the 4-way handshake since
 * Connect(), or the network has none.  Only then may drops be retried
 * without limit -- an unproven password that keeps getting kicked is most
 * likely wrong (some APs kick with reason 2, not 15). */
static int password_proven(struct WiFiBase *base)
{
    return base->w_NetworkConfig.nc_KeyMgmt != NC_KEYMGMT_WPA_PSK ||
           base->w_SupKeyed;
}

/* S2EVENT_CONNECT means "the link carries traffic now".  The firmware
 * reports the pieces separately and in varying order: E_LINK up
 * (association), PSK_SUP KEYED (the 4-way handshake installed the keys,
 * WPA only) and E_SET_SSID status 0 (the join we asked for is complete,
 * on the A1200 1-2 s after KEYED).  Measured with lwip-amiga's DHCP started
 * on CONNECT: a DISCOVER sent at E_LINK up or at KEYED never reached the
 * LAN, the retry 2 s later (after E_SET_SSID) did.  So CONNECT is reported
 * once, when the last of the three has arrived. */
static void ReportConnectIfReady(struct WiFiBase *base, struct WiFiUnit *unit)
{
    if (base->w_ConnectReported || !(unit->wu_Flags & IFF_CONNECTED) ||
        !base->w_JoinDone)
        return;
    if (base->w_NetworkConfig.nc_KeyMgmt == NC_KEYMGMT_WPA_PSK && !base->w_SupKeyed)
        return;
    base->w_ConnectReported = 1;
    ReportEvents(unit, S2EVENT_CONNECT);
}

/* Persistent phase: schedule the next join after a growing pause, for as
 * long as the interface is wanted online.  Returns 1 while recovery is
 * scheduled (callers then keep the drop from the stack), 0 when not. */
static int RejoinBackoffAs(struct WiFiBase *base, CONST_STRPTR what);

static int RejoinBackoff(struct WiFiBase *base)
{
    return RejoinBackoffAs(base, (CONST_STRPTR)"reconnect");
}

/* 1.12: one of our joins failed (E_SET_SSID status != 0): the first join
 * after Connect() as well as a retry.  Up to 1.11 a failed FIRST join was
 * never retried, and nothing restarted it later (S2_ONLINE does not join):
 * measured 06.12.2026 on an A600 with a PiStorm (Emu68), OS 3.9, after five
 * quick network restarts: three E_AUTH failures, E_SET_SSID status 1, no
 * further attempt, no network until the driver was reloaded.  It now goes
 * into the growing pause like a reconnect.  A wrong WPA2 password still
 * stops at once (reason 15 / supplicant timeout set w_RejoinBlocked; the
 * 802.11 authentication of WPA2-PSK is Open System and carries no key).
 * SAE (WPA3) is different: its authentication exchange IS the password
 * check, so an SAE join refused at the authentication counts against
 * WIFI_REJOIN_MAX.  NOT measured: how the firmware reports a failed SAE
 * exchange (SAE is not wired up in this driver, wifipi.h NC_KEYMGMT_SAE). */
static void FirstJoinEnd(struct WiFiBase *base)
{
    base->w_FirstJoinOut = 0;
    base->w_FirstJoinTimeValid = 0;
}

static int RetryFailedJoin(struct WiFiBase *base, CONST_STRPTR what)
{
    if (base->w_NetworkConfig.nc_KeyMgmt == NC_KEYMGMT_SAE && base->w_AuthRejected &&
        base->w_RejoinIntent && base->w_RejoinValid && !base->w_RejoinBlocked)
    {
        base->w_AuthRejected = 0;
        if (base->w_AuthFails < 255)
            base->w_AuthFails++;
        if (base->w_AuthFails >= WIFI_REJOIN_MAX)
        {
            base->w_RejoinBlocked = 1;
            CLOG(base, "Giving up after %ld refused attempts - the WPA3 password "
                       "may be wrong.", (ULONG)WIFI_REJOIN_MAX);
            return 0;
        }
    }
    return RejoinBackoffAs(base, what);
}

static int RejoinBackoffAs(struct WiFiBase *base, CONST_STRPTR what)
{
    ULONG secs;

    if (!base->w_RejoinIntent || !base->w_RejoinValid || base->w_RejoinBlocked)
        return 0;
    if (base->w_RejoinPending)
        return 1;
    /* 1.12 (wording): no link since Connect() = still the first connection.
     * The A600 test of 06.12.2026 logged "Still trying to reconnect (2)"
     * for a first connection that had never come up. */
    if (!base->w_LinkSeen)
        what = (CONST_STRPTR)"connect";

    if (base->w_RejoinMisses < 255)
        base->w_RejoinMisses++;
    secs = base->w_RejoinMisses == 1 ? WIFI_REJOIN_PAUSE1_SECS :
           base->w_RejoinMisses == 2 ? WIFI_REJOIN_PAUSE2_SECS :
                                       WIFI_REJOIN_PAUSE_SECS;
    ScheduleRejoin(base, secs);
    base->w_RejoinFast = 0;

    /* First few, then about once a minute, so the log ring keeps history. */
    if (base->w_RejoinMisses <= 3 || base->w_RejoinMisses % 6 == 0)
        CLOG(base, "Still trying to %s (%ld) - next attempt in %ld s.",
             (ULONG)what, (ULONG)base->w_RejoinMisses, secs);
    return 1;
}

/* Arm the deferred auto-rejoin (fired by the receiver loop) unless no join
 * is wanted/saved, the drop was a wrong-password kick, or the fast retry
 * budget is spent on a password that never worked (a proven one moves on
 * to the persistent RejoinBackoff phase instead).  Called straight from the AP-initiated kick events
 * (deauth/disassoc): waiting for E_LINK down is too slow -- the firmware can
 * delay it ~4 s, by which time Miami's DHCP has already given up and taken
 * the interface offline.  Returns 1 while recovery is armed or already
 * pending -- callers then suppress their error/disconnect report to the
 * stack, because Miami reacts to those by abandoning the interface, which
 * would defeat the repair.  Returns 0 when no retry will happen. */
static int ArmRejoin(struct WiFiBase *base)
{
    if (!base->w_RejoinIntent || !base->w_RejoinValid || base->w_RejoinBlocked)
        return 0;

    if (base->w_RejoinPending)
        return 1;

    /* Fast retries are counted at their fire (1.12: w_RejoinFast marks them;
     * up to 1.11 the fire counted only while w_RejoinMisses was 0, so they
     * were allowed only before the pause phase).  A failed first join now
     * enters the pause phase; the join that then associates still gets its
     * counted fast retries after a kick before the handshake. */
    if (base->w_RejoinAttempts < WIFI_REJOIN_MAX)
    {
        ScheduleRejoin(base, WIFI_REJOIN_DELAY_SECS);
        base->w_RejoinFast = 1;
        return 1;
    }
    /* Fast retries spent, but the password has worked: keep trying slower. */
    if (password_proven(base))
        return RejoinBackoff(base);

    if (base->w_RejoinAttempts <= WIFI_REJOIN_MAX)
    {
        base->w_RejoinAttempts = WIFI_REJOIN_MAX + 1;   /* log the give-up only once */
        if (wpa_unkeyed(base))
            CLOG(base, "Giving up after %ld attempts - the Wi-Fi password "
                       "is probably wrong.", (ULONG)WIFI_REJOIN_MAX);
        else
            CLOG(base, "Not reconnecting automatically (%ld attempts "
                       "failed).", (ULONG)WIFI_REJOIN_MAX);
    }
    /* NOTE (review 06.12.2026, kept as in 1.10 on purpose): this "give-up"
     * does not stick.  The retry still in flight is later written off by its
     * E_SET_SSID failure or the 20 s watchdog, and RejoinBackoff goes on
     * joining every 10 s.  That keeps a network that refuses us for a while
     * (right after quick restarts) reachable without a user action; a wrong
     * password that the firmware names (reason 15, supplicant timeout) still
     * stops at once (w_RejoinBlocked). */
    return 0;
}

void ProcessEvent(struct SDIO *sdio, struct PacketEvent *pe)
{
    struct WiFiBase *base = sdio->s_WiFiBase;
    struct WiFiUnit *unit = base->w_Unit;
    struct ExecBase *SysBase = base->w_SysBase;

    // pe is in network (BigEndian) order!
    // BUT! pe data is native (LittleEndian) order!
    switch (pe->e_EventType)
    {
        case BRCMF_E_ESCAN_RESULT:
        {
            struct EScanResult *escan = (APTR)((ULONG)pe + sizeof(struct PacketEvent));
            struct IOSana2Req *done = NULL;
            ULONG serial = unit->wu_ScanSerial;
            ULONG status = pe->e_Status;
            ULONG syncid = LE16(escan->esr_SyncID);
            int drainEnd = 0;
            /* Only PARTIAL (8) carries results and keeps the scan going, as in
               brcmfmac's escan handler: the end is the status, not the first
               event that happens to have no BSS -- ending there lost the
               5 GHz results that came after it (Tinic Uro, commit 87c34de). */
            int final = (pe->e_Status != 8);
#ifdef WIFI_INJECT_SCANDROP
            int injected = 0;
#endif
            //D(bug("[WiFi] EScan result. Length %ld, BSS count %ld\n", LE32(escan->esr_Length), LE16(escan->esr_BSSCount)));

            /* 1.11: everything that touches the scan request or the client's
               pool happens with wu_ScanSem held (see ScanTake).  The reply and
               the log lines come after the release. */
            ObtainSemaphore(&unit->wu_ScanSem);
#ifdef WIFI_SCAN_SEMSTRESS
            extern void delay_us(ULONG us, struct WiFiBase *WiFiBase);
            /* TEST build only (build.py --sem-stress): hold the semaphore 20 ms
               longer (busy wait, no Wait), so that a CMD_FLUSH sent into a
               running scan meets it held often enough to be seen. */
            delay_us(20000, base);
#endif
#ifdef WIFI_INJECT_SCANDROP
            /* TEST build only (build.py --inject-scandrop): the final event of
               every 3rd scan is treated as if it had never come, so that the
               scan watchdog has to answer that scan. */
            if (final && unit->wu_ScanRequest != NULL)
            {
                static ULONG injCount;
                if (++injCount % 3 == 0)
                {
                    final = 0;
                    injected = 1;
                }
            }
#endif
            for (int i=0; i < LE16(escan->esr_BSSCount); i++)
            {
                UpdateNetwork(unit, &escan->esr_BSSInfo[i]);
            }

            if (final)
            {
                // Scan complete
                done = ScanTake(unit);
                if (done == NULL && unit->wu_ScanDraining)
                {
                    /* the end of a scan that was given up earlier */
                    unit->wu_ScanDraining = 0;
                    drainEnd = 1;
                }
            }
            ReleaseSemaphore(&unit->wu_ScanSem);

            if (done)
                ReplyMsg((struct Message *)done);

#ifdef WIFI_INJECT_SCANDROP
            if (injected)
                CLOG(base, "TEST: final event of scan %ld dropped (status %ld)", serial, status);
#endif
            if (final)
            {
                /* once per load: does the firmware echo the sync id (0x1234)? */
                static UBYTE syncLogged;
                if (done && !syncLogged)
                {
                    syncLogged = 1;
                    CLOG(base, "Scan %ld ended, status %ld, sync id 0x%lx (sent 0x1234).",
                         serial, status, syncid);
                }
                else if (drainEnd)
                    CLOG(base, "The scan given up earlier has ended (status %ld, sync id 0x%lx).",
                         status, syncid);
                else if (status != 0)
                    CLOG(base, "Scan %ld ended with status %ld.", serial, status);
            }
            break;
        }

        case BRCMF_E_ASSOC:
            if (pe->e_Status == 0)
                CLOG(base, "Joined the access point.");
            else
            {
                CLOG(base, "FAILED: the access point refused to let us join (%s).",
                     (ULONG)reason_str(pe->e_Reason));
                /* retry or (1.12) first join: SET_SSID/watchdog follow */
                if (!base->w_RejoinInFlight && !base->w_FirstJoinOut)
                    ReportEvents(unit, S2EVENT_ERROR);
            }
            D(bug("[WiFi] E_ASSOC\n"));
            if (unit->wu_AssocIE) FreeVecPooled(base->w_MemPool, unit->wu_AssocIE);
            unit->wu_AssocIE = NULL;
            unit->wu_AssocIELength = pe->e_DataLen;
            if (unit->wu_AssocIELength)
            {
                unit->wu_AssocIE = AllocVecPooled(base->w_MemPool, pe->e_DataLen);
                if (unit->wu_AssocIE != NULL)
                {
                    CopyMem(((UBYTE*)pe) + sizeof(struct PacketEvent), unit->wu_AssocIE, pe->e_DataLen);
                }
            }
            CopyMem(&pe->e_Address, unit->wu_JoinParams.ej_Assoc.ap_BSSID, 6);
            break;
        
        case BRCMF_E_AUTH:
            if (pe->e_Status == 0)
                CLOG(base, "Access point accepted us (authenticated).");
            else
            {
                /* 1.12: status and reason as numbers too - up to 1.11 a
                 * timeout read like a refusal ("rejected ... no reason"). */
                /* Longest: 20 + 2 + 1 + 11 + 9 + 2 + 2 + 45 + 2 = 94 < 100. */
                CLOG(base, "FAILED: auth status %ld %s, reason %ld (%s).",
                     (ULONG)pe->e_Status, (ULONG)event_status_name(pe->e_Status),
                     (ULONG)pe->e_Reason, (ULONG)reason_str(pe->e_Reason));
                if (pe->e_Status == 1)          /* FAIL: refused, not a timeout */
                    base->w_AuthRejected = 1;
                /* Our join (first or retry) still awaits its E_SET_SSID result
                 * or the watchdog: that decides retry or ERROR (1.12: the first
                 * join too - Miami gives up an interface on ERROR). */
                if (!base->w_RejoinInFlight && !base->w_FirstJoinOut)
                    ReportEvents(unit, S2EVENT_ERROR);
            }
            D(bug("[WiFi] E_AUTH "));
            if (pe->e_Status == 0) {
                D(bug("OK\n"));
            }
            else
            {
                D(bug("Failed with reason %08lx\n", pe->e_Reason));
            }
            break;

        case BRCMF_E_SET_SSID:
#ifdef WIFI_INJECT_NOSETSSID
            /* TEST only (1.12, build.py --inject-nosetssid): the result of the
             * first join is thrown away while it is outstanding, so the first
             * join's watchdog has to write it off. */
            if (base->w_FirstJoinOut)
            {
                CLOG(base, "TEST: join result (status %ld) dropped.", (ULONG)pe->e_Status);
                break;
            }
#endif
            /* Result of our join request.  Success means auth/assoc follow;
             * NO_NETWORKS (3) is the clean "AP off / out of range" signal. */
            if (pe->e_Status == 0)
            {
                /* 1.12: w_FirstJoinOut stays set until E_LINK up - the result
                 * can come before the link (ReportConnectIfReady's note), and
                 * a restart in that gap must not send a second join. */
                CLOG(base, "Network found - connecting...");
                base->w_JoinDone = 1;
                ReportConnectIfReady(base, unit);
            }
            else if (base->w_RejoinInFlight)
            {
                /* Our retry found no network (AP rebooting / switched off)
                 * or could not start: not a password problem, keep trying. */
                int notBlocked = !base->w_RejoinBlocked;
                base->w_RejoinInFlight = 0;
                FirstJoinEnd(base);
                /* 1.12: no ERROR when the network was stopped or a wrong
                 * password had already been reported.  The intent is read
                 * after RetryFailedJoin: S2_OFFLINE (unit task, higher
                 * priority) may have run during the log line. */
                if (!RetryFailedJoin(base, (CONST_STRPTR)"reconnect") &&
                    base->w_RejoinIntent && notBlocked)
                    ReportEvents(unit, S2EVENT_ERROR);
            }
            else
            {
                int first = base->w_FirstJoinOut;
                int notBlocked = !base->w_RejoinBlocked;
                FirstJoinEnd(base);
#ifdef WIFI_NO_FIRSTRETRY
                first = 0;      /* TEST only: the 1.11 behaviour (no retry) */
#endif
                if (pe->e_Status == 3)
                    CLOG(base, "FAILED: network not found - it may be turned off, "
                               "out of range, or the name is misspelled.");
                else
                    CLOG(base, "FAILED to start the connection: %s.",
                         (ULONG)setssid_status_str(pe->e_Status));
                /* 1.12: the first join is retried too (also "not found": an
                 * access point that is off at boot, or a misspelled name -
                 * then one join scan every 10 s until the network is stopped,
                 * as a reconnect does).  No ERROR when the network was stopped
                 * meanwhile (S2_OFFLINE cleared the intent).  A result with no
                 * join of ours outstanding keeps the 1.11 behaviour. */
                if (!first)
                {
                    /* not ours (no join of ours outstanding): 1.11 reported
                     * ERROR; 1.12 not while a retry is due, nor after a stop
                     * or a wrong-password stop.  !w_RejoinValid = a join made by someone
                     * else (S2_SETOPTIONS): ERROR as before. */
                    if (!base->w_RejoinPending &&
                        (!base->w_RejoinValid || (base->w_RejoinIntent && notBlocked)))
                        ReportEvents(unit, S2EVENT_ERROR);
                }
                else if (!RetryFailedJoin(base, (CONST_STRPTR)"connect") &&
                         base->w_RejoinIntent && notBlocked)
                    ReportEvents(unit, S2EVENT_ERROR);
            }
            break;

        case BRCMF_E_PSK_SUP:
            /* Firmware internal-supplicant 4-way handshake progress/result. */
            CLOG(base, "Checking Wi-Fi password: %s.",
                 (ULONG)sup_status_str(pe->e_Status));
            if (pe->e_Status == 6)      /* WLC_SUP_KEYED: association good */
            {
                base->w_RejoinBlocked = 0;
                base->w_RejoinAttempts = 0;
                base->w_RejoinInFlight = 0;
                base->w_RejoinMisses = 0;
                base->w_SupKeyed = 1;
                ReportConnectIfReady(base, unit);
            }
            if (pe->e_Status == 7)      /* WLC_SUP_TIMEOUT */
            {
                base->w_RejoinBlocked = 1;      /* wrong password: no retry */
                ReportEvents(unit, S2EVENT_ERROR);
            }
            break;

        case BRCMF_E_DEAUTH:
        case BRCMF_E_DEAUTH_IND:
            if (pe->e_Reason == 15)
            {
                CLOG(base, "FAILED: wrong Wi-Fi password "
                           "(the access point rejected the key).");
                base->w_RejoinBlocked = 1;
            }
            else
            {
                CLOG(base, "The access point disconnected us: %s.",
                     (ULONG)reason_str(pe->e_Reason));
                unkeyed_hint(base);
                if (ArmRejoin(base))
                    break;              /* recovering: don't alarm the stack */
            }
            ReportEvents(unit, S2EVENT_ERROR);
            break;

        case BRCMF_E_DISASSOC:
        case BRCMF_E_DISASSOC_IND:
            if (pe->e_Reason == 15)
            {
                CLOG(base, "FAILED: wrong Wi-Fi password "
                           "(security handshake failed).");
                base->w_RejoinBlocked = 1;
                ReportEvents(unit, S2EVENT_ERROR);
            }
            else
            {
                CLOG(base, "The access point dropped the connection: %s.",
                     (ULONG)reason_str(pe->e_Reason));
                unkeyed_hint(base);
                ArmRejoin(base);
            }
            D(bug("[WiFi] E_DISASSOC\n"));
            {
                UBYTE *p = (APTR)pe;
                for (ULONG i=0; i < sizeof(struct PacketEvent) + pe->e_DataLen; i++)
                {
                    if (i % 16 == 0)
                    bug("[WiFI]  ");
                    bug(" %02lx", p[i]);
                    if (i % 16 == 15)
                        bug("\n");
                }
                if ((sizeof(struct PacketEvent) + pe->e_DataLen) % 16)
                    bug("\n");
            }
            break;
        
        case BRCMF_E_REASSOC:
            D(bug("[WiFi] E_REASSOC\n"));
            {
                UBYTE *p = (APTR)pe;
                for (ULONG i=0; i < sizeof(struct PacketEvent) + pe->e_DataLen; i++)
                {
                    if (i % 16 == 0)
                    bug("[WiFI]  ");
                    bug(" %02lx", p[i]);
                    if (i % 16 == 15)
                        bug("\n");
                }
                if ((sizeof(struct PacketEvent) + pe->e_DataLen) % 16)
                    bug("\n");
            }
            break;

        case BRCMF_E_LINK:
            if (pe->e_Reason)
            {
                CLOG(base, "Wi-Fi DISCONNECTED: %s.", (ULONG)reason_str(pe->e_Reason));
                D(bug("[WiFi] E_LINK down\n"));
                unit->wu_Flags &= ~IFF_CONNECTED;
                base->w_ConnectReported = 0;    /* the next link-up reports again */

                /* Auto-rejoin catch-all for drops that arrive without a
                 * deauth/disassoc (e.g. beacon loss).  The kick events above
                 * already armed it in the AP-initiated case; ArmRejoin is
                 * idempotent while a retry is pending.  While recovering,
                 * hold back the DISCONNECT report -- Miami answers it by
                 * taking the interface down for good. */
                if (!(pe->e_Reason != 15 && ArmRejoin(base)))
                    ReportEvents(unit, S2EVENT_DISCONNECT);
            }
            else
            {
                CLOG(base, "Wi-Fi CONNECTED.");
                D(bug("[WiFi] E_LINK up\n"));
                unit->wu_Flags |= IFF_CONNECTED;
                ReportConnectIfReady(base, unit);  /* CONNECT once the join is complete */

                /* Link restored: cancel any armed retry.  Open networks have
                 * no handshake to confirm, so link-up is already success and
                 * refills the retry budget (WPA waits for PSK_SUP KEYED). */
                base->w_RejoinPending = 0;
                base->w_RejoinTimeValid = 0;
                base->w_AuthFails = 0;          /* 1.12: associated = authenticated */
                base->w_LinkSeen = 1;           /* 1.12: later retries are reconnects */
                FirstJoinEnd(base);             /* 1.12: our join got the link */
                if (base->w_NetworkConfig.nc_KeyMgmt != NC_KEYMGMT_WPA_PSK)
                {
                    base->w_RejoinAttempts = 0;
                    base->w_RejoinInFlight = 0;
                    base->w_RejoinMisses = 0;
                }
            }
            break;

        default:
            D(bug("[WiFi] Unhandled event type %ld, status %08lx, reason %08lx\n", pe->e_EventType, pe->e_Status, pe->e_Reason));
            UBYTE *p = (APTR)pe;
            for (ULONG i=0; i < sizeof(struct PacketEvent) + pe->e_DataLen; i++)
            {
                if (i % 16 == 0)
                bug("[WiFI]  ");
                bug(" %02lx", p[i]);
                if (i % 16 == 15)
                    bug("\n");
            }
            if ((sizeof(struct PacketEvent) + pe->e_DataLen) % 16)
                bug("\n");
            break;
    }
}

#ifdef WIFI_TRACE
/* TX-path trace (build.py --trace), one line a second while writes wait:
 * s sent frames, p wake-ups with writes queued, nc of those with no data
 * credit, w credit window min-max, rx frames read, fc frames carrying a
 * non-zero SDPCM flow-control byte / last byte / changes, k wake-ups by
 * poller/tick/control, d tick (us), pollDead+pollAsleep, h last host
 * mailbox word / FC-change interrupts. */
extern ULONG wifi_trace_hmb_last, wifi_trace_fcint;
static ULONG tr_rx, tr_fcf, tr_fclast, tr_fcchg, tr_pend, tr_nocred, tr_sent;
static ULONG tr_wmin = 255, tr_wmax, tr_wpoll, tr_wtick, tr_wctrl, tr_t0;
/* IPv4 frames dropped because no CMD_READ was queued (counted by the driver
 * as "unknown type"), per second and in total; the first ones are logged. */
static ULONG tr_orph4, tr_orph4_total;
static ULONG tr_fchold;     /* wake-ups whose data was held by flow control */
#endif

ULONG ProcessPacket(struct SDIO *sdio, struct Packet *pkt)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    UBYTE *buffer = (UBYTE*)pkt;

    UWORD pktLen = LE16(pkt->p_Length);
    UWORD pktChk = LE16(pkt->c_ChkSum);

    /* Both null size - empty packet */
    if (pktLen == 0 && pktChk == 0) return 0;

    /* Length and checksum not matching - error */
    if (pktLen != (~pktChk & 0xffff)) return 0xffffffff;

    /* Update max sequence number at transfer */
    sdio->s_MaxTXSeq = pkt->c_MaxSeq;
#ifdef WIFI_FC_HOLD
    /* The firmware's per-frame flow-control byte (brcmfmac: bus->flowcontrol,
     * one bit per precedence).  While it is set the firmware has no room for
     * data and drops what it gets; data waits, control frames still go out. */
    sdio->s_TxFlowCtl = pkt->c_FlowControl;
#endif
#ifdef WIFI_TRACE
    tr_rx++;
    if (pkt->c_FlowControl)
        tr_fcf++;
    if (pkt->c_FlowControl != tr_fclast)
    {
        tr_fcchg++;
        tr_fclast = pkt->c_FlowControl;
    }
#endif

    switch(pkt->c_ChannelFlag)
    {
        case SDPCM_CONTROL_CHANNEL:
        { 
            // Control channel contains commands only. Get it.
            struct PacketCmd *cmd = (APTR)&buffer[pkt->c_DataOffset];

            /* 1.11: the "escan" that starts a scan is sent without a waiter
               (PacketSetVarAsync), so its answer matches nothing in the list
               below and was thrown away unseen.  Note that it came, and say so
               when the firmware refused the command - then no scan runs and
               only the watchdog answers the request. */
            {
                struct WiFiUnit *su = sdio->s_WiFiBase ? sdio->s_WiFiBase->w_Unit : NULL;
                if (su != NULL && su->wu_ScanRequest != NULL && !su->wu_ScanAnswered &&
                    cmd->c_ID == LE16(su->wu_ScanCmdID))
                {
                    su->wu_ScanAnswered = 1;
                    if (cmd->c_Flags & LE16(BCDC_DCMD_ERROR))
                        CLOG(sdio->s_WiFiBase, "Scan %ld: the firmware refused the scan command (status %ld).",
                             su->wu_ScanSerial, (LONG)LE32(cmd->c_Status));
                }
            }

            // Go through control wait list. If message is found with given ID, reply it
            // No need to lock the list, it is accessed only in this task
            struct PacketMessage *m;
            ForeachNode(sdio->s_CtrlWaitList, m)
            {
                struct PacketCmd *c = (APTR)m->pm_PacketData;

                // If the ID of waiting packet and received packet match, copy the received
                // Data back into the message and reply it
                if (c->c_ID == cmd->c_ID)
                {
#ifdef WIFI_INJECT_DROP
                    /* TEST build only (build.py --inject-drop, 31.10.2026): throw away
                     * the first answer to SET bus:rxglom of this load, as in the 30.10
                     * hang, so the 1.9 timeout + bring-up retry must recover from it. */
                    {
                        static UBYTE injDone;
                        const char *vn = (const char *)(c + 1);
                        const char *want = "bus:rxglom";
                        int k = 0;
                        if (!injDone && LE32(c->c_Command) == BRCMF_C_SET_VAR)
                        {
                            while (want[k] && vn[k] == want[k]) k++;
                            if (want[k] == 0 && vn[k] == 0)
                            {
                                injDone = 1;
                                CLOG(sdio->s_WiFiBase, "TEST: answer to bus:rxglom id %ld dropped",
                                     (ULONG)LE16(cmd->c_ID));
                                break;
                            }
                        }
                    }
#endif
                    // Message match. Remove it from wait list.
                    Remove(&m->pm_Message.mn_Node);

                    // Warn in case of length mismatch. Should not be the case though!
                    if (pktLen != LE16(pkt->p_Length))
                    {
                        //D(bug("[WiFi.RECV] Length mismatch %ld!=%ld\n", pktLen, LE16(pkt->p_Length)));
                    }

                    // Copy PacketCmd back to buffer
                    CopyMem(cmd, c, sizeof(struct PacketCmd));

                    // If get-type of packet and no error flag was set, copy data back
                    if (!(c->c_Flags & LE16(BCDC_DCMD_SET)))
                    {
                        if (!(c->c_Flags & LE16(BCDC_DCMD_ERROR)))
                        {
                            if (m->pm_RecvBuffer != NULL && m->pm_RecvSize != 0)
                            {
                                // RecvBuffer and RecvSize are given, there was no error and
                                // packet type is "Get"
                                // Copy data back now
                                CopyMem((UBYTE*)cmd + sizeof(struct PacketCmd), m->pm_RecvBuffer, m->pm_RecvSize);
                            }
                        }
                    }

                    // Reply back to sender
                    ReplyMsg(&m->pm_Message);
                    break;
                }
            }
            break;
        }

        case SDPCM_EVENT_CHANNEL:
        {
            struct PacketEvent *pe = (APTR)&buffer[pkt->c_DataOffset + 4];

            if ((ULONG)(pkt->p_Length - pkt->c_DataOffset) >= sizeof(struct PacketEvent))
            {
                if (pe->e_EthHeader.eh_Type == ETHERHDR_TYPE_LINK_CTL && 
                    pe->e_Header.beh_OUI[0] == 0x00 && 
                    pe->e_Header.beh_OUI[1] == 0x10 && 
                    pe->e_Header.beh_OUI[2] == 0x18)
                {
                    if (pe->e_Header.beh_UsrSubtype == BCMETHHDR_SUBTYPE_EVENT)
                    {
                        ProcessEvent(sdio, pe);
                    }
                }
            }
            break;
        }
        
        case SDPCM_DATA_CHANNEL:
        {
            /* c_DataOffset+4 must fit inside pktLen.  On a malformed or runt
             * glom sub-frame it can exceed pktLen, and because both are
             * unsigned the length subtraction underflows to ~4 GB.  Under the
             * MNI front-end that bogus length is announced straight to Miami,
             * whose mbuf layer then panics ("mtocl called with invalid
             * address").  Drop such a sub-frame instead of forwarding it. */
            ULONG dataStart = pkt->c_DataOffset + 4;

            if (pktLen > dataStart)
            {
                UBYTE *frame = (APTR)&buffer[dataStart];
                ULONG frameLength = pktLen - dataStart;

                /* the receiver's tick and poller run fast for frames addressed to us */
                if ((frame[0] & 0x01) == 0)
                    sdio->s_RxUnicast = 1;

                ProcessDataPacket(sdio, frame, frameLength);
            }

            break;
        }
    }

    return pktLen;
}

int SendGlomDataPacket(struct SDIO *sdio, struct IOSana2Req **ioList, UBYTE count);

/*
 * THE POLLER (after Tinic Uro's WiFiPi fork, commits 7f98752 / f97a098).
 * On Emu68 every interrupt costs an exception round trip, and a timer tick
 * sees a frame up to a tick late.  This task runs at the lowest priority --
 * it only gets the CPU when nothing else wants it -- and reads the card's
 * interrupt status in the SDIO host, one register read.  The moment the
 * line is up, or a queued write has waited POLL_WRITE_US with TX credit
 * free, it signals the receiver and waits; the receiver drains the card and
 * pokes it back.  After POLL_GRACE_US without traffic it sleeps until the
 * receiver sees traffic again.  The timer tick stays: it wakes everything
 * when the machine was idle.
 */
static inline ULONG PollClock(const struct WiFiBase *base)
{
    return WiFi_Now(base);                          /* BCM system timer CLO, 1 MHz (1.15: wifipi.h) */
}

/* Data TX credit as the receiver's TX block computes it: the firmware's
 * window above the control-path reserve (a wrapped window counts as none). */
static inline BOOL PollTxCredit(struct SDIO *sdio)
{
    UBYTE window = (UBYTE)(sdio->s_MaxTXSeq - sdio->s_TXSeq);
    if (window & 0x80)
        window = 0;
#ifdef WIFI_FC_HOLD
    if (sdio->s_TxFlowCtl)
        return FALSE;
#endif
    return window > TXCTL_CREDITS;
}

/* Entered by AddTask() with its argument pushed on the initial stack. */
static void PacketPoller(struct SDIO *sdio)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    BYTE sig = AllocSignal(-1);
    ULONG got;

    if (sig < 0)
    {
        /* under Forbid to the end: see the exit below */
        Forbid();
        sdio->s_PollTask = NULL;
        Signal(sdio->s_ReceiverTask, 1UL << sdio->s_PollSignal);
        return;
    }
    sdio->s_PollWake = 1UL << sig;

    for (;;)
    {
        sdio->s_PollAsleep = TRUE;
        got = Wait(SIGBREAKF_CTRL_C | sdio->s_PollWake);
        sdio->s_PollAsleep = FALSE;
        if (got & SIGBREAKF_CTRL_C)
            break;

        ULONG since = PollClock(sdio->s_WiFiBase);
        ULONG queued = 0;       /* when the first waiting write was seen, 0 = none */
        for (;;)
        {
            BOOL send = FALSE;

            if (!IsMsgPortEmpty(sdio->s_SenderPort) && PollTxCredit(sdio))
            {
                ULONG now = PollClock(sdio->s_WiFiBase);

                if (queued == 0)
                    queued = now ? now : 1;
                else if ((ULONG)(now - queued) >= POLL_WRITE_US)
                    send = TRUE;
            }
            else
                queued = 0;

            if (sdio_card_asserting(sdio) || send)
            {
                queued = 0;
                /* asleep BEFORE the Signal: the receiver outranks this task
                   and may run to its PokePoller before the next line here */
                sdio->s_PollAsleep = TRUE;
                Signal(sdio->s_ReceiverTask, 1UL << sdio->s_PollSignal);
                got = Wait(SIGBREAKF_CTRL_C | sdio->s_PollWake);
                sdio->s_PollAsleep = FALSE;
                if (got & SIGBREAKF_CTRL_C)
                    goto out;
                since = PollClock(sdio->s_WiFiBase);
                continue;
            }
            if ((ULONG)(PollClock(sdio->s_WiFiBase) - since) > POLL_GRACE_US)
                break;
        }
    }
out:
    FreeSignal(sig);
    /*
     * The receiver waits for this Signal, then finishes, and Expunge may
     * unload this code at once.  At priority -128 this task would only get
     * back to the rest of the function (and its return into exec, which
     * removes it) when the CPU is idle -- possibly after the segment is gone.
     * So the tail runs under Forbid: no other task runs until exec has
     * removed this one, which also ends the Forbid (RKRM Libraries: Forbid,
     * then reply, so the code "may be terminated and its code unloaded").
     */
    Forbid();
    sdio->s_PollWake = 0;
    sdio->s_PollTask = NULL;
    Signal(sdio->s_ReceiverTask, 1UL << sdio->s_PollSignal);
}

static void StartPoller(struct SDIO *sdio)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct Task *task = AllocMem(sizeof(struct Task), MEMF_PUBLIC | MEMF_CLEAR);
    struct MemList *ml = AllocMem(sizeof(struct MemList) + sizeof(struct MemEntry), MEMF_PUBLIC | MEMF_CLEAR);
    ULONG *stack = AllocMem(POLL_STACKSIZE * sizeof(ULONG), MEMF_PUBLIC | MEMF_CLEAR);
    static const char task_name[] = "WiFiPi Poller";

    if (task == NULL || ml == NULL || stack == NULL)
    {
        if (task) FreeMem(task, sizeof(struct Task));
        if (ml) FreeMem(ml, sizeof(struct MemList) + sizeof(struct MemEntry));
        if (stack) FreeMem(stack, POLL_STACKSIZE * sizeof(ULONG));
        return;
    }

    ml->ml_NumEntries = 2;
    ml->ml_ME[0].me_Un.meu_Addr = task;
    ml->ml_ME[0].me_Length = sizeof(struct Task);
    ml->ml_ME[1].me_Un.meu_Addr = &stack[0];
    ml->ml_ME[1].me_Length = POLL_STACKSIZE * sizeof(ULONG);

    task->tc_UserData = sdio;
    task->tc_SPLower = &stack[0];
    task->tc_SPUpper = &stack[POLL_STACKSIZE];
    stack = (ULONG *)task->tc_SPUpper;
    *--stack = (ULONG)sdio;
    task->tc_SPReg = stack;
    task->tc_Node.ln_Name = (char *)task_name;
    task->tc_Node.ln_Type = NT_TASK;
    task->tc_Node.ln_Pri = POLL_PRIORITY;
    _NewList((struct MinList *)&task->tc_MemEntry);
    AddHead(&task->tc_MemEntry, &ml->ml_Node);

    sdio->s_PollTask = task;
    AddTask(task, (APTR)PacketPoller, NULL);
}

/* Wake the poller if it sleeps: one Signal() per burst, not per frame */
static inline void PokePoller(struct SDIO *sdio)
{
    struct ExecBase *SysBase = sdio->s_SysBase;

    if (sdio->s_PollTask != NULL && sdio->s_PollAsleep && sdio->s_PollWake != 0)
        Signal(sdio->s_PollTask, sdio->s_PollWake);
}

void PacketReceiver(struct SDIO *sdio, struct Task *caller)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    ULONG waitDelay = PACKET_WAIT_DELAY_MAX;
    struct MsgPort *ctrl = CreateMsgPort();
    struct MsgPort *sender = CreateMsgPort();
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;

    struct MinList ctrlWaitList;
    ULONG waitDelayTimeout = PACKET_WAIT_DELAY_MAX / waitDelay;

    _NewList(&ctrlWaitList);

    /* Sender port is signal-free */
    FreeSignal(sender->mp_SigBit);
    sender->mp_Flags = PA_IGNORE;

    D(bug("[WiFi.RECV] Packet receiver task\n"));
    D(bug("[WiFi.RECV] SDIO=%08lx, Caller task=%08lx\n", (ULONG)sdio, (ULONG)caller));

    if (ctrl == NULL)
    {
        D(bug("[WiFi.RECV] Failed to create command port\n"));
        return;
    }

    // Create MessagePort and timer.device IORequest
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *tr = (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest));

    if (port == NULL || tr == NULL)
    {
        D(bug("[WiFi.RECV] Failed to create IO Request\n"));
        if (port != NULL) DeleteMsgPort(port);
        Signal(caller, SIGBREAKF_CTRL_C);
        return;
    }

    if (OpenDevice((CONST_STRPTR)"timer.device", UNIT_MICROHZ, &tr->tr_node, 0))
    {
        D(bug("[WiFi.RECV] Failed to open timer.device\n"));
        DeleteIORequest(&tr->tr_node);
        DeleteMsgPort(port);
        Signal(caller, SIGBREAKF_CTRL_C);
        return;
    }

    /* For GetSysTime in the auto-rejoin poll below; published in WiFiBase so
     * ArmRejoin (called from ProcessEvent, i.e. this very task) can stamp the
     * retry deadline at the kick event itself. */
    struct TimerBase *TimerBase = (struct TimerBase *)tr->tr_node.io_Device;
    WiFiBase->w_TimerBase = TimerBase;

    /* The idle tick's request: the VBLANK unit, same port.  One of the two
       is outstanding at any time; `cur' says which.  Without it the idle
       tick simply uses the MICROHZ request. */
    struct timerequest *trv = (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest));
    if (trv != NULL && OpenDevice((CONST_STRPTR)"timer.device", UNIT_VBLANK, &trv->tr_node, 0))
    {
        DeleteIORequest(&trv->tr_node);
        trv = NULL;
    }
    struct timerequest *cur = tr;

    // Set up receiver task pointer in SDIO
    sdio->s_ReceiverTask = FindTask(NULL);

    // Create message port used by receiver
    sdio->s_ReceiverPort = ctrl;
    sdio->s_SenderPort = sender;
    sdio->s_CtrlWaitList = &ctrlWaitList;

    /* The card-line poller.  The card's interrupt status is exposed (never
       routed to an ARM interrupt) and serviced on every wake-up below. */
    ULONG pollMask = 0;
    ULONG pollEmpty = 0;        // consecutive poller wake-ups that found no frame
    BOOL  pollDead = FALSE;     // a line that stays up with nothing behind it: poller retired
    sdio_card_int_expose(sdio);
    sdio->s_PollSignal = AllocSignal(-1);
    if (sdio->s_PollSignal >= 0)
    {
        StartPoller(sdio);
        if (sdio->s_PollTask != NULL)
            pollMask = 1UL << sdio->s_PollSignal;
        else
        {
            FreeSignal(sdio->s_PollSignal);
            sdio->s_PollSignal = -1;
        }
    }

    // Signal caller that we are done with setup
    Signal(caller, SIGBREAKF_CTRL_C);

    cur = tr;
    cur->tr_node.io_Command = TR_ADDREQUEST;
    cur->tr_time.tv_sec = waitDelay / 1000000;
    cur->tr_time.tv_micro = waitDelay % 1000000;
    SendIO(&cur->tr_node);

    /* when this station last sent or was sent to; the tick slows after PACKET_QUIET_US */
    ULONG lastTraffic = PollClock(WiFiBase);

    // Clear PACKET_INITIAL_FETCH_SIZE bytes of RX buffer
    UBYTE *buffer = sdio->s_RXBuffer;
    struct Packet *pkt = sdio->s_RXBuffer;

    for (int i=0; i < PACKET_INITIAL_FETCH_SIZE; i++) buffer[i] = 0;

    // Loop forever
    while(1)
    {
        UBYTE gotTransfer = 0;
        UBYTE sendTransfer = 0;
        sdio->s_RxUnicast = 0;

        ULONG sigSet = Wait(SIGBREAKF_CTRL_C |
                            (1 << port->mp_SigBit) |
                            (1 << ctrl->mp_SigBit) |
                            pollMask);
#ifdef WIFI_TRACE
        if (sigSet & pollMask) tr_wpoll++;
        if (sigSet & (1 << port->mp_SigBit)) tr_wtick++;
        if (sigSet & (1 << ctrl->mp_SigBit)) tr_wctrl++;
#endif

#ifdef WIFI_MNI
        /* Fire any deferred MNI TX completions (cbTxDone) from this task
         * context — never from inside MNI_13 (that crashes MiamiDx). */
        { extern void mni_tx_poll(struct SDIO *sdio); mni_tx_poll(sdio); }
        /* Fire a pending scan-while-online request (LVO -150) here too: the
         * escan trigger uses S_LOCK-free async commands and must run in this
         * task, not the requesting tool's. */
        { extern void mni_scan_poll(struct SDIO *sdio); mni_scan_poll(sdio); }
#endif

        /* Deferred auto-rejoin (armed by ProcessEvent on link-down).  It must
         * fire here and not in ProcessEvent itself: ProcessEvent runs in this
         * very task, and blocking control commands are replied by this loop
         * (issuing one there would deadlock).  The async setter is the same
         * S_LOCK-free path the escan trigger uses.  The idle tick
         * (PACKET_WAIT_DELAY_IDLE, VBLANK) is the longest wait, so the
         * deadline is polled every few tens of ms while a retry is pending. */

        /* 1.12: S2_ONLINE (unit task) asks for a join.  Taken here because
         * only this loop may schedule one.  It joins only when nothing else
         * will: a join is configured and wanted, no wrong password, no first
         * join or retry outstanding, and the link is not up.  Up to 1.11 an
         * S2_ONLINE (e.g. lwIP's AddNetInterface after a NetShutdown, the
         * driver still loaded) only re-armed the intent and sent no join, so
         * after a failed join the network stayed down until a reload. */
        if (WiFiBase->w_OnlineKick)     /* read without Forbid: a 0 is never lost */
        {
            int kicked = 0;
            /* Check and schedule under Forbid: the unit task (pri 10, above
             * this loop's 5) may run S2_OFFLINE in between otherwise. */
            Forbid();
            WiFiBase->w_OnlineKick = 0;
            if (WiFiBase->w_RejoinValid && WiFiBase->w_RejoinIntent &&
                !WiFiBase->w_RejoinBlocked)
            {
                /* A join still under way (first join, retry in flight or
                 * due) is left to finish: its failure is retried anyway. */
                if (!WiFiBase->w_FirstJoinOut && !WiFiBase->w_RejoinPending &&
                    !WiFiBase->w_RejoinInFlight && WiFiBase->w_Unit &&
                    !(WiFiBase->w_Unit->wu_Flags & IFF_CONNECTED))
                {
                    WiFiBase->w_RejoinAttempts = 0;
                    WiFiBase->w_RejoinMisses = 0;
                    ScheduleRejoin(WiFiBase, WIFI_REJOIN_DELAY_SECS);
                    WiFiBase->w_RejoinFast = 0;   /* a new start, not a retry
                                                     after a drop: the 3 fast
                                                     retries stay for a kick */
                    kicked = 1;
                }
            }
            Permit();
            if (kicked)
                CLOG(WiFiBase, "Network started while not connected - connecting again.");
        }

        /* 1.12: the first join after Connect() gets the retry's watchdog: no
         * link within WIFI_REJOIN_WATCHDOG_SECS of the moment this loop first
         * saw the join outstanding -> written off, retried.  The E-clock, not
         * the system time, for the reason given at ScanClock. */
        static UBYTE fjPass;
        /* Stamp at once, then read the clock every 8th pass only: ReadEClock
         * reads the CIAs, a slow bus access on a PiStorm (as the scan
         * watchdog below). */
        if (WiFiBase->w_FirstJoinOut &&
            (!WiFiBase->w_FirstJoinTimeValid || (++fjPass & 7) == 0))
        {
            ULONG freq, clk = ScanClock(WiFiBase, &freq);
            if (freq == 0)
                ;                               /* no timer yet: next pass */
            else if (!WiFiBase->w_FirstJoinTimeValid)
            {
                WiFiBase->w_FirstJoinClock = clk;
                WiFiBase->w_FirstJoinTimeValid = 1;
            }
            else if (ScanElapsedSecs(clk, WiFiBase->w_FirstJoinClock, freq) >=
                     WIFI_REJOIN_WATCHDOG_SECS)
            {
                FirstJoinEnd(WiFiBase);
                if (WiFiBase->w_RejoinIntent && !WiFiBase->w_RejoinBlocked)
                {
                    /* (stopped meanwhile or wrong password: end it silently) */
                    int r;
                    CLOG(WiFiBase, "No answer to the connection attempt.");
                    r = RetryFailedJoin(WiFiBase, (CONST_STRPTR)"connect");
                    /* intent read again: S2_OFFLINE may have run meanwhile */
                    if (!r && WiFiBase->w_RejoinIntent && WiFiBase->w_Unit)
                        ReportEvents(WiFiBase->w_Unit, S2EVENT_ERROR);
                }
            }
        }

        if (WiFiBase->w_RejoinPending &&
            (WiFiBase->w_RejoinBlocked || !WiFiBase->w_RejoinIntent))
        {
            /* 1.12: a wrong-password stop, or a network stop, that came after
             * the retry was scheduled cancels it (up to 1.11 one more join
             * could go out). */
            WiFiBase->w_RejoinPending = 0;
            WiFiBase->w_RejoinTimeValid = 0;
        }
        else if (WiFiBase->w_RejoinPending)
        {
            struct timeval now;
            GetSysTime(&now);
            if (!WiFiBase->w_RejoinTimeValid)
            {
                /* Fallback only: ArmRejoin normally stamped the deadline. */
                WiFiBase->w_RejoinTime = now;
                WiFiBase->w_RejoinTime.tv_secs += WiFiBase->w_RejoinDelay;
                WiFiBase->w_RejoinTimeValid = 1;
            }
#ifndef WIFI_MNI
            /* 1.12: a join and a scan take turns.  A join sent while a scan
             * runs disturbs it, and a scan sent while a join is out is refused
             * by the firmware ("status -16"; A600, 06.12.2026: with a
             * misspelled network name about one scan in three failed).  So a
             * due join waits for the scan in flight - at most its 12 s limit -
             * and the queued-scan start below waits for a join that is out.
             * Neither waits for the other in the same state: no deadlock. */
            else if (WiFiBase->w_Unit && WiFiBase->w_Unit->wu_ScanRequest != NULL &&
                     WiFiBase->w_Unit->wu_ScanTimed &&  /* only a scan with a watchdog: the wait stays bounded */
                     (now.tv_secs > WiFiBase->w_RejoinTime.tv_secs ||
                      (now.tv_secs == WiFiBase->w_RejoinTime.tv_secs &&
                       now.tv_micro >= WiFiBase->w_RejoinTime.tv_micro)))
            {   /* due, but a scan is running: next pass */
                static ULONG waitedScan;
                if (waitedScan != WiFiBase->w_Unit->wu_ScanSerial)
                {
                    waitedScan = WiFiBase->w_Unit->wu_ScanSerial;
                    CLOG(WiFiBase, "Connection attempt waits for scan %ld.", waitedScan);
                }
            }
#endif
            else if (now.tv_secs > WiFiBase->w_RejoinTime.tv_secs ||
                     (now.tv_secs == WiFiBase->w_RejoinTime.tv_secs &&
                      now.tv_micro >= WiFiBase->w_RejoinTime.tv_micro))
            {
                /* Grace period over: re-issue the saved join.  Security state
                 * (sup_wpa, PMK, wsec, wpa_auth) persists in the firmware, so
                 * the join alone restarts auth/assoc + the 4-way handshake.
                 * The logged time is measured drop->now, so the log itself
                 * verifies the grace behaves as configured. */
                LONG w10 = (LONG)(now.tv_secs -
                                  (WiFiBase->w_RejoinTime.tv_secs -
                                   WiFiBase->w_RejoinDelay)) * 10 +
                           ((LONG)now.tv_micro -
                            (LONG)WiFiBase->w_RejoinTime.tv_micro) / 100000;
                WiFiBase->w_RejoinPending = 0;
                WiFiBase->w_RejoinTimeValid = 0;
                if (WiFiBase->w_RejoinFast)    /* 1.12: was w_RejoinMisses == 0 */
                {
                    /* Fast phase (the persistent phase logs when it arms). */
                    WiFiBase->w_RejoinAttempts++;
                    CLOG(WiFiBase, "Reconnecting (attempt %ld of %ld, %ld.%ld s "
                         "after the drop)...",
                         (ULONG)WiFiBase->w_RejoinAttempts, (ULONG)WIFI_REJOIN_MAX,
                         (ULONG)(w10 / 10), (ULONG)(w10 % 10));
                }
                WiFiBase->w_RejoinInFlight = 1;
                WiFiBase->w_RejoinFiredAt = now;
                WiFiBase->w_AuthRejected = 0;   /* 1.12: per join */
                FirstJoinEnd(WiFiBase);         /* 1.12: the retry replaces it */
                /* 1.11, for the log: does a join end a running scan in the firmware?
                 * 1.12: should no longer happen in this build (the join waits
                 * above); if it does, it points to a bug.  (The MNI build has
                 * no wait.) */
                if (WiFiBase->w_Unit && WiFiBase->w_Unit->wu_ScanRequest != NULL)
                    CLOG(WiFiBase, "Connection attempt sent while scan %ld is running.",
                         WiFiBase->w_Unit->wu_ScanSerial);
                PacketSetVarAsync(sdio, "join", &WiFiBase->w_RejoinParams,
                                  sizeof(struct ExtJoinParams));
            }
        }
        else if (WiFiBase->w_RejoinInFlight)
        {
            /* Watchdog: a retry join that produced no result event at all is
             * written off, so a silent firmware never ends the recovery. */
            struct timeval now;
            GetSysTime(&now);
            if ((LONG)(now.tv_secs - WiFiBase->w_RejoinFiredAt.tv_secs) >=
                WIFI_REJOIN_WATCHDOG_SECS)
            {
                WiFiBase->w_RejoinInFlight = 0;
                if (WiFiBase->w_RejoinIntent &&
                    !WiFiBase->w_RejoinBlocked) /* 1.12: else end it silently */
                {
                    if (WiFiBase->w_LinkSeen)
                        CLOG(WiFiBase, "No answer to the reconnect attempt.");
                    else
                        CLOG(WiFiBase, "No answer to the connection attempt.");
                    RetryFailedJoin(WiFiBase, (CONST_STRPTR)"reconnect");   /* 1.12: SAE count */
                }
            }
        }

        // Signal from control message port?
        if (sigSet & (1 << ctrl->mp_SigBit))
        {
            struct PacketMessage *msg;

            // Repeat until we run out of the messages
            while(msg = (struct PacketMessage *)GetMsg(ctrl))
            {
                // Put message in the control wait list
                AddTail((struct List*)&ctrlWaitList, &msg->pm_Message.mn_Node);
                /* send time, for the firmware-command timeout further down */
                GetSysTime(&msg->pm_SentAt);

                // Send out the control packet
                sdio->SendPKT((APTR)&msg->pm_PacketHeader[0], LE16(msg->pm_PacketHeader[0].p_Length), sdio);
                /* its answer is wanted at the fast tick, not the idle one */
                sendTransfer = TRUE;
            }
        }

        // Always check if there are data packets for sending
        if (TRUE)
        {
            struct IOSana2Req *ioList[32];
            struct IOSana2Req *msg;
            ULONG ioCount = 0;
            UBYTE window, maxCount;

            /* Data may use only the credits above the control-path reserve, so
             * the firmware's window never hits zero on data alone (that starves
             * control frames and wedges the link).  Also, if the high bit is set
             * the window has gone "negative" (tx_seq ran ahead of tx_max) — a
             * wrapped/invalid value; brcmfmac's data_ok() treats that as zero
             * too, else we would read it as a huge credit count and overshoot. */
            window   = (UBYTE)(sdio->s_MaxTXSeq - sdio->s_TXSeq);
            if (window & 0x80)
                window = 0;
            maxCount = (window > TXCTL_CREDITS) ? (UBYTE)(window - TXCTL_CREDITS) : 0;
#ifdef WIFI_TRACE
            if (sender->mp_MsgList.lh_TailPred != (struct Node *)&sender->mp_MsgList)
            {
                tr_pend++;
                if (!maxCount)
                    tr_nocred++;
            }
            if (window < tr_wmin) tr_wmin = window;
            if (window > tr_wmax) tr_wmax = window;
#endif
#ifdef WIFI_FC_HOLD
            if (sdio->s_TxFlowCtl && maxCount)
            {
                maxCount = 0;
#ifdef WIFI_TRACE
                tr_fchold++;
#endif
            }
#endif

            /* Keep the receiver polling fast whenever TX is PENDING, even if the
             * credit window is momentarily at/below the reserve.  Otherwise a
             * brief RX/ACK gap leaves sendTransfer unset, waitDelay grows, the
             * wake rate collapses (~10x), and TX spirals into a crawl deep in a
             * sustained upload even though requests are queued and credits are
             * available.  (mp_MsgList non-empty = requests waiting to send.) */
            if (sender->mp_MsgList.lh_TailPred != (struct Node *)&sender->mp_MsgList)
                sendTransfer = TRUE;

            /* Make sure we have place in TX */
            if (maxCount)
            {
                // Drain outgoing packet requests
                while (msg = (struct IOSana2Req *)GetMsg(sender))
                {
                    sendTransfer = TRUE;

                    // Put the packet into an array. It will be used later to construct Glom frame
                    ioList[ioCount++] = msg;
#ifdef WIFI_TRACE
                    tr_sent++;
#endif

                    if (--maxCount == 0)
                    {
                        //D(bug("[WiFi] No more place in TX\n"));
                        break;
                    }

                    // Glom full? Push out large frame
                    // But not yet, for now just send them all out, one after another
                    if (ioCount == 32)
                    {
                        //D(bug("[WiFi] Glom frame would do, there are %ld entries in queue\n", ioCount));
                        /*
                        for (ULONG i=0; i < ioCount; i++)
                        {
                            SendDataPacket(sdio, ioList[i]);
                            ReplyMsg((struct Message *)ioList[i]);
                        }
                        */
                        SendGlomDataPacket(sdio, ioList, ioCount);
                        ioCount = 0;
                    }
                }

                // Any write requests left? Push them out now
                // One item only? Send it as one packet.
                #if 0
                 if (ioCount == 1)
                {
                    SendDataPacket(sdio, ioList[0]);
                    ReplyMsg((struct Message *)ioList[0]);
                }
                else 
                #endif
                if (ioCount)
                {
                    //D(bug("[WiFi] Glom frame would do, there are %ld entries in queue\n", ioCount));
                    // More items? Construct glom frame
                    SendGlomDataPacket(sdio, ioList, ioCount);
                    /*
                    for (ULONG i=0; i < ioCount; i++)
                    {
                        SendDataPacket(sdio, ioList[i]);
                        ReplyMsg((struct Message *)ioList[i]);
                    }
                    */
                }
            }
        }

#ifndef WIFI_MNI
        /* SANA-II background scan: driven by S2_GETNETWORKS via wu_ScanQueue,
         * which only the unit task creates.  The MNI build has no unit task
         * (wu_ScanQueue is NULL), so this would GetMsg(NULL) and crash. */
        if (WiFiBase->w_Unit)
        {
            struct WiFiUnit *su = WiFiBase->w_Unit;

            /* The clock is read on every 8th pass only: ReadEClock reads the
             * CIAs, a slow bus access on a PiStorm, and this loop can spin fast
             * under traffic.  Idle passes are 20 ms apart, so the limit and the
             * drain time are met to about 0.2 s. */
            static UBYTE scanPass;

            if ((su->wu_ScanRequest != NULL || su->wu_ScanDraining) && (++scanPass & 7) == 0)
            {
                ULONG efreq;
                ULONG enow = ScanClock(WiFiBase, &efreq);

                /* 1.11 scan watchdog: a scan that has not ended after
                 * WIFI_SCAN_LIMIT_SECS is answered as failed.  wu_ScanStartE is
                 * written by this task only (StartNetworkScan). */
                if (su->wu_ScanRequest != NULL && su->wu_ScanTimed &&
                    ScanElapsedSecs(enow, su->wu_ScanStartE, efreq) >= WIFI_SCAN_LIMIT_SECS)
                {
                    struct IOSana2Req *late;
                    ULONG serial = su->wu_ScanSerial;
                    ULONG got = 0;
                    ULONG answered = su->wu_ScanAnswered;

                    ObtainSemaphore(&su->wu_ScanSem);
                    late = ScanTake(su);
                    if (late != NULL)
                    {
                        got = late->ios2_DataLength;
                        late->ios2_Req.io_Error = S2ERR_SOFTWARE;
                        late->ios2_WireError = S2WERR_TOO_MANY_RETRIES;
                        /* the partial list lives in the client's pool, which the
                         * client deletes; it is not handed out as a result */
                        late->ios2_StatData = NULL;
                        late->ios2_DataLength = 0;
                        ScanDrainArm(su);
                    }
                    ReleaseSemaphore(&su->wu_ScanSem);
                    if (late != NULL)
                    {
                        ReplyMsg((struct Message *)late);
                        CLOG(WiFiBase, "Scan %ld: no end after %ld s (%ld found, command %s) - answered as failed.",
                             serial, (ULONG)WIFI_SCAN_LIMIT_SECS, got,
                             (ULONG)(answered ? "answered" : "unanswered"));
                    }
                }

                /* the scan given up never sent its end: stop waiting for it */
                if (su->wu_ScanDraining &&
                    ScanElapsedSecs(enow, su->wu_ScanDrainE, efreq) >= WIFI_SCAN_DRAIN_SECS)
                {
                    su->wu_ScanDraining = 0;
                    CLOG(WiFiBase, "The scan given up earlier sent no end within %ld s; scans may start again.",
                         (ULONG)WIFI_SCAN_DRAIN_SECS);
                }
            }

            /* Start the next queued scan.  Taking it off the queue and making
             * it the scan in flight happens with wu_ScanSem held, as one step
             * for S2_OFFLINE/CMD_FLUSH (FlushScans in unit.c holds the semaphore
             * while it takes the scan in flight and empties the queue).  The
             * look at the queue before that is only there to keep the semaphore
             * out of every idle pass; a request that arrives just after it is
             * found on the next pass. */
            /* 1.12: ... and not while one of our joins is out (the retry's or
             * Connect()'s first one): the firmware refuses a scan then (status
             * -16).  The wait is bounded: both flags end at the join's result or
             * at their 20 s watchdogs (above), and the scan's own 12 s limit
             * starts only when it is taken (StartNetworkScan). */
            /* A retry that is PENDING means the join before it has ended (with
             * WPA w_RejoinInFlight is cleared only by KEYED, so a drop after the
             * association but before the keys leaves it set while the next
             * retry is scheduled, and its watchdog does not run while one is:
             * agy + code-10, 06.12.2026).  The firmware does not join during the
             * pause, so the scan may run; the due join then waits for it. */
            static UBYTE scanWaitLogged;
            BOOL joinOut = (WiFiBase->w_RejoinInFlight && !WiFiBase->w_RejoinPending) ||
                           WiFiBase->w_FirstJoinOut;
            if (su->wu_ScanQueue->mp_MsgList.lh_TailPred == (struct Node *)&su->wu_ScanQueue->mp_MsgList)
                scanWaitLogged = 0;     /* queue empty (also after a flush): the next wait is logged */
            if (su->wu_ScanRequest == NULL && !su->wu_ScanDraining && joinOut && !scanWaitLogged &&
                su->wu_ScanQueue->mp_MsgList.lh_TailPred != (struct Node *)&su->wu_ScanQueue->mp_MsgList)
            {
                scanWaitLogged = 1;
                CLOG(WiFiBase, "Scan waits for the connection attempt.");
            }
            if (su->wu_ScanRequest == NULL && !su->wu_ScanDraining && !joinOut &&
                su->wu_ScanQueue->mp_MsgList.lh_TailPred != (struct Node *)&su->wu_ScanQueue->mp_MsgList)
            {
                ObtainSemaphore(&su->wu_ScanSem);
                if (su->wu_ScanRequest == NULL && !su->wu_ScanDraining &&
                    !((WiFiBase->w_RejoinInFlight && !WiFiBase->w_RejoinPending) ||
                      WiFiBase->w_FirstJoinOut))
                {
                    struct IOSana2Req *io = (struct IOSana2Req *)GetMsg(su->wu_ScanQueue);
                    if (io)
                    {
                        scanWaitLogged = 0;
                        StartNetworkScan(io);
                    }
                }
                ReleaseSemaphore(&su->wu_ScanSem);
            }
        }
#endif

        // Signal from timer.device, the control port or the poller?
        // All are occasions to look for pending data
        if (sigSet & ((1 << port->mp_SigBit) | (1 << ctrl->mp_SigBit) | pollMask))
        {
            BOOL timerEvent = (sigSet & (1 << port->mp_SigBit)) ? TRUE : FALSE;
            BOOL timerReady = FALSE;

            /* A control request wants its answer looked for now, so take the
               tick back first; it is re-armed (fast) below. */
            if ((sigSet & (1 << ctrl->mp_SigBit)) && !timerEvent)
            {
                AbortIO(&cur->tr_node);
                WaitIO(&cur->tr_node);
                timerReady = TRUE;
            }

            /* The card's interrupt status is sticky and, once exposed, the
               firmware expects it serviced; clear it whenever the line is up,
               whatever woke us, and BEFORE the frames are read. */
            if (sdio_card_asserting(sdio))
                sdio_service_card(sdio);

            sdio->RecvPKT(buffer, PACKET_INITIAL_FETCH_SIZE, sdio);

            /* Update gotTransfer flag if it wasn't set already */
            gotTransfer = LE16(pkt->p_Length) != 0;

            if (timerEvent)
            {
                // Check if IO really completed. If yes, remove it from the queue
                if (CheckIO(&cur->tr_node))
                {
                    WaitIO(&cur->tr_node);
                    timerReady = TRUE;
                }
            }

            /* A completed tick and one aborted for a control request both
               need a successor; a stale port signal does not. */
            if (timerReady)
            {
                if (gotTransfer || sendTransfer || !IsMsgPortEmpty(sender))
                {
                    waitDelay = PACKET_WAIT_DELAY_MIN;
                    waitDelayTimeout = PACKET_WAIT_DELAY_MAX / PACKET_WAIT_DELAY_MIN;
                }
                else if ((ULONG)(PollClock(WiFiBase) - lastTraffic) > PACKET_QUIET_US)
                {
                    waitDelay = PACKET_WAIT_DELAY_IDLE;
                    waitDelayTimeout = 1;
                }
                else if (waitDelay > PACKET_WAIT_DELAY_MAX)
                {
                    /* traffic came back under the poller: the fast tick again */
                    waitDelay = PACKET_WAIT_DELAY_MAX;
                    waitDelayTimeout = 1;
                }
                else
                {
                    if (waitDelayTimeout)
                    {
                        waitDelayTimeout--;
                    }
                    else if (waitDelay < PACKET_WAIT_DELAY_MAX)
                    {
                        waitDelay <<= 2;
                        if (waitDelay > PACKET_WAIT_DELAY_MAX) waitDelay = PACKET_WAIT_DELAY_MAX;
                        waitDelayTimeout = PACKET_WAIT_DELAY_MAX / waitDelay;
                    }
                }

                // Fire new IORequest: the VBLANK one for the idle tick
                cur = (waitDelay >= PACKET_WAIT_DELAY_IDLE && trv != NULL) ? trv : tr;
                cur->tr_node.io_Command = TR_ADDREQUEST;
                cur->tr_time.tv_sec = waitDelay / 1000000;
                cur->tr_time.tv_micro = waitDelay % 1000000;
                SendIO(&cur->tr_node);
            }

            if (gotTransfer)
            {
                /*
                 * Drain (after Tinic Uro's WiFiPi fork, commit b3a4653).  One
                 * SDPCM frame per wake-up was the rule; the chip queues more
                 * as soon as traffic flows (at 27 Mbit/s in, a third of the
                 * wake-ups that found a frame found several, up to 29) and
                 * every extra frame waited for another wake-up.  Ask again
                 * until the header read comes back empty; bounded so a flood
                 * cannot starve the control port.
                 */
                ULONG burst = 0;

                for (;;)
                {
                    UWORD pktLen = LE16(pkt->p_Length);
                    UWORD pktChk = LE16(pkt->c_ChkSum);

                    if ((pktChk | pktLen) == 0xffff)
                    {
                        // Until now we have fetched PACKET_INITIAL_FETCH_SIZE bytes only. If packet length is larger, fetch
                        // the rest now
                        if (pktLen > PACKET_INITIAL_FETCH_SIZE)
                        {
                            sdio->RecvPKT(&buffer[PACKET_INITIAL_FETCH_SIZE], pktLen - PACKET_INITIAL_FETCH_SIZE, sdio);
                        }

                        if ((pkt->c_ChannelFlag & 15) == SDPCM_GLOM_CHANNEL)
                        {
                            if (pkt->c_ChannelFlag & 0x80)
                            {
                                // Announcment of large frame
                            }
                            else
                            {
                                ULONG pos = pkt->c_DataOffset;

                                while(pos < pktLen)
                                {
                                    struct Packet *epkt = (APTR)&buffer[pos];

                                    ULONG processed = ProcessPacket(sdio, epkt);

                                    if (processed == 0)
                                    {
                                        D(bug("[WiFi] Last glom element\n"));
                                        break;
                                    }
                                    else if (processed == 0xffffffff)
                                    {
                                        D(bug("[WiFi] Frame error\n"));
                                        break;
                                    }
                                    else
                                    {
                                        pos += processed;
                                        pos = (pos + 3) & ~3;
                                    }
                                }
                            }
                        }
                        else
                        {
                            ProcessPacket(sdio, pkt);
                        }

                        // Mark that we have the transfer, we will wait for next one a bit shorter
                        gotTransfer = 1;
                    }
                    else
                    {
                        D(bug("[WiFi.RECV] Garbage received. Data:\n"));
                        for (int i=0; i < 256; i++)
                        {
                            if (i % 16 == 0)
                                bug("[WiFi]  ");
                            bug(" %02lx", buffer[i]);
                            if (i % 16 == 15)
                                bug("\n");
                        }
                    }

                    if (++burst >= 64)
                        break;
                    sdio->RecvPKT(buffer, PACKET_INITIAL_FETCH_SIZE, sdio);
                    if (LE16(pkt->p_Length) == 0)
                        break;
                }
            }

            /*
             * Traffic: the poller watches the line for the next POLL_GRACE_US.
             * The line is up for credits and mailbox events too, so an empty
             * poll wake-up is normal; a line STILL up after the clear for
             * sixteen wake-ups running with nothing read is a status the clear
             * does not reach and would have the two tasks chase each other --
             * the poller is retired and the tick carries on alone.
             */
            if (sigSet & pollMask)
                pollEmpty = (!gotTransfer && sdio_card_asserting(sdio)) ? pollEmpty + 1 : 0;
            if (pollEmpty >= 16)
                pollDead = TRUE;
            /* a frame for this station or one sent is traffic; a broadcast
               the LAN made is not, and does not start the poller either */
            if (sdio->s_RxUnicast || sendTransfer)
                lastTraffic = PollClock(WiFiBase);
            if (!pollDead && (sdio->s_RxUnicast || sendTransfer || (sigSet & pollMask)))
                PokePoller(sdio);
#ifdef WIFI_TRACE
            {
                ULONG trNow = PollClock(WiFiBase);

                if ((ULONG)(trNow - tr_t0) >= 1000000)
                {
                    if (tr_pend)
                        TRACE(WiFiBase, "tx s%ld p%ld nc%ld w%ld-%ld rx%ld fc%ld/%lx k%ld/%ld/%ld d%ld %ld%ld h%lx/%ld o%ld",
                              tr_sent, tr_pend, tr_nocred, tr_wmin, tr_wmax, tr_rx,
                              tr_fcf, tr_fclast, tr_wpoll, tr_wtick, tr_wctrl,
                              (ULONG)waitDelay, (ULONG)pollDead, (ULONG)sdio->s_PollAsleep,
                              wifi_trace_hmb_last, wifi_trace_fcint, tr_orph4);
#ifdef WIFI_FC_HOLD
                    if (tr_fchold)
                        TRACE(WiFiBase, "fc: data held on %ld wake-ups (byte now %lx)",
                              tr_fchold, (ULONG)sdio->s_TxFlowCtl);
#endif
                    tr_fchold = 0;
                    tr_orph4 = 0;
                    tr_rx = tr_fcf = tr_fcchg = tr_pend = tr_nocred = tr_sent = 0;
                    tr_wmax = tr_wpoll = tr_wtick = tr_wctrl = 0;
                    tr_wmin = 255;
                    tr_t0 = trNow;
                }
            }
#endif
        }

        /* Firmware-command timeout (1.9, 31.10.2026).  A synchronous command
         * waits in WaitPort() for the answer this task replies; one that never
         * came left its sender waiting for ever (30.10 restart hang: the stack
         * task in PacketSetVar("bus:rxglom") while this task idled in Wait).
         * After FWCMD_TIMEOUT_MS the command is written off HERE - only this
         * task touches ctrlWaitList - and replied with pm_TimedOut set; the
         * sender returns FWCMD_TIMEOUT.  A late answer matches no listed ID
         * and ProcessPacket drops it.  Each one is counted and logged. */
        if (ctrlWaitList.mlh_TailPred != (struct MinNode *)&ctrlWaitList)
        {
            struct timeval toNow;
            struct PacketMessage *to, *toNext;
            GetSysTime(&toNow);
            ForeachNodeSafe(&ctrlWaitList, to, toNext)
            {
                LONG toMs = (LONG)(toNow.tv_secs - to->pm_SentAt.tv_secs) * 1000 +
                            ((LONG)toNow.tv_micro - (LONG)to->pm_SentAt.tv_micro) / 1000;
                if (toMs >= FWCMD_TIMEOUT_MS)
                {
                    struct PacketCmd *toc = (APTR)to->pm_PacketData;
                    struct MsgPort *top = to->pm_Message.mn_ReplyPort;
                    struct Task *tot = top ? (struct Task *)top->mp_SigTask : NULL;
                    ULONG toCmd = LE32(toc->c_Command);

                    Remove(&to->pm_Message.mn_Node);
                    to->pm_TimedOut = 1;
                    sdio->s_CmdTimeouts++;
                    /* < CONNLOG_LINELEN with the longest task name seen */
                    CLOG(WiFiBase, "Firmware timeout #%ld: cmd %ld '%s' id %ld, %ld ms, task '%s'",
                         sdio->s_CmdTimeouts, toCmd,
                         (ULONG)((toCmd == BRCMF_C_SET_VAR || toCmd == BRCMF_C_GET_VAR) ? (char *)(toc + 1) : "-"),
                         (ULONG)LE16(toc->c_ID), (ULONG)toMs,
                         (ULONG)((tot && tot->tc_Node.ln_Name) ? tot->tc_Node.ln_Name : "?"));
                    ReplyMsg(&to->pm_Message);
                }
            }
        }

        // Shutdown signal?
        if (sigSet & SIGBREAKF_CTRL_C)
        {
            D(bug("[WiFi.RECV] Quiting receiver loop\n"));
            // Abort timer IO
            AbortIO(&cur->tr_node);
            WaitIO(&cur->tr_node);
            break;
        }
    }

    D(bug("[WiFi.RECV] Packet receiver is closing now\n"));
    /* Stop the poller; it signals once more as it goes */
    if (sdio->s_PollTask != NULL)
    {
        Signal(sdio->s_PollTask, SIGBREAKF_CTRL_C);
        while (sdio->s_PollTask != NULL)
            Wait(pollMask);
    }
    if (sdio->s_PollSignal >= 0)
    {
        FreeSignal(sdio->s_PollSignal);
        sdio->s_PollSignal = -1;
    }

    if (trv != NULL)
    {
        CloseDevice(&trv->tr_node);
        DeleteIORequest(&trv->tr_node);
    }
    CloseDevice(&tr->tr_node);
    DeleteIORequest(&tr->tr_node);
    DeleteMsgPort(port);
    /* 1.9: no sender may be left in WaitPort for an answer that cannot
     * come any more: write off what is still listed or still queued. */
    {
        struct PacketMessage *to, *toNext;
        ForeachNodeSafe(&ctrlWaitList, to, toNext)
        {
            Remove(&to->pm_Message.mn_Node);
            to->pm_TimedOut = 1;
            ReplyMsg(&to->pm_Message);
        }
        while ((to = (struct PacketMessage *)GetMsg(ctrl)) != NULL)
        {
            to->pm_TimedOut = 1;
            ReplyMsg(&to->pm_Message);
        }
    }
    DeleteMsgPort(ctrl);
    /* Expunge polls this and may unload the code right after: clear it
       under Forbid so this task is gone before anyone else runs (see the
       poller's exit) */
    Forbid();
    sdio->s_ReceiverTask = NULL;
}

void CopyPacket(struct IOSana2Req *io, UBYTE *packet, ULONG packetLength)
{
    struct WiFiUnit *unit = (struct WiFiUnit *)io->ios2_Req.io_Unit;
    struct WiFiBase *WiFiBase = unit->wu_Base;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct Opener *opener = io->ios2_BufferManagement;
    struct Library *UtilityBase = WiFiBase->w_UtilityBase;
    UBYTE packetFiltered = FALSE;

    UBYTE *copyData;
    ULONG copyLength;

    UWORD type = *(UWORD*)&packet[12];

    /* Clear broadcast and multicast flags */
    io->ios2_Req.io_Flags &= ~(SANA2IOF_BCAST | SANA2IOF_MCAST);

    /* Copy source and dest addresses */
    for (int i=0; i < 6; i++) io->ios2_DstAddr[i] = packet[i];
    for (int i=0; i < 6; i++) io->ios2_SrcAddr[i] = packet[6 + i];

    //CopyMem(packet, io->ios2_DstAddr, 6);
    //CopyMem(&packet[6], io->ios2_SrcAddr, 6);
    io->ios2_PacketType = type;

    /* If dest address is FF:FF:FF:FF:FF:FF then it is a broadcast */
    if (*(ULONG*)packet == 0xffffffff && *(UWORD*)(packet+4) == 0xffff)
    {
        io->ios2_Req.io_Flags |= SANA2IOF_BCAST;
    }
    /* If dest address has lowest bit of first addr byte set, then it is a multicast */
    else if (*packet & 0x01)
    {
        io->ios2_Req.io_Flags |= SANA2IOF_MCAST;
    }

    /* 
        If RAW packet is requested, copy everything, otherwise copy only contents of 
        the frame without ethernet header
    */
    if (io->ios2_Req.io_Flags & SANA2IOF_RAW)
    {
        copyData = packet;
        copyLength = packetLength;
    }
    else
    {
        copyData = packet + 14;
        copyLength = packetLength - 14;
    }

    /* Filter packet if CMD_READ and filter hook is set */
    if (io->ios2_Req.io_Command == CMD_READ && opener->o_FilterHook)
    {
        if (!CallHookPkt(opener->o_FilterHook, io, copyData))
        {
            packetFiltered = TRUE;
        }
    }

    /* Packet not filtered. Send it now and reply request. */
    if (!packetFiltered)
    {
        if (copyLength != 0)
        {
            if (opener->o_RXFunc(io->ios2_Data, copyData, copyLength) == 0)
            {
                io->ios2_WireError = S2WERR_BUFF_ERROR;
                io->ios2_Req.io_Error = S2ERR_NO_RESOURCES;

                /* Report error event */
            }
        }
        else
        {
            D(bug("[WiFi] Received frame without data\n"));
        }

        /* Set number of bytes received */
        io->ios2_DataLength = copyLength;

        Disable();
        Remove((struct Node *)io);
        Enable();
        ReplyMsg((struct Message *)io);
    }
}

#ifdef WIFI_MNI
/* MNI build: deliver received data frames straight to the Miami client
 * callbacks (mni_glue.c::mni_rx_deliver), bypassing the SANA-II opener /
 * read-queue path entirely. */
void ProcessDataPacket(struct SDIO *sdio, UBYTE *packet, ULONG packetLength)
{
    extern void mni_rx_deliver(struct WiFiBase *wb, UBYTE *frame, ULONG frameLen);
    mni_rx_deliver(sdio->s_WiFiBase, packet, packetLength);
}
#else
void ProcessDataPacket(struct SDIO *sdio, UBYTE *packet, ULONG packetLength)
{
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct WiFiUnit *unit = WiFiBase->w_Unit;
    int accept = TRUE;
    UWORD packetType = *(UWORD*)&packet[12];

    // Get destination address and check if it is a multicast
    uint64_t destAddr = ((uint64_t)*(UWORD*)&packet[0] << 32) |
                        *(ULONG*)&packet[2];
#if 0   /* EAPOL RX frame dump — debug only; bare bug() would spam the Emu68
           console on every WPA handshake frame even in release builds. */
    if (packetType == 0x888e)
    {
        struct ExecBase *SysBase = WiFiBase->w_SysBase;
        bug("[DATA.IN] Packet in:\n");
        for (ULONG i=0; i < packetLength; i++)
        {
            if (i % 16 == 0)
                bug("[DATA.IN] %04lx: ", i);
            bug(" %02lx", packet[i]);
            if (i % 16 == 15)
                bug("\n");
        }
        if (packetLength % 16 != 0) bug("\n");
    }
#endif

    if (destAddr != 0xffffffffffffULL && (destAddr & 0x010000000000ULL))
    {
        struct MulticastRange *range;
        accept = FALSE;

        ForeachNode(&unit->wu_MulticastRanges, range)
        {
            if (destAddr >= range->mr_LowerBound && destAddr <= range->mr_UpperBound)
            {
                accept = TRUE;
                break;
            }
        }
    }

    if (accept)
    {
        UBYTE orphan = TRUE;
        struct Opener *opener;

        unit->wu_Stats.PacketsReceived++;

        Disable();
        /* Go through all openers */
        ForeachNode(&unit->wu_Openers, opener)
        {
            struct IOSana2Req *io;
            
            /* Go through all IO read requests pending*/
            ForeachNode(&opener->o_ReadPort.mp_MsgList, io)
            {
                // EthernetII has packet type larger than 1500 (MTU),
                // 802.3 has no packet type but just length
                if (io->ios2_PacketType == packetType ||
                    (packetType <= 1500 && io->ios2_PacketType <= 1500))
                {
                    /* Match, copy packet, break loop for this opener */
                    CopyPacket(io, packet, packetLength);
                    
                    /* The packet is sent at least to one opener, not an orphan anymore */
                    orphan = FALSE;
                    break;
                }
            }
        }
        Enable();

        /* No receiver for this packet found? It's an orphan then */
        if (orphan)
        {
            unit->wu_Stats.UnknownTypesReceived++;
#ifdef WIFI_TRACE
            if (packetType == 0x0800)
            {
                tr_orph4++;
                if (++tr_orph4_total <= 40 || (tr_orph4_total & 255) == 0)
                    TRACE(WiFiBase, "rx: IPv4 frame len %ld dropped, no read queued (#%ld) proto %ld",
                          packetLength, tr_orph4_total, (ULONG)packet[14 + 9]);
            }
#endif

            Disable();
            /* Go through all openers and offer orphan packet to anyone asking */
            ForeachNode(&unit->wu_Openers, opener)
            {
                struct IOSana2Req *io = (APTR)opener->o_OrphanListeners.mp_MsgList.lh_Head;
                /* 
                    If this is a real node, ln_Succ will be not NULL, otherwise it is just 
                    protector node of empty list
                */
                if (io->ios2_Req.io_Message.mn_Node.ln_Succ)
                {
                    CopyPacket(io, packet, packetLength);
                }
            }
            Enable();
        }
    }
}
#endif /* WIFI_MNI — ProcessDataPacket */

/*
 * brcmfmac sdio bus specific header
 * This is the lowest layer header wrapped on the packets transmitted between
 * host and WiFi dongle which contains information needed for SDIO core and
 * firmware
 *
 * It consists of 3 parts: hardware header, hardware extension header and
 * software header
 * hardware header (frame tag) - 4 bytes
 * Byte 0~1: Frame length
 * Byte 2~3: Checksum, bit-wise inverse of frame length
 * hardware extension header - 8 bytes
 * Tx glom mode only, N/A for Rx or normal Tx
 * Byte 0~1: Packet length excluding hw frame tag
 * Byte 2: Reserved
 * Byte 3: Frame flags, bit 0: last frame indication
 * Byte 4~5: Reserved
 * Byte 6~7: Tail padding length
 * software header - 8 bytes
 * Byte 0: Rx/Tx sequence number
 * Byte 1: 4 MSB Channel number, 4 LSB arbitrary flag
 * Byte 2: Length of next data frame, reserved for Tx
 * Byte 3: Data offset
 * Byte 4: Flow control bits, reserved for Tx
 * Byte 5: Maximum Sequence number allowed by firmware for Tx, N/A for Rx packet
 * Byte 6~7: Reserved
 */

int SendGlomDataPacket(struct SDIO *sdio, struct IOSana2Req **ioList, UBYTE count)
{
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiUnit *unit = WiFiBase->w_Unit;
    ULONG totalLength = 0;

    struct PacketHeaderHW *pktBase = sdio->s_TXBuffer;
    UBYTE *byteBuffer = sdio->s_TXBuffer;

    for (UBYTE i = 0; i < count; i++)
    {
        struct IOSana2Req *io = ioList[i];
        struct Opener *opener = io->ios2_BufferManagement;
        struct PacketHeaderHW *hw = (APTR)(byteBuffer + totalLength);
        struct GlomHeader *gh = (APTR)((UBYTE*)hw + sizeof(struct PacketHeaderHW));
        struct PacketHeaderSW *hdr = (APTR)((UBYTE*)gh + sizeof(struct GlomHeader));
        
        UWORD packetLength = io->ios2_DataLength + sizeof(struct Packet) + sizeof(struct GlomHeader) + 4;

        if ((io->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
        {
            packetLength += 14;
        }

        /* Fill HW header */
        hw->ph_Length = LE16(packetLength);
        hw->ph_ChkSum = ~hw->ph_Length;

        /* Fill out glom header */
        gh->gh_Length = LE16(packetLength - 4);
        gh->gh_ReservedB = 0;
        gh->gh_ReservedW = 0;
        if (i == count - 1) gh->gh_LastItem = 1;
        else gh->gh_LastItem = 0;
        gh->gh_TailPad = LE16((-packetLength) & 3);

        /* Following glom header there is PacketSW header */
        hdr->c_ChannelFlag = SDPCM_DATA_CHANNEL;
        hdr->c_DataOffset = sizeof(struct Packet) + sizeof(struct GlomHeader);
        hdr->c_FlowControl = 0;
        hdr->c_Seq = sdio->s_TXSeq++;
        hdr->c_NextLength = 0;
        hdr->c_MaxSeq = 0;
        hdr->c_Reserved[0] = 0;
        hdr->c_Reserved[1] = 0;

        /* Finally packet data */
        UBYTE *ptr = (UBYTE *)hdr + sizeof(struct PacketHeaderSW);

        /* BDC Header */
        *ptr++ = 0x20;
        *ptr++ = 0;
        *ptr++ = 0;
        *ptr++ = 0;

        if ((io->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
        {
            // Copy destination
            for (int i=0; i < 6; i++) ptr[i] = io->ios2_DstAddr[i];

            // Copy source
            for (int i=0; i < 6; i++) ptr[6 + i] = unit->wu_EtherAddr[i];

            // Copy packet type
            *(UWORD*)&ptr[12] = io->ios2_PacketType;
            ptr+=14;
        }

        if (io->ios2_DataLength != 0)
        {
            // Copy packet contents
            opener->o_TXFunc(ptr, io->ios2_Data, io->ios2_DataLength);
        }
        else
        {
            D(bug("[WiFi] Sending Frame without data, packet type %04lx\n", io->ios2_PacketType));
        }

#if 0   /* EAPOL TX frame dump — debug only; bare bug() would spam the Emu68
           console on every WPA handshake frame even in release builds. */
        if (io->ios2_PacketType == 0x888e)
        {
            UBYTE *ptr = (UBYTE *)hdr + sizeof(struct PacketHeaderSW) + 4;
            ULONG length = packetLength - sizeof(struct Packet) - sizeof(struct GlomHeader) - 4;

            bug("[DATA.OUT] Packet out:\n");
            for (ULONG i=0; i < length; i++)
            {
                if (i % 16 == 0)
                    bug("[DATA.OUT] %04lx: ", i);
                bug(" %02lx", ptr[i]);
                if (i % 16 == 15)
                    bug("\n");
            }
            if (packetLength % 16 != 0) bug("\n");
        }
#endif
        // Increase total length by packet length (aligned)
        totalLength += (packetLength + 3) & ~3;
    }

    pktBase->ph_Length = LE16(totalLength);
    pktBase->ph_ChkSum = ~pktBase->ph_Length;
#if 0
    UBYTE *bdata = (UBYTE*)pktBase;
    for (ULONG i=0; i < totalLength; i++)
    {
        if (i % 16 == 0)
            bug("[GLOM] %04lx:", i);
        bug(" %02lx", bdata[i]);
        if (i % 16 == 15)
            bug("\n");
    }
    if (totalLength % 16 != 0) bug("\n");
#endif
#if 0
    while(1);
#endif
    sdio->SendPKT((UBYTE *)pktBase, totalLength, sdio);

    for (UBYTE i = 0; i < count; i++) {
#ifdef WIFI_MNI
        /* MNI build: these are the driver's synthetic requests, not SANA-II
         * openers' — complete them via cbTxDone (in this receiver task) and
         * return them to the MNI TX pool, instead of ReplyMsg. */
        extern void mni_tx_complete_io(struct IOSana2Req *io);
        mni_tx_complete_io(ioList[i]);
#else
        ReplyMsg(&ioList[i]->ios2_Req.io_Message);
        unit->wu_Stats.PacketsSent++;
#endif
    }

    return 1;
}

int SendDataPacket(struct SDIO *sdio, struct IOSana2Req *io)
{
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiUnit *unit = WiFiBase->w_Unit;
    struct Opener *opener = io->ios2_BufferManagement;

    UWORD totLen = sizeof(struct Packet) + io->ios2_DataLength + 4;
    
    // Raw packet has all data in it, non-raw need to reserve 14 bytes extra
    if ((io->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
    {
        totLen += 14;
    }
    
    struct Packet *p = sdio->s_TXBuffer;
    ULONG *clr = (ULONG*)p;

    *clr++ = 0;
    *clr++ = 0;
    *clr++ = 0;

    p->p_Length = LE16(totLen);
    p->c_ChkSum = ~p->p_Length;
    p->c_ChannelFlag = SDPCM_DATA_CHANNEL;
    p->c_DataOffset = sizeof(struct Packet);
    p->c_FlowControl = 0;
    p->c_Seq = sdio->s_TXSeq++;

    UBYTE *ptr = (UBYTE *)p + p->c_DataOffset;

    // BDC Header
    *ptr++ = 0x20;
    *ptr++ = 0;
    *ptr++ = 0;
    *ptr++ = 0;

    if ((io->ios2_Req.io_Flags & SANA2IOF_RAW) == 0)
    {
        // Copy destination
        for (int i=0; i < 6; i++) ptr[i] = io->ios2_DstAddr[i];
        
        // Copy source
        for (int i=0; i < 6; i++) ptr[6 + i] = io->ios2_SrcAddr[i];

        // Copy packet type
        *(UWORD*)&ptr[12] = io->ios2_PacketType;
        ptr+=14;
    }

    if (io->ios2_DataLength != 0)
    {
        // Copy packet contents
        opener->o_TXFunc(ptr, io->ios2_Data, io->ios2_DataLength);
    }
    else
    {
        D(bug("[WiFi] Sending non-glom Frame without data, packet type %04lx\n", io->ios2_PacketType));
    }
    //PacketDump(sdio, p, "WiFi.OUT");

    sdio->SendPKT((UBYTE*)p, totLen, sdio);
    unit->wu_Stats.PacketsSent++;

    return 1;
}

#ifdef WIFI_MNI
/* Send a fully-composed Ethernet frame (14-byte header + payload) as a single
 * SDPCM *glommed* data packet over SDIO.  The RAW, single-item equivalent of
 * SendGlomDataPacket for the MNI front-end (mni_glue.c), which has no
 * IOSana2Req.
 *
 * CRITICAL: the firmware brings the bus up with txglom enabled (bus:txglom in
 * wifi_bring_up), so the device's data-TX path *always* uses the glommed
 * superframe layout — a single non-glom SDPCM packet (the old SendDataPacket
 * format) is silently DROPPED by the firmware.  That was the DHCP-never-completes
 * bug: TX appeared to succeed (txdone fired) but the frame never hit the air.
 * The byte layout below is identical to SendGlomDataPacket for count==1:
 *
 *   [PacketHeaderHW 4][GlomHeader 8][PacketHeaderSW 8][BDC 4][eth frame ...]
 *
 * packetLength = HW(4)+Glom(8)+SW(8)+BDC(4)+frameLen = frameLen + 24; the outer
 * HW header carries the (4-byte-aligned) totalLength of the whole superframe.
 *
 * S_LOCK protects both the TX sequence counter and the hardware transfer
 * against the receiver task; s_TXBuffer is free here because the MNI build's
 * SANA TX drain is inert (nothing queues to s_SenderPort). */
int SendRawDataPacket(struct SDIO *sdio, const UBYTE *frame, ULONG frameLen)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    UBYTE *base = sdio->s_TXBuffer;
    struct PacketHeaderHW *hw = (struct PacketHeaderHW *)base;
    struct GlomHeader     *gh = (struct GlomHeader *)(base + sizeof(struct PacketHeaderHW));
    struct PacketHeaderSW *sw = (struct PacketHeaderSW *)(base + sizeof(struct PacketHeaderHW)
                                                               + sizeof(struct GlomHeader));
    UBYTE *ptr;
    UWORD packetLength = sizeof(struct PacketHeaderHW) + sizeof(struct GlomHeader)
                       + sizeof(struct PacketHeaderSW) + 4 /* BDC */ + frameLen;
    UWORD totalLength  = (packetLength + 3) & ~3;

    S_LOCK(sdio);

    /* Respect the firmware's SDPCM TX flow-control window.  The device gates on
     * this in its receiver loop; we send directly, so a packet whose seq is past
     * s_MaxTXSeq would be silently dropped by the firmware.  Return 0 (not sent)
     * so the caller can apply backpressure; the window reopens as RX arrives
     * (ProcessPacket updates s_MaxTXSeq from each received packet).  Keep the
     * control reserve free (see TXCTL_CREDITS). */
    if ((UBYTE)(sdio->s_MaxTXSeq - sdio->s_TXSeq) <= TXCTL_CREDITS
#ifdef WIFI_FC_HOLD
        || sdio->s_TxFlowCtl
#endif
       )
    {
        S_UNLOCK(sdio);
        return 0;
    }

    /* Glom item header (single, last item). */
    gh->gh_Length    = LE16(packetLength - sizeof(struct PacketHeaderHW));
    gh->gh_ReservedB = 0;
    gh->gh_ReservedW = 0;
    gh->gh_LastItem  = 1;
    gh->gh_TailPad   = LE16((-packetLength) & 3);

    /* SDPCM software header. c_DataOffset = HW+Glom+SW = start of BDC/data. */
    sw->c_Seq         = sdio->s_TXSeq++;
    sw->c_ChannelFlag = SDPCM_DATA_CHANNEL;
    sw->c_NextLength  = 0;
    sw->c_DataOffset  = sizeof(struct Packet) + sizeof(struct GlomHeader); /* 20 */
    sw->c_FlowControl = 0;
    sw->c_MaxSeq      = 0;
    sw->c_Reserved[0] = 0;
    sw->c_Reserved[1] = 0;

    /* BDC header + the wire frame. */
    ptr = (UBYTE *)sw + sizeof(struct PacketHeaderSW);
    *ptr++ = 0x20; *ptr++ = 0; *ptr++ = 0; *ptr++ = 0;
    CopyMem((APTR)frame, ptr, frameLen);

    /* Outer HW header = whole (aligned) superframe length. */
    hw->ph_Length = LE16(totalLength);
    hw->ph_ChkSum = ~hw->ph_Length;

    sdio->SendPKT(base, totalLength, sdio);
    S_UNLOCK(sdio);
    return 1;
}

/* Send up to 'count' PRE-COMPOSED (RAW) Ethernet frames as ONE glom superframe
 * -> ONE SDIO transaction, exactly like the SANA SendGlomDataPacket path.  The
 * MNI receiver-task pump uses this instead of many single-packet sends: sending
 * one frame at a time in a tight loop hammered the SDIO controller and wedged
 * cmd_int's unbounded inhibit wait under sustained upload.  The caller must have
 * already ensured count <= free TX credits (s_MaxTXSeq - s_TXSeq) and that the
 * frames fit s_TXBuffer (64 KB).  Returns 1 (sent) or 0 (no credits/nothing). */
int SendGlomRawFrames(struct SDIO *sdio, const UBYTE * const *frames,
                      const UWORD *lens, UBYTE count)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    UBYTE *byteBuffer = sdio->s_TXBuffer;
    struct PacketHeaderHW *pktBase = sdio->s_TXBuffer;
    ULONG totalLength = 0;
    UBYTE i;

    if (count == 0)
        return 0;

    S_LOCK(sdio);

    /* One SDPCM sequence number is consumed per glom item; keep the control
     * reserve free (see TXCTL_CREDITS). */
    if ((UBYTE)(sdio->s_MaxTXSeq - sdio->s_TXSeq) < (UWORD)count + TXCTL_CREDITS)
    {
        S_UNLOCK(sdio);
        return 0;
    }

    for (i = 0; i < count; i++)
    {
        struct PacketHeaderHW *hw = (APTR)(byteBuffer + totalLength);
        struct GlomHeader *gh = (APTR)((UBYTE*)hw + sizeof(struct PacketHeaderHW));
        struct PacketHeaderSW *hdr = (APTR)((UBYTE*)gh + sizeof(struct GlomHeader));
        UBYTE *ptr;
        UWORD packetLength = lens[i] + sizeof(struct Packet)
                           + sizeof(struct GlomHeader) + 4;

        hw->ph_Length = LE16(packetLength);
        hw->ph_ChkSum = ~hw->ph_Length;

        gh->gh_Length    = LE16(packetLength - 4);
        gh->gh_ReservedB = 0;
        gh->gh_ReservedW = 0;
        gh->gh_LastItem  = (i == count - 1) ? 1 : 0;
        gh->gh_TailPad   = LE16((-packetLength) & 3);

        hdr->c_ChannelFlag = SDPCM_DATA_CHANNEL;
        hdr->c_DataOffset  = sizeof(struct Packet) + sizeof(struct GlomHeader);
        hdr->c_FlowControl = 0;
        hdr->c_Seq         = sdio->s_TXSeq++;
        hdr->c_NextLength  = 0;
        hdr->c_MaxSeq      = 0;
        hdr->c_Reserved[0] = 0;
        hdr->c_Reserved[1] = 0;

        ptr = (UBYTE *)hdr + sizeof(struct PacketHeaderSW);
        *ptr++ = 0x20; *ptr++ = 0; *ptr++ = 0; *ptr++ = 0;   /* BDC */
        CopyMem((APTR)frames[i], ptr, lens[i]);              /* RAW: eth frame as-is */

        totalLength += (packetLength + 3) & ~3;
    }

    pktBase->ph_Length = LE16(totalLength);
    pktBase->ph_ChkSum = ~pktBase->ph_Length;

    sdio->SendPKT((UBYTE *)pktBase, totalLength, sdio);
    S_UNLOCK(sdio);
    return 1;
}
#endif

#if 0
void NetworkScanner(struct SDIO *sdio)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;

    // Create MessagePort and timer.device IORequest
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *tr = (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest));
    ULONG sigSet;
    ULONG scanDelay = 10;

    if (port == NULL || tr == NULL)
    {
        D(bug("[WiFi.SCAN] Failed to create IO Request\n"));
        if (port != NULL) DeleteMsgPort(port);
        return;
    }

    if (OpenDevice("timer.device", UNIT_VBLANK, &tr->tr_node, 0))
    {
        D(bug("[WiFi.SCAN] Failed to open timer.device\n"));
        DeleteIORequest(&tr->tr_node);
        DeleteMsgPort(port);
        return;
    }

    tr->tr_node.io_Command = TR_ADDREQUEST;
    tr->tr_time.tv_sec = 1;
    tr->tr_time.tv_micro = 0;
    SendIO(&tr->tr_node);

    do {
        sigSet = Wait(SIGBREAKF_CTRL_C | (1 << port->mp_SigBit));
        
        if (sigSet & (1 << port->mp_SigBit))
        {
            if (CheckIO(&tr->tr_node))
            {
                WaitIO(&tr->tr_node);
            }

            // No network is in progress, decrease delay and start scanner
            if (!sdio->s_WiFiBase->w_NetworkScanInProgress)
            {
                if (scanDelay == 10)
                {
                    struct WiFiNetwork *network, *next;
                    ObtainSemaphore(&sdio->s_WiFiBase->w_NetworkListLock);
                    D(bug("[WiFI] Network list from scanner:\n"));
                    ForeachNodeSafe(&sdio->s_WiFiBase->w_NetworkList, network, next)
                    {
                        // If network wasn't available for more than 60 seconds after scan, remove it
                        if (network->wn_LastUpdated++ > 6) {
                            Remove((struct Node*)network);
                            if (network->wn_IE)
                                FreePooled(WiFiBase->w_MemPool, network->wn_IE, network->wn_IELength);
                            FreePooled(WiFiBase->w_MemPool, network, sizeof(struct WiFiNetwork));
                        }
                        else
                        {
                            D(bug("[WiFi]   SSID: '%-32s', BSID: %02lx:%02lx:%02lx:%02lx:%02lx:%02lx, Type: %s, Channel %ld, Spec:%04lx, RSSI: %ld\n",
                                (ULONG)network->wn_SSID, network->wn_BSID[0], network->wn_BSID[1], network->wn_BSID[2],
                                network->wn_BSID[3], network->wn_BSID[4], network->wn_BSID[5], 
                                network->wn_ChannelInfo.ci_Band == BRCMU_CHAN_BAND_2G ? (ULONG)"2.4GHz" : (ULONG)"5GHz",
                                network->wn_ChannelInfo.ci_CHNum, network->wn_ChannelInfo.ci_CHSpec,
                                network->wn_RSSI
                            ));
                        }
                    }
                    ReleaseSemaphore(&sdio->s_WiFiBase->w_NetworkListLock);
                }

                if (scanDelay) scanDelay--;

                if (scanDelay == 0)
                {
                    StartNetworkScan(sdio);
                }
            }
            else
            {
                scanDelay = 10;
            }

            tr->tr_node.io_Command = TR_ADDREQUEST;
            tr->tr_time.tv_sec = 1;
            tr->tr_time.tv_micro = 0;
            SendIO(&tr->tr_node);
        }

    } while(!(sigSet & SIGBREAKF_CTRL_C));

    CloseDevice(&tr->tr_node);
    DeleteIORequest(&tr->tr_node);
    DeleteMsgPort(port);
}
#endif
static const char * const brcmf_fil_errstr[] = {
    "BCME_OK",
    "BCME_ERROR",
    "BCME_BADARG",
    "BCME_BADOPTION",
    "BCME_NOTUP",
    "BCME_NOTDOWN",
    "BCME_NOTAP",
    "BCME_NOTSTA",
    "BCME_BADKEYIDX",
    "BCME_RADIOOFF",
    "BCME_NOTBANDLOCKED",
    "BCME_NOCLK",
    "BCME_BADRATESET",
    "BCME_BADBAND",
    "BCME_BUFTOOSHORT",
    "BCME_BUFTOOLONG",
    "BCME_BUSY",
    "BCME_NOTASSOCIATED",
    "BCME_BADSSIDLEN",
    "BCME_OUTOFRANGECHAN",
    "BCME_BADCHAN",
    "BCME_BADADDR",
    "BCME_NORESOURCE",
    "BCME_UNSUPPORTED",
    "BCME_BADLEN",
    "BCME_NOTREADY",
    "BCME_EPERM",
    "BCME_NOMEM",
    "BCME_ASSOCIATED",
    "BCME_RANGE",
    "BCME_NOTFOUND",
    "BCME_WME_NOT_ENABLED",
    "BCME_TSPEC_NOTFOUND",
    "BCME_ACM_NOTSUPPORTED",
    "BCME_NOT_WME_ASSOCIATION",
    "BCME_SDIO_ERROR",
    "BCME_DONGLE_DOWN",
    "BCME_VERSION",
    "BCME_TXFAIL",
    "BCME_RXFAIL",
    "BCME_NODEVICE",
    "BCME_NMODE_DISABLED",
    "BCME_NONRESIDENT",
    "BCME_SCANREJECT",
    "BCME_USAGE_ERROR",
    "BCME_IOCTL_ERROR",
    "BCME_SERIAL_PORT_ERR",
    "BCME_DISABLED",
    "BCME_DECERR",
    "BCME_ENCERR",
    "BCME_MICERR",
    "BCME_REPLAY",
    "BCME_IE_NOTFOUND",
};

void PacketDump(struct SDIO *sdio, APTR data, char *src)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct Packet *pkt = data;
    ULONG dataLength = LE16(pkt->p_Length);// - sizeof(struct Packet);

    D(bug("[%s] Packet dump: \n", (ULONG)src));
    D(bug("[%s]   Len=%04lx, ChkSum=%04lx\n", (ULONG)src, LE16(pkt->p_Length), LE16(pkt->c_ChkSum)));
    D(bug("[%s]   SEQ=%03ld, CHAN=%ld, NEXT=%ld, DATA=%ld, FLOW=%ld, MAX_SEQ=%ld\n", (ULONG)src, 
                        pkt->c_Seq, pkt->c_ChannelFlag, pkt->c_NextLength, pkt->c_DataOffset, pkt->c_FlowControl, pkt->c_MaxSeq));
    
    data = (APTR)((ULONG)data + pkt->c_DataOffset);

    if (pkt->c_ChannelFlag == 0)
    {
        struct PacketCmd *c = data;
        D(bug("[%s]   CMD=%08lx, FLAGS=%04lx, ID=%04lx, STAT=%08lx\n", (ULONG)src, LE32(c->c_Command), LE16(c->c_Flags),
            LE16(c->c_ID), LE32(c->c_Status)));
    
        if (LE16(c->c_Flags) & BCDC_DCMD_ERROR)
        {
            LONG errCode = LE32(c->c_Status);
            D(bug("[%s]   Command ended with error: %s\n", (ULONG)src, (ULONG)brcmf_fil_errstr[-errCode]));
        }

        data = (APTR)((ULONG)data + sizeof(struct PacketCmd));
        //dataLength -= sizeof(struct PacketCmd);
    }
    
    UBYTE *bdata = (UBYTE*)pkt;

    if (pkt->c_ChannelFlag != 3)
        if (dataLength > 64) dataLength = 64;

    for (ULONG i=0; i < dataLength; i++)
    {
        if (i % 16 == 0)
            bug("[%s]  ", (ULONG)src);
        bug(" %02lx", bdata[i]);
        if (i % 16 == 15)
            bug("\n");
    }
    if (dataLength % 16 != 0) bug("\n");
}

static int int_strlen(const char *c)
{
    int len = 0;
    if (!c) return 0;

    while(*c++) len++;

    return len;
}

int PacketSetVar(struct SDIO *sdio, char *varName, const void *setBuffer, int setSize)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    UBYTE *pkt;
    struct MsgPort *port = CreateMsgPort();
    struct PacketMessage *mpkt;
    ULONG totalLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + sizeof(struct PacketMessage) + setSize;
    ULONG error_code = 0;

    if (sdio->s_GlomEnabled)
        totalLen += 8;

    int varSize = int_strlen(varName) + 1;

    totalLen += varSize;

    mpkt = AllocPooledClear(WiFiBase->w_MemPool, totalLen);
    if (port == NULL || mpkt == NULL)
    {
        /* no free signal left in the calling task, or the pool is exhausted:
           sending anyway would wait on a NULL port */
        TRACE(sdio->s_WiFiBase, "fw cmd: no port/packet (port %lx pkt %lx)", (ULONG)port, (ULONG)mpkt);
        if (mpkt) FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
        if (port) DeleteMsgPort(port);
        return -27;     /* BCME_NOMEM */
    }
    pkt = (APTR)&mpkt->pm_PacketHeader[0];

    mpkt->pm_Message.mn_ReplyPort = port;
    mpkt->pm_Message.mn_Length = totalLen;

    struct PacketHeaderHW *hw = (APTR)&pkt[0];
    struct GlomHeader *gl = (APTR)&pkt[4];
    struct PacketHeaderSW *sw = sdio->s_GlomEnabled ? (APTR)&pkt[12] : (APTR)&pkt[4];
    struct PacketCmd *c = sdio->s_GlomEnabled ? (APTR)&pkt[20] : (APTR)&pkt[12];
    
    mpkt->pm_PacketData = c;
    UWORD totLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + varSize + setSize;
    
    if (sdio->s_GlomEnabled)
    {
        totLen += 8;
        gl->gh_Length = LE16(totLen - sizeof(struct PacketHeaderHW));
        gl->gh_ReservedB = 0;
        gl->gh_LastItem = 1;
        gl->gh_ReservedW = 0;
        gl->gh_TailPad = LE16((-totLen) & 3);
    }

    hw->ph_Length = LE16(totLen);
    hw->ph_ChkSum = ~hw->ph_Length;
    sw->c_DataOffset = sizeof(struct Packet);
    if (sdio->s_GlomEnabled) sw->c_DataOffset += sizeof(struct GlomHeader);
    sw->c_FlowControl = 0;
    sw->c_Seq = sdio->s_TXSeq++;

    c->c_Command = LE32(BRCMF_C_SET_VAR); 
    c->c_Length = LE32(varSize + setSize);
    c->c_Flags = LE16(BCDC_DCMD_SET);
    c->c_ID = LE16(++(sdio->s_CmdID));
    c->c_Status = 0;

    UBYTE *param = (UBYTE*)c + sizeof(struct PacketCmd);
    
    CopyMem(varName, &param[0], varSize);
    CopyMem((APTR)setBuffer, &param[varSize], setSize);

    PutMsg(sdio->s_ReceiverPort, &mpkt->pm_Message);
    WaitPort(port);
    GetMsg(port);

    if (mpkt->pm_TimedOut)
        error_code = (ULONG)FWCMD_TIMEOUT;
    else if (c->c_Flags & LE16(BCDC_DCMD_ERROR))
    {
        error_code = LE32(c->c_Status);
        D(bug("[WiFi] PacketSetVar ended with error. Code: %s", (ULONG)brcmf_fil_errstr[-error_code]));
        TRACE(sdio->s_WiFiBase, "fw setvar %s err %ld", (ULONG)varName, error_code);
    }

    FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
    DeleteMsgPort(port);

    return error_code;
}

void PacketSetVarAsync(struct SDIO *sdio, char *varName, const void *setBuffer, int setSize)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    UBYTE *pkt;
    ULONG totalLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + setSize;

    if (sdio->s_GlomEnabled)
        totalLen += 8;

    int varSize = int_strlen(varName) + 1;

    totalLen += varSize;

    pkt = AllocPooledClear(WiFiBase->w_MemPool, totalLen);
    if (pkt == NULL)
        return;

    struct PacketHeaderHW *hw = (APTR)&pkt[0];
    struct GlomHeader *gl = (APTR)&pkt[4];
    struct PacketHeaderSW *sw = sdio->s_GlomEnabled ? (APTR)&pkt[12] : (APTR)&pkt[4];
    struct PacketCmd *c = sdio->s_GlomEnabled ? (APTR)&pkt[20] : (APTR)&pkt[12];

    if (sdio->s_GlomEnabled)
    {
        gl->gh_Length = LE16(totalLen - sizeof(struct PacketHeaderHW));
        gl->gh_ReservedB = 0;
        gl->gh_LastItem = 1;
        gl->gh_ReservedW = 0;
        gl->gh_TailPad = LE16((-totalLen) & 3);
    }

    hw->ph_Length = LE16(totalLen);
    hw->ph_ChkSum = ~hw->ph_Length;
    sw->c_DataOffset = sizeof(struct Packet);
    if (sdio->s_GlomEnabled) sw->c_DataOffset += sizeof(struct GlomHeader);
    sw->c_FlowControl = 0;
    sw->c_Seq = sdio->s_TXSeq++;

    c->c_Command = LE32(263);
    c->c_Length = LE32(varSize + setSize);
    c->c_Flags = LE16(BCDC_DCMD_SET);
    c->c_ID = LE16(++(sdio->s_CmdID));
    c->c_Status = 0;

    UBYTE *param = (UBYTE*)c + sizeof(struct PacketCmd);
    
    CopyMem(varName, &param[0], varSize);
    CopyMem((APTR)setBuffer, &param[varSize], setSize);

    // Async - fire the packet and forget
    sdio->SendPKT(pkt, totalLen, sdio);

    FreePooled(WiFiBase->w_MemPool, pkt, totalLen);
}

int PacketSetVarInt(struct SDIO *sdio, char *varName, ULONG varValue)
{
    ULONG val = LE32(varValue);
    return PacketSetVar(sdio, varName, &val, 4);
}

void PacketSetVarIntAsync(struct SDIO *sdio, char *varName, ULONG varValue)
{
    ULONG val = LE32(varValue);
    PacketSetVarAsync(sdio, varName, &val, 4);
}

int PacketCmdInt(struct SDIO *sdio, ULONG cmd, ULONG cmdValue)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    UBYTE *pkt;
    struct MsgPort *port = CreateMsgPort();
    struct PacketMessage *mpkt;
    ULONG totalLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + sizeof(struct PacketMessage) + 4;
    ULONG error_code = 0;

    if (sdio->s_GlomEnabled)
        totalLen += 8;

    mpkt = AllocPooledClear(WiFiBase->w_MemPool, totalLen);
    if (port == NULL || mpkt == NULL)
    {
        /* no free signal left in the calling task, or the pool is exhausted:
           sending anyway would wait on a NULL port */
        TRACE(sdio->s_WiFiBase, "fw cmd: no port/packet (port %lx pkt %lx)", (ULONG)port, (ULONG)mpkt);
        if (mpkt) FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
        if (port) DeleteMsgPort(port);
        return -27;     /* BCME_NOMEM */
    }
    pkt = (APTR)&mpkt->pm_PacketHeader[0];

    mpkt->pm_Message.mn_ReplyPort = port;
    mpkt->pm_Message.mn_Length = totalLen;
    
    struct PacketHeaderHW *hw = (APTR)&pkt[0];
    struct GlomHeader *gl = (APTR)&pkt[4];
    struct PacketHeaderSW *sw = sdio->s_GlomEnabled ? (APTR)&pkt[12] : (APTR)&pkt[4];
    struct PacketCmd *c = sdio->s_GlomEnabled ? (APTR)&pkt[20] : (APTR)&pkt[12];

    mpkt->pm_PacketData = c;

    UWORD totLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + 4;
    
    if (sdio->s_GlomEnabled)
    {
        totLen += 8;
        gl->gh_Length = LE16(totLen - sizeof(struct PacketHeaderHW));
        gl->gh_ReservedB = 0;
        gl->gh_LastItem = 1;
        gl->gh_ReservedW = 0;
        gl->gh_TailPad = LE16((-totLen) & 3);
    }

    hw->ph_Length = LE16(totLen);
    hw->ph_ChkSum = ~hw->ph_Length;
    sw->c_DataOffset = sizeof(struct Packet);
    if (sdio->s_GlomEnabled) sw->c_DataOffset += sizeof(struct GlomHeader);
    sw->c_FlowControl = 0;
    sw->c_Seq = sdio->s_TXSeq++;

    c->c_Command = LE32(cmd);
    c->c_Length = LE32(4);
    c->c_Flags = LE16(BCDC_DCMD_SET);
    c->c_ID = LE16(++(sdio->s_CmdID));
    c->c_Status = 0;

    ULONG *param = (APTR)((UBYTE*)c + sizeof(struct PacketCmd));

    *param = LE32(cmdValue);

    PutMsg(sdio->s_ReceiverPort, &mpkt->pm_Message);
    WaitPort(port);
    GetMsg(port);

    if (mpkt->pm_TimedOut)
        error_code = (ULONG)FWCMD_TIMEOUT;
    else if (c->c_Flags & LE16(BCDC_DCMD_ERROR))
    {
        error_code = LE32(c->c_Status);
        D(bug("[WiFi] PacketCmdInt ended with error. Code: %s", (ULONG)brcmf_fil_errstr[-error_code]));
        TRACE(sdio->s_WiFiBase, "fw cmdint %ld err %ld", cmd, error_code);
    }

    FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
    DeleteMsgPort(port);

    return error_code;
}

/* Like PacketCmdInt but carries an arbitrary-length payload instead of a
 * single ULONG.  Needed for commands such as BRCMF_C_SET_WSEC_PMK that take a
 * struct (the wsec PMK).  Synchronous: waits for the firmware's reply. */
int PacketCmd(struct SDIO *sdio, ULONG cmd, const void *cmdBuffer, int cmdSize)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    UBYTE *pkt;
    struct MsgPort *port = CreateMsgPort();
    struct PacketMessage *mpkt;
    ULONG totalLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + sizeof(struct PacketMessage) + cmdSize;
    ULONG error_code = 0;

    if (sdio->s_GlomEnabled)
        totalLen += 8;

    mpkt = AllocPooledClear(WiFiBase->w_MemPool, totalLen);
    if (port == NULL || mpkt == NULL)
    {
        /* no free signal left in the calling task, or the pool is exhausted:
           sending anyway would wait on a NULL port */
        TRACE(sdio->s_WiFiBase, "fw cmd: no port/packet (port %lx pkt %lx)", (ULONG)port, (ULONG)mpkt);
        if (mpkt) FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
        if (port) DeleteMsgPort(port);
        return -27;     /* BCME_NOMEM */
    }
    pkt = (APTR)&mpkt->pm_PacketHeader[0];

    mpkt->pm_Message.mn_ReplyPort = port;
    mpkt->pm_Message.mn_Length = totalLen;

    struct PacketHeaderHW *hw = (APTR)&pkt[0];
    struct GlomHeader *gl = (APTR)&pkt[4];
    struct PacketHeaderSW *sw = sdio->s_GlomEnabled ? (APTR)&pkt[12] : (APTR)&pkt[4];
    struct PacketCmd *c = sdio->s_GlomEnabled ? (APTR)&pkt[20] : (APTR)&pkt[12];

    mpkt->pm_PacketData = c;

    UWORD totLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + cmdSize;

    if (sdio->s_GlomEnabled)
    {
        totLen += 8;
        gl->gh_Length = LE16(totLen - sizeof(struct PacketHeaderHW));
        gl->gh_ReservedB = 0;
        gl->gh_LastItem = 1;
        gl->gh_ReservedW = 0;
        gl->gh_TailPad = LE16((-totLen) & 3);
    }

    hw->ph_Length = LE16(totLen);
    hw->ph_ChkSum = ~hw->ph_Length;
    sw->c_DataOffset = sizeof(struct Packet);
    if (sdio->s_GlomEnabled) sw->c_DataOffset += sizeof(struct GlomHeader);
    sw->c_FlowControl = 0;
    sw->c_Seq = sdio->s_TXSeq++;

    c->c_Command = LE32(cmd);
    c->c_Length = LE32(cmdSize);
    c->c_Flags = LE16(BCDC_DCMD_SET);
    c->c_ID = LE16(++(sdio->s_CmdID));
    c->c_Status = 0;

    UBYTE *param = (APTR)((UBYTE*)c + sizeof(struct PacketCmd));

    if (cmdBuffer != NULL && cmdSize > 0)
        CopyMem((APTR)cmdBuffer, param, cmdSize);

    PutMsg(sdio->s_ReceiverPort, &mpkt->pm_Message);
    WaitPort(port);
    GetMsg(port);

    if (mpkt->pm_TimedOut)
        error_code = (ULONG)FWCMD_TIMEOUT;
    else if (c->c_Flags & LE16(BCDC_DCMD_ERROR))
    {
        error_code = LE32(c->c_Status);
        D(bug("[WiFi] PacketCmd ended with error. Code: %s", (ULONG)brcmf_fil_errstr[-error_code]));
        TRACE(sdio->s_WiFiBase, "fw cmd %ld err %ld", cmd, error_code);
    }

    FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
    DeleteMsgPort(port);

    return error_code;
}

void PacketCmdIntAsync(struct SDIO *sdio, ULONG cmd, ULONG cmdValue)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    UBYTE *pkt;
    ULONG totalLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + 4;

    if (sdio->s_GlomEnabled)
        totalLen += 8;

    pkt = AllocPooledClear(WiFiBase->w_MemPool, totalLen);
    if (pkt == NULL)
        return;
    
    struct PacketHeaderHW *hw = (APTR)&pkt[0];
    struct GlomHeader *gl = (APTR)&pkt[4];
    struct PacketHeaderSW *sw = sdio->s_GlomEnabled ? (APTR)&pkt[12] : (APTR)&pkt[4];
    struct PacketCmd *c = sdio->s_GlomEnabled ? (APTR)&pkt[20] : (APTR)&pkt[12];

    if (sdio->s_GlomEnabled)
    {
        gl->gh_Length = LE16(totalLen - sizeof(struct PacketHeaderHW));
        gl->gh_ReservedB = 0;
        gl->gh_LastItem = 1;
        gl->gh_ReservedW = 0;
        gl->gh_TailPad = LE16((-totalLen) & 3);
    }

    hw->ph_Length = LE16(totalLen);
    hw->ph_ChkSum = ~hw->ph_Length;
    sw->c_DataOffset = sizeof(struct Packet);
    if (sdio->s_GlomEnabled) sw->c_DataOffset += sizeof(struct GlomHeader);
    sw->c_FlowControl = 0;
    sw->c_Seq = sdio->s_TXSeq++;

    c->c_Command = LE32(cmd);
    c->c_Length = LE32(4);
    c->c_Flags = LE16(BCDC_DCMD_SET);
    c->c_ID = LE16(++(sdio->s_CmdID));
    c->c_Status = 0;

    ULONG *param = (APTR)((UBYTE*)c + sizeof(struct PacketCmd));

    // Put command argument into packet
    *param = LE32(cmdValue);

    // Fire packet and forget it
    sdio->SendPKT(pkt, totalLen, sdio);

    FreePooled(WiFiBase->w_MemPool, pkt, totalLen);
}

int PacketCmdIntGet(struct SDIO *sdio, ULONG cmd, ULONG *cmdValue)
{
    ULONG error_code = 2;

    if (cmdValue != NULL)
    {
        struct ExecBase *SysBase = sdio->s_SysBase;
        struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
        UBYTE *pkt;
        struct MsgPort *port = CreateMsgPort();
        struct PacketMessage *mpkt;
        ULONG totalLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + sizeof(struct PacketMessage) + 4;
        error_code = 0;

        if (sdio->s_GlomEnabled)
            totalLen += 8;

        mpkt = AllocPooledClear(WiFiBase->w_MemPool, totalLen);
        if (port == NULL || mpkt == NULL)
        {
            /* no free signal left in the calling task, or the pool is exhausted:
               sending anyway would wait on a NULL port */
            TRACE(sdio->s_WiFiBase, "fw cmd: no port/packet (port %lx pkt %lx)", (ULONG)port, (ULONG)mpkt);
            if (mpkt) FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
            if (port) DeleteMsgPort(port);
            return -27;     /* BCME_NOMEM */
        }
        pkt = (APTR)&mpkt->pm_PacketHeader[0];

        mpkt->pm_Message.mn_ReplyPort = port;
        mpkt->pm_Message.mn_Length = totalLen;
        mpkt->pm_RecvBuffer = cmdValue;
        mpkt->pm_RecvSize = 4;
        
        struct PacketHeaderHW *hw = (APTR)&pkt[0];
        struct GlomHeader *gl = (APTR)&pkt[4];
        struct PacketHeaderSW *sw = sdio->s_GlomEnabled ? (APTR)&pkt[12] : (APTR)&pkt[4];
        struct PacketCmd *c = sdio->s_GlomEnabled ? (APTR)&pkt[20] : (APTR)&pkt[12];

        mpkt->pm_PacketData = c;

        UWORD totLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + 4;
        
        if (sdio->s_GlomEnabled)
        {
            totLen += 8;
            gl->gh_Length = LE16(totLen - sizeof(struct PacketHeaderHW));
            gl->gh_ReservedB = 0;
            gl->gh_LastItem = 1;
            gl->gh_ReservedW = 0;
            gl->gh_TailPad = LE16((-totLen) & 3);
        }

        hw->ph_Length = LE16(totLen);
        hw->ph_ChkSum = ~hw->ph_Length;
        sw->c_DataOffset = sizeof(struct Packet);
        if (sdio->s_GlomEnabled) sw->c_DataOffset += sizeof(struct GlomHeader);
        sw->c_FlowControl = 0;
        sw->c_Seq = sdio->s_TXSeq++;

        c->c_Command = LE32(cmd);
        c->c_Length = LE32(4);
        c->c_Flags = LE16(0);
        c->c_ID = LE16(++(sdio->s_CmdID));
        c->c_Status = 0;

        //PacketDump(sdio, p, "WiFi");

        PutMsg(sdio->s_ReceiverPort, &mpkt->pm_Message);
        WaitPort(port);
        GetMsg(port);

        if (mpkt->pm_TimedOut)
            error_code = (ULONG)FWCMD_TIMEOUT;   /* *cmdValue untouched */
        else if (c->c_Flags & LE16(BCDC_DCMD_ERROR))
        {
            error_code = LE32(c->c_Status);
            D(bug("[WiFi] PacketCmdIntGet ended with error. Code: %s", (ULONG)brcmf_fil_errstr[-error_code]));
            TRACE(sdio->s_WiFiBase, "fw cmdintget %ld err %ld", cmd, error_code);
        }
        else
        {
            *cmdValue = LE32(*cmdValue);
        }

        FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
        DeleteMsgPort(port);
    }

    return error_code;
}

int PacketGetVar(struct SDIO *sdio, char *varName, void *getBuffer, int getSize)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    UBYTE *pkt;
    struct MsgPort *port = CreateMsgPort();
    struct PacketMessage *mpkt;
    ULONG totalLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + sizeof(struct PacketMessage);
    ULONG error_code = 0;

    if (sdio->s_GlomEnabled)
        totalLen += 8;

    int varSize = int_strlen(varName) + 1;

    if (varSize > getSize)
        totalLen += varSize;
    else
        totalLen += getSize;

    mpkt = AllocPooledClear(WiFiBase->w_MemPool, totalLen);
    if (port == NULL || mpkt == NULL)
    {
        /* no free signal left in the calling task, or the pool is exhausted:
           sending anyway would wait on a NULL port */
        TRACE(sdio->s_WiFiBase, "fw cmd: no port/packet (port %lx pkt %lx)", (ULONG)port, (ULONG)mpkt);
        if (mpkt) FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
        if (port) DeleteMsgPort(port);
        return -27;     /* BCME_NOMEM */
    }
    pkt = (APTR)&mpkt->pm_PacketHeader[0];

    mpkt->pm_Message.mn_ReplyPort = port;
    mpkt->pm_Message.mn_Length = totalLen;
    mpkt->pm_RecvBuffer = getBuffer;
    mpkt->pm_RecvSize = getSize;

    struct PacketHeaderHW *hw = (APTR)&pkt[0];
    struct GlomHeader *gl = (APTR)&pkt[4];
    struct PacketHeaderSW *sw = sdio->s_GlomEnabled ? (APTR)&pkt[12] : (APTR)&pkt[4];
    struct PacketCmd *c = sdio->s_GlomEnabled ? (APTR)&pkt[20] : (APTR)&pkt[12];

    mpkt->pm_PacketData = c;

    UWORD max = varSize;
    if (getSize > max) max = getSize;

    UWORD totLen = sizeof(struct Packet) + sizeof(struct PacketCmd) + max;
    
    if (sdio->s_GlomEnabled)
    {
        totLen += 8;
        gl->gh_Length = LE16(totLen - sizeof(struct PacketHeaderHW));
        gl->gh_ReservedB = 0;
        gl->gh_LastItem = 1;
        gl->gh_ReservedW = 0;
        gl->gh_TailPad = LE16((-totLen) & 3);
    }

    hw->ph_Length = LE16(totLen);
    hw->ph_ChkSum = ~hw->ph_Length;
    sw->c_DataOffset = sizeof(struct Packet);
    if (sdio->s_GlomEnabled) sw->c_DataOffset += sizeof(struct GlomHeader);
    sw->c_FlowControl = 0;
    sw->c_Seq = sdio->s_TXSeq++;

    c->c_Command = LE32(262);
    c->c_Length = LE32(max);
    c->c_Flags = LE16(0);
    c->c_ID = LE16(++(sdio->s_CmdID));
    c->c_Status = 0;

    UBYTE *param = (UBYTE*)c + sizeof(struct PacketCmd);
    
    CopyMem(varName, &param[0], varSize);

    PutMsg(sdio->s_ReceiverPort, &mpkt->pm_Message);
    WaitPort(port);
    GetMsg(port);

    if (mpkt->pm_TimedOut)
        error_code = (ULONG)FWCMD_TIMEOUT;
    else if (c->c_Flags & LE16(BCDC_DCMD_ERROR))
    {
        error_code = LE32(c->c_Status);
        D(bug("[WiFi] PacketGetVar ended with error. Code: %s", (ULONG)brcmf_fil_errstr[-error_code]));
        TRACE(sdio->s_WiFiBase, "fw getvar %s err %ld", (ULONG)varName, error_code);
    }

    FreePooled(WiFiBase->w_MemPool, mpkt, totalLen);
    DeleteMsgPort(port);

    return error_code;
}

#define MAX_CHUNK_LEN			1400

#define DLOAD_HANDLER_VER		1	/* Downloader version */
#define DLOAD_FLAG_VER_MASK		0xf000	/* Downloader version mask */
#define DLOAD_FLAG_VER_SHIFT		12	/* Downloader version shift */

#define DL_BEGIN			0x0002
#define DL_END				0x0004

#define DL_TYPE_CLM			2

int PacketUploadCLM(struct SDIO *sdio)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    int rc = 1;

    // Check if there is CLM to be uploaded
    if (sdio->s_Chip->c_CLMBase && sdio->s_Chip->c_CLMSize)
    {
        LONG dataLen = sdio->s_Chip->c_CLMSize;
        ULONG transferred = 0;
        UBYTE *data = sdio->s_Chip->c_CLMBase;
        UWORD flag = DL_BEGIN | (DLOAD_HANDLER_VER << DLOAD_FLAG_VER_SHIFT);

        struct UploadHeader {
            UWORD flag;
            UWORD dload_type;
            ULONG len;
            ULONG crc;
            UBYTE data[];
        };

        struct UploadHeader *upload = AllocPooled(WiFiBase->w_MemPool, sizeof(struct UploadHeader) + MAX_CHUNK_LEN);

        if (upload)
        {
            // Upload CLM in chunks of size MAX_CHUNK_LEN
            do {
                ULONG transferLen; 

                if (dataLen > MAX_CHUNK_LEN) {
                    transferLen = MAX_CHUNK_LEN;
                }
                else {
                    transferLen = dataLen;
                    flag |= DL_END;
                }

                CopyMem(data, &upload->data[0], transferLen);

                upload->flag = LE16(flag);
                upload->dload_type = LE16(DL_TYPE_CLM);
                upload->len = LE32(transferLen);
                upload->crc = 0;

                /* 1.9: a dload chunk is not idempotent (DL_BEGIN/DL_END state
                 * in the firmware): never resend one, stop the upload. */
                if (PacketSetVar(sdio, "clmload", upload, sizeof(struct UploadHeader) + transferLen) == FWCMD_TIMEOUT)
                {
                    rc = FWCMD_TIMEOUT;
                    break;
                }

                transferred += transferLen;
                dataLen -= transferLen;
                data += transferLen;

                flag &= ~DL_BEGIN;
            } while (dataLen > 0);

            FreePooled(WiFiBase->w_MemPool, upload, sizeof(struct UploadHeader) + MAX_CHUNK_LEN);
        }

        //D(bug("[WiFi] CLM upload complete. Getting status\n"));
        //PacketGetVar(sdio, "clmload_status", NULL, 32);
    }
    else
    {
        D(bug("[WiFi] No CLM to upload\n"));
    }

    return rc;
}

void StartNetworkScan(struct IOSana2Req *io)
{
    struct WiFiUnit *unit = (APTR)io->ios2_Req.io_Unit;
    struct WiFiBase *base = unit->wu_Base;
    struct ExecBase *SysBase = base->w_SysBase;
    struct Library *UtilityBase = base->w_UtilityBase;
    struct SDIO *sdio = base->w_SDIO;
    UBYTE *networkName = NULL;
    struct TagItem *tags = io->ios2_StatData;

    /* THis needs to be gone! The paramsv2 layout is known... */
    static const UBYTE params[4+2+2+4+32+6+1+1+4*4+2+2+14*2+32+4] = {
        1,0,0,0,
        1,0,
        0x34,0x12,
        0,0,0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0xff,0xff,0xff,0xff,0xff,0xff,
        2,
        0,
        /* After Tinic Uro's WiFiPi fork (commits 5495b4e, 87c34de): the old
           channel list (1-14 as d11n chanspecs) reads as invalid 160 MHz
           chanspecs on the d11ac 43455; channel_num 0, as brcmfmac sends,
           scans every channel the country allows on both bands.  5 GHz is
           scanned passively until a country is set, and 230 ms of passive
           dwell holds two 102.4 ms beacon intervals instead of one. */
        0xff,0xff,0xff,0xff,                /* nprobes: firmware default */
        0xff,0xff,0xff,0xff,                /* active_time: firmware default */
        230,0,0,0,                          /* passive_time: 230 ms */
        0xff,0xff,0xff,0xff,                /* home_time: firmware default */
        0,0,                                /* channel_num: all */
        0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    };
    UBYTE *data = (UBYTE*)params;
    
    D(bug("[WiFi] StartNetworkScan("));

    /* If tags were passed check if S2INFO_SSID was set */
    if (tags != NULL) {
        networkName = (UBYTE*)GetTagData(S2INFO_SSID, 0, tags);
    }

    if (networkName) D(bug(networkName));
    
    D(bug(")\n"));

    if (networkName)
    {
        ULONG len = _strlen(networkName);
        data = AllocVecPooled(base->w_MemPool, sizeof(params));

        if (len > 32) len = 32;

        CopyMem((const APTR)params, data, sizeof(params));
        
        data[8] = len;
        for (int i=0; i < data[8]; i++)
            data[12 + i] = networkName[i];
    }

    io->ios2_DataLength = 0;
    io->ios2_StatData = NULL;

    /* 1.11: start time and number of this scan for the watchdog and the log,
       set before the request becomes visible as the scan in flight */
    {
        ULONG efreq;
        unit->wu_ScanStartE = ScanClock(base, &efreq);
        unit->wu_ScanTimed = (efreq != 0);      /* no reading, no watchdog for this scan */
    }
    unit->wu_ScanSerial++;
    unit->wu_ScanAnswered = 0;
    unit->wu_ScanCmdID = 0;

    unit->wu_ScanRequest = io;

    /* 1.12: should no longer happen (the receiver loop does not start a
     * scan while a join is out); if it does, it points to a bug. */
    if (base->w_RejoinInFlight || base->w_FirstJoinOut)
        CLOG(base, "Scan %ld started while a connection attempt is in flight.", unit->wu_ScanSerial);

    PacketCmdIntAsync(sdio, BRCMF_C_SET_PASSIVE_SCAN, 0);
    PacketSetVarAsync(sdio, "escan", data, sizeof(params));
    /* the id the "escan" command went out with (PacketSetVarAsync: ++s_CmdID) */
    unit->wu_ScanCmdID = sdio->s_CmdID;
    
    if(networkName)
        FreeVecPooled(base->w_MemPool, data);
}

#if 0
static void StartScannerTask(struct SDIO *sdio)
{
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    struct ExecBase *SysBase = sdio->s_SysBase;
    APTR entry = (APTR)NetworkScanner;
    struct Task *task;
    struct MemList *ml;
    ULONG *stack;

    static const char task_name[] = "WiFiPi Network Scanner";
    D(bug("[WiFi] Starting network scanner\n"));

    // Get all memory we need for the receiver task
    task = AllocMem(sizeof(struct Task), MEMF_PUBLIC | MEMF_CLEAR);
    ml = AllocMem(sizeof(struct MemList) + sizeof(struct MemEntry), MEMF_PUBLIC | MEMF_CLEAR);
    stack = AllocMem(SCANNER_STACKSIZE * sizeof(ULONG), MEMF_PUBLIC | MEMF_CLEAR);

    // Prepare mem list, put task and its stack there
    ml->ml_NumEntries = 2;
    ml->ml_ME[0].me_Un.meu_Addr = task;
    ml->ml_ME[0].me_Length = sizeof(struct Task);

    ml->ml_ME[1].me_Un.meu_Addr = &stack[0];
    ml->ml_ME[1].me_Length = SCANNER_STACKSIZE * sizeof(ULONG);

    // Task's UserData will contain pointer to SDIO
    task->tc_UserData = sdio;

    // Set up stack
    task->tc_SPLower = &stack[0];
    task->tc_SPUpper = &stack[SCANNER_STACKSIZE];

    // Push ThisTask and SDIO on the stack
    stack = (ULONG *)task->tc_SPUpper;
    *--stack = (ULONG)sdio;
    task->tc_SPReg = stack;

    task->tc_Node.ln_Name = (char *)task_name;
    task->tc_Node.ln_Type = NT_TASK;
    task->tc_Node.ln_Pri = SCANNER_PRIORITY;

    NewMinList((struct MinList *)&task->tc_MemEntry);
    AddHead(&task->tc_MemEntry, &ml->ml_Node);

    D(bug("[WiFi] Bringing scanner to life\n"));

    sdio->s_ScannerTask = AddTask(task, entry, NULL);
}
#endif
void StartPacketReceiver(struct SDIO *sdio)
{
    struct ExecBase *SysBase = sdio->s_SysBase;
    APTR entry = (APTR)PacketReceiver;
    struct Task *task;
    struct MemList *ml;
    ULONG *stack;
    static const char task_name[] = "WiFiPi Packet Receiver";

    D(bug("[WiFi] Starting packet receiver task\n"));

    // Get all memory we need for the receiver task
    task = AllocMem(sizeof(struct Task), MEMF_PUBLIC | MEMF_CLEAR);
    ml = AllocMem(sizeof(struct MemList) + sizeof(struct MemEntry), MEMF_PUBLIC | MEMF_CLEAR);
    stack = AllocMem(PACKET_RECV_STACKSIZE * sizeof(ULONG), MEMF_PUBLIC | MEMF_CLEAR);

    // Prepare mem list, put task and its stack there
    ml->ml_NumEntries = 2;
    ml->ml_ME[0].me_Un.meu_Addr = task;
    ml->ml_ME[0].me_Length = sizeof(struct Task);

    ml->ml_ME[1].me_Un.meu_Addr = &stack[0];
    ml->ml_ME[1].me_Length = PACKET_RECV_STACKSIZE * sizeof(ULONG);

    // Task's UserData will contain pointer to SDIO
    task->tc_UserData = sdio;

    // Set up stack
    task->tc_SPLower = &stack[0];
    task->tc_SPUpper = &stack[PACKET_RECV_STACKSIZE];

    // Push ThisTask and SDIO on the stack
    stack = (ULONG *)task->tc_SPUpper;
    *--stack = (ULONG)FindTask(NULL);
    *--stack = (ULONG)sdio;
    task->tc_SPReg = stack;

    task->tc_Node.ln_Name = (char*)task_name;
    task->tc_Node.ln_Type = NT_TASK;
    task->tc_Node.ln_Pri = PACKET_RECV_PRIORITY;

    _NewList((struct MinList *)&task->tc_MemEntry);
    AddHead(&task->tc_MemEntry, &ml->ml_Node);

    D(bug("[WiFi] Bringing packet receiver to life\n"));

    AddTask(task, entry, NULL);
    Wait(SIGBREAKF_CTRL_C);
    TRACE(sdio->s_WiFiBase, "receiver task %lx", (ULONG)sdio->s_ReceiverTask);

    //StartScannerTask(sdio);

    if (sdio->s_ReceiverTask)
        D(bug("[WiFi] Packet receiver up and running\n"));
    else
        D(bug("[WiFi] Packet receiver not started!\n"));

#if 0
    UBYTE s_HWAddr[6];
    PacketGetVar(sdio, "cur_etheraddr", s_HWAddr, 6);

    D(bug("[WiFi] Ethernet addr: %02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n",
        s_HWAddr[0], s_HWAddr[1], s_HWAddr[2],
        s_HWAddr[3], s_HWAddr[4], s_HWAddr[5]));

    ULONG d11Type = 0;
    static const char * const types[]= { "UNKNOWN", "N", "AC" };
    if (0 == PacketCmdIntGet(sdio, BRCMF_C_GET_VERSION, &d11Type))
    {
        D(bug("[WiFi] D11 Version: %s\n", (ULONG)types[d11Type]));
        sdio->s_Chip->c_D11Type = d11Type;
    }

    PacketUploadCLM(sdio);

    PacketSetVarInt(sdio, "assoc_listen", 10);

    if (sdio->s_Chip->c_ChipID == BRCM_CC_43430_CHIP_ID || sdio->s_Chip->c_ChipID == BRCM_CC_4345_CHIP_ID)
    {
        PacketCmdInt(sdio, 0x56, 0);
    }
    else
    {
        PacketCmdInt(sdio, 0x56, 2);
    }

    PacketSetVarInt(sdio, "bus:txglom", 0);
    PacketSetVarInt(sdio, "bcn_timeout", 10);
    PacketSetVarInt(sdio, "assoc_retry_max", 3);

    /* Pepare event mask. Allow only events which are really needed */
    UBYTE ev_mask[(BRCMF_E_LAST + 7) / 8];
    for (int i=0; i < (BRCMF_E_LAST + 7) / 8; i++) ev_mask[i] = 0;

#define EVENT_BIT(mask, i) (mask)[(i) / 8] |= 1 << ((i) % 8)
#define EVENT_BIT_CLEAR(mask, i) (mask)[(i) / 8] &= ~(1 << ((i) % 8))
    EVENT_BIT(ev_mask, BRCMF_E_IF);
    EVENT_BIT(ev_mask, BRCMF_E_LINK);
    EVENT_BIT(ev_mask, BRCMF_E_AUTH);
    EVENT_BIT(ev_mask, BRCMF_E_ASSOC);
    EVENT_BIT(ev_mask, BRCMF_E_DEAUTH);
    EVENT_BIT(ev_mask, BRCMF_E_DISASSOC);
    EVENT_BIT(ev_mask, BRCMF_E_SET_SSID);       /* join result (AP-found?)   */
    EVENT_BIT(ev_mask, BRCMF_E_DEAUTH_IND);     /* AP kicked us (wrong PSK)  */
    EVENT_BIT(ev_mask, BRCMF_E_DISASSOC_IND);   /* AP dropped us             */
    EVENT_BIT(ev_mask, BRCMF_E_PSK_SUP);        /* WPA 4-way handshake       */
    EVENT_BIT(ev_mask, BRCMF_E_ESCAN_RESULT);
    EVENT_BIT_CLEAR(ev_mask, 124);
#undef EVENT_BIT

    PacketSetVar(sdio, "event_msgs", ev_mask, (BRCMF_E_LAST + 7) / 8);

    PacketCmdInt(sdio, BRCMF_C_SET_SCAN_CHANNEL_TIME, 40);
    PacketCmdInt(sdio, BRCMF_C_SET_SCAN_UNASSOC_TIME, 40);
    PacketCmdInt(sdio, BRCMF_C_SET_SCAN_PASSIVE_TIME, 120);

    PacketCmdInt(sdio, BRCMF_C_UP, 0);

    char ver[128];
    for (int i=0; i < 128; i++) ver[i] = 0;
    PacketGetVar(sdio, "ver", ver, 128);

    // Remove \r and \n from version string. Replace first found with 0
    for (int i=0; i < 128; i++) { if (ver[i] == 13 || ver[i] == 10) { ver[i] = 0; break; } }
    D(bug("[WiFi] Firmware version: %s\n", (ULONG)ver));

    PacketSetVarInt(sdio, "roam_off", 1);

    PacketCmdInt(sdio, BRCMF_C_SET_INFRA, 1);
    PacketCmdInt(sdio, BRCMF_C_SET_PROMISC, 0);
    PacketCmdInt(sdio, BRCMF_C_UP, 1);

    StartNetworkScan(sdio);

void delay_us(ULONG us, struct WiFiBase *WiFiBase)
{
    /* 1.14: elapsed time instead of an end value.  The old form (wait for the
     * wrap when "end" overflowed, then wait until the counter passed "end")
     * waited one full counter period, 71 min 35 s, when the task was held off
     * while the 32-bit 1 MHz counter passed "end" and wrapped between two
     * reads.  The unsigned difference is right across the wrap. */
    ULONG start = WiFi_Now(WiFiBase);

    while ((ULONG)(WiFi_Now(WiFiBase) - start) < us) asm volatile("nop");
}
delay_us(5000000, sdio->s_WiFiBase);

    ObtainSemaphore(&sdio->s_WiFiBase->w_NetworkListLock);
    struct WiFiNetwork *network;
    UBYTE found = 0;
    ForeachNode(&sdio->s_WiFiBase->w_NetworkList, network)
    {
        if (_strncmp("pistorm", network->wn_SSID, 32) == 0)
        {
            found = 1;
            Connect(sdio, network);
        }
    }
    ReleaseSemaphore(&sdio->s_WiFiBase->w_NetworkListLock);

    if (!found)
    {
        Connect(sdio, NULL);
    }
#endif
#if 0

delay_us(5000000, sdio->s_WiFiBase);
    PacketCmdInt(sdio, 49, 0);
    PacketSetVar(sdio, "escan", params, sizeof(params));


delay_us(5000000, sdio->s_WiFiBase);
    PacketCmdInt(sdio, 49, 0);
    PacketSetVar(sdio, "escan", params, sizeof(params));
#endif

#if 0

    UBYTE pkt[256];
    for (int i=0; i < 256; i++) pkt[i] = 0;
    struct Packet *p = (struct Packet *)&pkt[0];
    struct PacketCmd *c = (struct PacketCmd *)&pkt[12];
    char cmd[] = "cur_etheraddr";
    

    p->p_Length = LE16(12 + 16 + 32); //sizeof(cmd));
    p->c_ChkSum = ~p->p_Length;
    p->c_DataOffset = sizeof(struct Packet);
    p->c_FlowControl = 0;
    p->c_Seq = 0;
    c->c_Command = LE32(262);   // GetVar
    c->c_Length = LE32(32); //sizeof(cmd));     // Length
    c->c_Flags = 0;
    c->c_ID = LE16(1);
    c->c_Status = 0;
    
    CopyMem(cmd, &pkt[sizeof(struct Packet) + sizeof(struct PacketCmd)], sizeof(cmd));
    D(bug("[WiFi] Packet: \n"));
    for (int i=0; i < LE16(p->p_Length); i++)
    {
        if (i % 16 == 0)
            bug("[WiFi]  ");
        bug(" %02lx", pkt[i]);
        if (i % 16 == 15)
            bug("\n");
    }
    if (LE16(p->p_Length) % 16 != 0) bug("\n");

    sdio->SendPKT(pkt, LE16(p->p_Length), sdio);

#endif

#if 0

    for (int i=0; i < 256; i++) pkt[i] = 0;
    p->p_Length = LE16(12 + 16 + 4);
    p->c_ChkSum = ~p->p_Length;
    p->c_DataOffset = sizeof(struct Packet);
    p->c_FlowControl = 0;
    p->c_Seq = 1;
    c->c_Command = LE32(49);   // GetVar
    c->c_Length = LE32(4);     // Length
    c->c_Flags = LE16(2);
    c->c_ID = LE16(2);
    c->c_Status = 0;

    pkt[sizeof(struct Packet) + sizeof(struct PacketCmd)] = 0;
    pkt[sizeof(struct Packet) + sizeof(struct PacketCmd)+1] = 0;
    pkt[sizeof(struct Packet) + sizeof(struct PacketCmd)+2] = 0;
    pkt[sizeof(struct Packet) + sizeof(struct PacketCmd)+3] = 0;

    D(bug("[WiFi] Packet: \n"));
    for (int i=0; i < LE16(p->p_Length); i++)
    {
        if (i % 16 == 0)
            bug("[WiFi]  ");
        bug(" %02lx", pkt[i]);
        if (i % 16 == 15)
            bug("\n");
    }
    if (LE16(p->p_Length) % 16 != 0) bug("\n");

    sdio->SendPKT(pkt, LE16(p->p_Length), sdio);

    for (int i=0; i < 256; i++) pkt[i] = 0;

    p->p_Length = LE16(12 + 16 + sizeof(cmd2) + sizeof(params));
    p->c_ChkSum = ~p->p_Length;
    p->c_DataOffset = sizeof(struct Packet);
    p->c_FlowControl = 0;
    p->c_Seq = 2;
    c->c_Command = LE32(263);   // SetVar
    c->c_Length = LE32(sizeof(cmd2) + sizeof(params));     // Length
    c->c_Flags = LE16(2);
    c->c_ID = LE16(3);
    c->c_Status = 0;
    
    CopyMem(cmd2, &pkt[sizeof(struct Packet) + sizeof(struct PacketCmd)], sizeof(cmd2));
    CopyMem(params, &pkt[sizeof(struct Packet) + sizeof(struct PacketCmd) + sizeof(cmd2)], sizeof(params));
    
    D(bug("[WiFi] Packet: \n"));
    for (int i=0; i < LE16(p->p_Length); i++)
    {
        if (i % 16 == 0)
            bug("[WiFi]  ");
        bug(" %02lx", pkt[i]);
        if (i % 16 == 15)
            bug("\n");
    }
    if (LE16(p->p_Length) % 16 != 0) bug("\n");

    sdio->SendPKT(pkt, LE16(p->p_Length), sdio);

    #endif
}
