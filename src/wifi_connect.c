/* SPDX-License-Identifier: MPL-2.0
 *
 * Association via the firmware's INTERNAL WPA supplicant.
 *
 * Extracted from unit.c so it can be shared by BOTH front-ends:
 *   - the SANA-II device (unit.c S2_CONFIGINTERFACE / scan auto-join)
 *   - the MNI driver (wifipi.mni online seam)
 * It is pure transport logic (iovars over SDIO) with no SANA-II or MNI
 * coupling, hence safe to compile into either build.  Prototype: packet.h.
 */

#include <clib/alib_protos.h>
#include <exec/types.h>

#if defined(__INTELLISENSE__)
#include <clib/exec_protos.h>
#else
#include <proto/exec.h>
#endif

#include "wifipi.h"
#include "packet.h"
#include "brcm.h"
#include "brcm_wifi.h"

#ifdef WIFI_QUIET
#define D(x) do { if (0) { x; } } while (0)   /* compiled out, no logging */
#else
#define D(x) x
#endif

/* If 's' is exactly 64 hex digits (a pre-computed PMK), decode it into the
 * 32-byte 'out' and return 1; otherwise return 0 (treat as a passphrase). */
static int psk_hex_to_pmk(const UBYTE *s, UBYTE *out)
{
    int i;
    for (i = 0; i < 64; i++)
    {
        UBYTE c = s[i];
        int v;
        if (c == 0)                       return 0;   /* shorter than 64 */
        else if (c >= '0' && c <= '9')    v = c - '0';
        else if (c >= 'a' && c <= 'f')    v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')    v = c - 'A' + 10;
        else                              return 0;   /* not hex */
        if (i & 1) out[i >> 1] |= (UBYTE)v;
        else       out[i >> 1]  = (UBYTE)(v << 4);
    }
    return (s[64] == 0);                              /* must be exactly 64 */
}

/* Associate using the firmware's INTERNAL supplicant (no external
 * WirelessManager / host EAPOL).  Security parameters come from the parsed
 * prefs in WiFiBase->w_NetworkConfig; the SSID (+ optional BSSID) comes from
 * 'network'.  For WPA-PSK we hand the firmware the passphrase and let it derive
 * the PMK (PBKDF2) and run the 4-way handshake itself.  Returns 1 on issue. */
int Connect(struct SDIO *sdio, struct WiFiNetwork *network)
{
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;
    struct NetworkConfig *nc = &WiFiBase->w_NetworkConfig;
    struct ExtJoinParams join;
    ULONG ssidLen;
    int i;

    if (network == NULL)
    {
        D(bug("[WiFi.0] Connect: no network supplied\n"));
        return 0;
    }

    ssidLen = network->wn_SSIDLength;
    if (ssidLen > 32)
        ssidLen = 32;

    D(bug("[WiFi.0] Connect: SSID='%s' key_mgmt=%ld\n",
        (ULONG)network->wn_SSID, (ULONG)nc->nc_KeyMgmt));

    CLOG(WiFiBase, "Connecting to \"%s\" (%s)...", (ULONG)network->wn_SSID,
         (ULONG)(nc->nc_KeyMgmt == NC_KEYMGMT_WPA_PSK ? "WPA/WPA2 password"
                                                       : "open network, no password"));

    if (nc->nc_KeyMgmt == NC_KEYMGMT_WPA_PSK && nc->nc_PSK != NULL)
    {
        struct bwfm_wsec_pmk pmk;
        UBYTE rawpmk[32];
        ULONG pskLen = _strlen(nc->nc_PSK);
        int rc;

        _bzero(&pmk, sizeof(pmk));

        if (psk_hex_to_pmk(nc->nc_PSK, rawpmk))
        {
            /* psk=<64 hex>: a pre-computed 32-byte PMK, used directly (no
             * PASSPHRASE flag -> firmware skips PBKDF2). */
            pmk.key_len = LE16(32);
            pmk.flags   = 0;
            CopyMem(rawpmk, pmk.key, 32);
            D(bug("[WiFi.0] Connect: using 32-byte hex PMK\n"));
        }
        else if (pskLen >= 8 && pskLen <= 63)
        {
            /* psk="passphrase": hand it over and let the firmware derive the
             * PMK (PBKDF2) itself. */
            pmk.key_len = LE16(pskLen);
            pmk.flags   = LE16(BWFM_WSEC_PASSPHRASE);
            CopyMem(nc->nc_PSK, pmk.key, pskLen);
            D(bug("[WiFi.0] Connect: using %ld-char passphrase\n", pskLen));
        }
        else
        {
            D(bug("[WiFi.0] Connect: PSK invalid (need 8..63 ASCII or 64 hex)\n"));
            CLOG(WiFiBase, "Cannot connect: the saved password must be 8-63 "
                           "characters, or a 64-character hex key.");
            return 0;
        }

        /* Let the firmware run the supplicant / 4-way handshake. */
        rc = PacketSetVarInt(sdio, "sup_wpa", 1);
        D(bug("[WiFi.0] Connect: sup_wpa=1 rc=%ld\n", (ULONG)rc));

        rc = PacketCmd(sdio, BRCMF_C_SET_WSEC_PMK, &pmk, sizeof(pmk));
        D(bug("[WiFi.0] Connect: SET_WSEC_PMK rc=%ld\n", (ULONG)rc));

        PacketSetVarInt(sdio, "auth", 0);               /* OPEN auth for WPA */
        PacketSetVarInt(sdio, "wsec", AES_ENABLED);     /* CCMP */
        PacketSetVarInt(sdio, "mfp", BRCMF_MFP_NONE);
        rc = PacketSetVarInt(sdio, "wpa_auth", WPA2_AUTH_PSK);
        D(bug("[WiFi.0] Connect: wpa_auth=WPA2_PSK rc=%ld\n", (ULONG)rc));
    }
    else
    {
        /* Open network. */
        PacketSetVarInt(sdio, "sup_wpa", 0);
        PacketSetVarInt(sdio, "auth", 0);
        PacketSetVarInt(sdio, "wsec", 0);
        PacketSetVarInt(sdio, "mfp", BRCMF_MFP_NONE);
        PacketSetVarInt(sdio, "wpa_auth", WPA_AUTH_DISABLED);
    }

    /* Build the extended-join request: SSID + wildcard scan + the network's
     * BSSID (broadcast => any AP with this SSID), all channels. */
    _bzero(&join, sizeof(join));
    join.ej_SSID.ssid_Length = LE32(ssidLen);
    CopyMem(network->wn_SSID, join.ej_SSID.ssid_Value, ssidLen);

    join.ej_Scan.js_ScanYype    = -1;
    join.ej_Scan.js_NProbes     = LE32(-1);
    join.ej_Scan.js_ActiveTime  = LE32(-1);
    join.ej_Scan.js_PassiveTime = LE32(-1);
    join.ej_Scan.js_HomeTime    = LE32(-1);

    for (i = 0; i < 6; i++)
        join.ej_Assoc.ap_BSSID[i] = network->wn_BSID[i];
    join.ej_Assoc.ap_ChanspecNum = 0;
    join.ej_Assoc.ap_ChanSpecList[0] = 0;

    /* Save the join for the auto-rejoin and (re)arm it: a post-connect AP
     * kick (e.g. deauth reason 2 from a stale AP-side session) is then
     * retried from the receiver loop without user action. */
    /* 1.12: all of it under Forbid - the receiver task (pri 5) may preempt
     * a caller below it (MNI: Miami's task) and must see old or new state. */
    Forbid();
    CopyMem(&join, &WiFiBase->w_RejoinParams, sizeof(struct ExtJoinParams));
    WiFiBase->w_RejoinValid    = 1;
    WiFiBase->w_RejoinIntent   = 1;
    WiFiBase->w_RejoinBlocked  = 0;
    WiFiBase->w_RejoinPending  = 0;
    WiFiBase->w_RejoinAttempts = 0;
    WiFiBase->w_RejoinInFlight = 0;
    WiFiBase->w_RejoinMisses   = 0;
    WiFiBase->w_SupKeyed       = 0;
    WiFiBase->w_JoinDone       = 0;
    WiFiBase->w_ConnectReported = 0;
    /* 1.12: the result of this join decides whether it is retried
     * (packet.c, E_SET_SSID); the receiver loop times it out like a retry. */
    WiFiBase->w_AuthRejected   = 0;
    WiFiBase->w_AuthFails      = 0;
    WiFiBase->w_RejoinFast     = 0;
    WiFiBase->w_LinkSeen       = 0;
    WiFiBase->w_FirstJoinTimeValid = 0;
    WiFiBase->w_OnlineKick     = 0;
    WiFiBase->w_FirstJoinOut   = 1;
    Permit();

    D(bug("[WiFi.0] Connect: issuing join\n"));
#ifdef WIFI_INJECT_FIRSTJOIN
    /* TEST only (1.12, build.py --inject-firstjoin): the first join of each
     * Connect() asks for a network name with '~' appended, which does not
     * exist, so it fails as the 06.12.2026 first join did (there: refused
     * authentication; here: not found - the same E_SET_SSID branch).  The
     * saved join (w_RejoinParams) is the real one: a retry connects. */
    {
        struct ExtJoinParams bad;
        CopyMem(&join, &bad, sizeof(struct ExtJoinParams));
        if (ssidLen < 32)
        {
            bad.ej_SSID.ssid_Value[ssidLen] = '~';
            bad.ej_SSID.ssid_Length = LE32(ssidLen + 1);
        }
        else
            bad.ej_SSID.ssid_Value[31] ^= 0x01;
        CLOG(WiFiBase, "TEST: first join sent with a wrong network name.");
        PacketSetVar(sdio, "join", &bad, sizeof(struct ExtJoinParams));
        return 1;
    }
#endif
    PacketSetVar(sdio, "join", &join, sizeof(struct ExtJoinParams));

    return 1;
}

/* Full radio bring-up: program the firmware (CLM upload, regulatory country,
 * event mask, scan params, glom, internal supplicant) and, if a network is
 * configured in the parsed prefs, issue the join.  Shared by the SANA-II device
 * (S2_CONFIGINTERFACE) and the MNI driver (online seam).  Operates on
 * sdio/WiFiBase only; the caller handles the station address and its own
 * online bookkeeping.  Prototype: packet.h. */
/* Bring-up and the firmware-command timeout (1.9, 31.10.2026).  A command
 * whose answer never comes now returns FWCMD_TIMEOUT instead of hanging.
 * Bring-up resends such a command up to BU_RETRIES times (all of them are
 * plain settings, safe to send twice; the CLM upload is not and gets no
 * retry) and logs every timeout in the connection log.  Once BU_MAX_TIMEOUTS
 * attempts have timed out in this bring-up the firmware is taken as gone: the
 * remaining commands and the join are skipped (logged), so the caller is
 * back after at most BU_MAX_TIMEOUTS x 2.5 s = 15 s of waiting, inside the
 * 90 s / 120 s windows of the restart harness. */
#define BU_RETRIES       2
#define BU_MAX_TIMEOUTS  6

struct BringUp {
    UWORD bu_Timeouts;      /* timed-out attempts in this bring-up */
    UWORD bu_Skipped;       /* commands not sent once the firmware was gone */
    UBYTE bu_Dead;
};

static int bu_after(struct WiFiBase *WiFiBase, struct BringUp *bu,
                    CONST_STRPTR what, int rc, int tries)
{
    if (rc == FWCMD_TIMEOUT)
        CLOG(WiFiBase, "Bring-up: '%s' unanswered, %ld tries", (ULONG)what, (ULONG)tries);
    else if (tries > 1)
        CLOG(WiFiBase, "Bring-up: '%s' answered on try %ld (rc %ld)", (ULONG)what,
             (ULONG)tries, (ULONG)rc);
    if (!bu->bu_Dead && bu->bu_Timeouts >= BU_MAX_TIMEOUTS)
    {
        bu->bu_Dead = 1;
        CLOG(WiFiBase, "Bring-up: firmware stopped answering (%ld timeouts), rest skipped",
             (ULONG)bu->bu_Timeouts);
    }
    return rc;
}

/* `call' is evaluated again for each attempt. */
#define BU_CALL(what, retries, call) ({                                  \
    int _rc = FWCMD_TIMEOUT, _tries = 0;                                 \
    if (bu.bu_Dead)                                                      \
        bu.bu_Skipped++;                                                 \
    else                                                                 \
    {                                                                    \
        for (;;)                                                         \
        {                                                                \
            _rc = (call);                                                \
            _tries++;                                                    \
            if (_rc != FWCMD_TIMEOUT)                                    \
                break;                                                   \
            if (++bu.bu_Timeouts >= BU_MAX_TIMEOUTS || _tries > (retries)) \
                break;                                                   \
        }                                                                \
        _rc = bu_after(WiFiBase, &bu, (CONST_STRPTR)(what), _rc, _tries); \
    }                                                                    \
    _rc; })
#define BU(what, call)   BU_CALL(what, BU_RETRIES, call)

void wifi_bring_up(struct SDIO *sdio)
{
    struct WiFiBase *WiFiBase = sdio->s_WiFiBase;
    struct ExecBase *SysBase = WiFiBase->w_SysBase;

    struct BringUp bu = { 0, 0, 0 };
    ULONG d11Type = 0;
    static const char * const types[]= { "UNKNOWN", "N", "AC" };
    TRACE(WiFiBase, "bring_up start glom %ld", (ULONG)sdio->s_GlomEnabled);
    if (0 == BU("GET_VERSION", PacketCmdIntGet(sdio, BRCMF_C_GET_VERSION, &d11Type)))
    {
        D(bug("[WiFi] D11 Version: %s\n", (ULONG)types[d11Type]));
        sdio->s_Chip->c_D11Type = d11Type;
    }

    BU_CALL("clmload", 0, PacketUploadCLM(sdio));

    /* Apply the regulatory domain if the user configured one (country=XX in
     * the prefs).  Empty => keep the firmware/NVRAM default. Must follow the
     * CLM upload and precede BRCMF_C_UP. */
    if (WiFiBase->w_NetworkConfig.nc_Country[0] != 0)
    {
        struct brcmf_fil_country_le cc;
        int rc;

        _bzero(&cc, sizeof(cc));
        CopyMem(WiFiBase->w_NetworkConfig.nc_Country, cc.cc_abbrev,
                sizeof(WiFiBase->w_NetworkConfig.nc_Country) - 1);
        CopyMem(WiFiBase->w_NetworkConfig.nc_Country, cc.cc_ccode,
                sizeof(WiFiBase->w_NetworkConfig.nc_Country) - 1);
        cc.cc_rev = LE32(-1);

        rc = BU("country", PacketSetVar(sdio, "country", &cc, sizeof(cc)));
        D(bug("[WiFi.0] country='%s' rc=%ld\n",
            (ULONG)WiFiBase->w_NetworkConfig.nc_Country, (ULONG)rc));

        /* rc=0 only means the SET was accepted -- the firmware silently falls
         * back to a default ccode if the CLM has no regulatory data for the
         * requested country.  Read it back to confirm what actually took. */
        {
            struct brcmf_fil_country_le rb;
            _bzero(&rb, sizeof(rb));
            BU("country?", PacketGetVar(sdio, "country", &rb, sizeof(rb)));
            D(bug("[WiFi.0] country readback: ccode='%s' rev=%ld%s\n",
                (ULONG)rb.cc_ccode, (LONG)LE32(rb.cc_rev),
                (_strncmp(WiFiBase->w_NetworkConfig.nc_Country,
                          (CONST_STRPTR)rb.cc_ccode, 2) == 0)
                    ? (ULONG)"" : (ULONG)"  <-- DIFFERS from requested (CLM fallback)"));
        }
    }

    BU("assoc_listen", PacketSetVarInt(sdio, "assoc_listen", 10));

    struct JoinPrefParams jpp[2];
    jpp[0].jp_Type = JOIN_PREF_RSSI_DELTA;
    jpp[0].jp_Len = 2;
    jpp[0].jp_RSSIGain = 8;
    jpp[0].jp_Band = 1; // 1 - 5GHz, 2 - 2.4GHz, 3 - all, 0 - Auto select

    jpp[1].jp_Type = JOIN_PREF_RSSI;
    jpp[1].jp_Len = 0;
    jpp[1].jp_RSSIGain = 0;
    jpp[1].jp_Band = 0;

    BU("join_pref", PacketSetVar(sdio, "join_pref", jpp, sizeof(jpp)));

    /* 5 GHz channel width (1.10, 02.11.2026): 20 MHz by default, 40 or 80 MHz
     * via ENV:CAOSwifi/Width5G (read in wifi_load_prefs).  Measured 01./02.11.
     * on an A1200 (CM4) and an A2000 (Pi 3A+), 5 GHz ch 36-48 with an 80 MHz
     * AP, A-B-A blocks: upload 80 MHz 0.4-1.8 MB/s, 40 MHz 3.3 (CM4) but 0.8
     * (Pi 3A+), 20 MHz 2.7 on both; 2.4 GHz 5.0-5.7 on the CM4.  Downloads were
     * not hit.  "bw_cap" = {band WLC_BAND_5G = 1, cap: 1 = 20 MHz, 3 = 20/40,
     * 7 = 20/40/80} as two LE32 (brcmfmac cfg80211.c); refused with
     * BCME_NOTDOWN while the radio is up (27.10.2026), so the radio is taken
     * down first - BRCMF_C_UP below brings it back.  80 MHz sends nothing, as
     * 1.9 did.  Chip ID 43430 (Pi 3B, Zero W; the Zero 2 W's 43436 reports the
     * same ID, see the firmware matrix in init.c) has no 5 GHz band: skipped. */
    if (sdio->s_Chip->c_ChipID != BRCM_CC_43430_CHIP_ID)
    {
        UBYTE width = WiFiBase->w_Width5G ? WiFiBase->w_Width5G : 20;

        if (width == 80)
        {
            CLOG(WiFiBase, "5 GHz channel width: up to 80 MHz (%s)",
                 (ULONG)(WiFiBase->w_Width5GFromEnv ? "ENV:CAOSwifi/Width5G" : "default"));
        }
        else
        {
            ULONG bwcap[2];
            int rcbw;

            BU("DOWN", PacketCmdInt(sdio, BRCMF_C_DOWN, 0));
            bwcap[0] = LE32(1);
            bwcap[1] = LE32(width == 40 ? 3 : 1);
            rcbw = BU("bw_cap", PacketSetVar(sdio, "bw_cap", bwcap, sizeof(bwcap)));
            CLOG(WiFiBase, "5 GHz channel width: up to %ld MHz (%s), rc %ld", (ULONG)width,
                 (ULONG)(WiFiBase->w_Width5GFromEnv ? "ENV:CAOSwifi/Width5G" : "default"),
                 (ULONG)rcbw);
        }
    }

    if (sdio->s_Chip->c_ChipID == BRCM_CC_43430_CHIP_ID || sdio->s_Chip->c_ChipID == BRCM_CC_4345_CHIP_ID)
    {
        BU("cmd 0x56", PacketCmdInt(sdio, 0x56, 0));
    }
    else
    {
        BU("cmd 0x56", PacketCmdInt(sdio, 0x56, 2));
    }

    BU("bus:txglom", PacketSetVarInt(sdio, "bus:txglom", 1));
    BU("bus:txglomalign", PacketSetVarInt(sdio, "bus:txglomalign", 4));
    {
        /* The 30.10 hang was here: the answer to bus:rxglom never arrived.
         * MEASURED 31.10.2026 (build.py --inject-drop: the first rxglom
         * answer thrown away, A2000, 11 of 11 runs): once the firmware has
         * taken rxglom=1 it ignores every control frame sent WITHOUT glom
         * framing - the plain resends and all later commands timed out.  So
         * an unanswered rxglom is resent with glom framing first; plain
         * framing again only if that is not answered either (the case where
         * the first rxglom never reached the firmware).  Glom framing stays
         * on whenever a glom-framed resend is answered. */
        int rxg = BU_CALL("bus:rxglom", 0, PacketSetVarInt(sdio, "bus:rxglom", 1));
        if (rxg == 0)
            sdio->s_GlomEnabled = TRUE;
        else if (rxg == FWCMD_TIMEOUT && !bu.bu_Dead)
        {
            CLOG(WiFiBase, "Bring-up: bus:rxglom unanswered, resending with glom framing", 0);
            sdio->s_GlomEnabled = TRUE;
            rxg = BU_CALL("bus:rxglom glom", 1, PacketSetVarInt(sdio, "bus:rxglom", 1));
            if (rxg != FWCMD_TIMEOUT)
                CLOG(WiFiBase, "Bring-up: bus:rxglom answered with glom framing (rc %ld)", (ULONG)rxg);
            else if (!bu.bu_Dead)
            {
                sdio->s_GlomEnabled = FALSE;
                CLOG(WiFiBase, "Bring-up: no answer with glom framing either, plain again", 0);
                rxg = BU_CALL("bus:rxglom plain", 1, PacketSetVarInt(sdio, "bus:rxglom", 1));
                if (rxg == 0)
                    sdio->s_GlomEnabled = TRUE;
            }
        }
    }
    BU("bcn_timeout", PacketSetVarInt(sdio, "bcn_timeout", 10));
    BU("assoc_retry_max", PacketSetVarInt(sdio, "assoc_retry_max", 3));

    /* Prepare event mask. Allow only events which are really needed */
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
    EVENT_BIT(ev_mask, BRCMF_E_REASSOC);
    EVENT_BIT(ev_mask, BRCMF_E_SET_SSID);       /* join result (AP-found?)  */
    EVENT_BIT(ev_mask, BRCMF_E_DEAUTH_IND);     /* AP kicked us (wrong PSK) */
    EVENT_BIT(ev_mask, BRCMF_E_DISASSOC_IND);   /* AP dropped us            */
    EVENT_BIT(ev_mask, BRCMF_E_PSK_SUP);        /* WPA 4-way handshake      */
    EVENT_BIT(ev_mask, BRCMF_E_ESCAN_RESULT);
    EVENT_BIT_CLEAR(ev_mask, 124);
#undef EVENT_BIT
#undef EVENT_BIT_CLEAR

    BU("event_msgs", PacketSetVar(sdio, "event_msgs", ev_mask, (BRCMF_E_LAST + 7) / 8));

    BU("SCAN_CHANNEL_TIME", PacketCmdInt(sdio, BRCMF_C_SET_SCAN_CHANNEL_TIME, 40));
    BU("SCAN_UNASSOC_TIME", PacketCmdInt(sdio, BRCMF_C_SET_SCAN_UNASSOC_TIME, 40));
    BU("SCAN_PASSIVE_TIME", PacketCmdInt(sdio, BRCMF_C_SET_SCAN_PASSIVE_TIME, 120));

    BU("UP 0", PacketCmdInt(sdio, BRCMF_C_UP, 0));

    char ver[128];
    for (int i=0; i < 128; i++) ver[i] = 0;
    BU("ver", PacketGetVar(sdio, "ver", ver, 128));

    // Remove \r and \n from version string. Replace first found with 0
    for (int i=0; i < 128; i++) { if (ver[i] == 13 || ver[i] == 10) { ver[i] = 0; break; } }
    D(bug("[WiFi.0] Firmware version: %s\n", (ULONG)ver));

    BU("roam_off", PacketSetVarInt(sdio, "roam_off", 1));

#ifdef WIFI_NO_AUTOJOIN
    /* Diagnostic build (build.py --wm): upstream behaviour.  WPA is left to an
     * external WirelessManager (host EAPOL + S2_SETKEY), no self-join below. */
    BU("sup_wpa", PacketSetVarInt(sdio, "sup_wpa", 0));
#else
    /* Enable the firmware's internal WPA supplicant when a PSK network is
     * configured, so no external WirelessManager / host EAPOL is needed. */
    BU("sup_wpa", PacketSetVarInt(sdio, "sup_wpa",
        (WiFiBase->w_NetworkConfig.nc_KeyMgmt == NC_KEYMGMT_WPA_PSK) ? 1 : 0));
#endif

    BU("SET_INFRA", PacketCmdInt(sdio, BRCMF_C_SET_INFRA, 1));
    BU("SET_AP", PacketCmdInt(sdio, BRCMF_C_SET_AP, 0));
    BU("SET_PROMISC", PacketCmdInt(sdio, BRCMF_C_SET_PROMISC, 0));
    BU("UP 1", PacketCmdInt(sdio, BRCMF_C_UP, 1));

    if (bu.bu_Dead)
    {
        CLOG(WiFiBase, "Bring-up: %ld commands and the join skipped", (ULONG)bu.bu_Skipped);
        return;
    }

    // If a network is configured (open or WPA-PSK), attempt to connect using
    // the firmware's internal supplicant.
#ifndef WIFI_NO_AUTOJOIN
    if (WiFiBase->w_NetworkConfig.nc_SSID &&
        (WiFiBase->w_NetworkConfig.nc_Open ||
         WiFiBase->w_NetworkConfig.nc_KeyMgmt == NC_KEYMGMT_WPA_PSK))
    {
        struct WiFiNetwork *network = AllocVecPooledClear(WiFiBase->w_MemPool, sizeof(struct WiFiNetwork));
        ULONG ssidLen = _strlen(WiFiBase->w_NetworkConfig.nc_SSID);
        if (ssidLen > 32) ssidLen = 32;            /* wn_SSID is [33] */
        network->wn_SSIDLength = ssidLen;
        CopyMem(WiFiBase->w_NetworkConfig.nc_SSID, network->wn_SSID, ssidLen);
        for (int i=0; i < 6; i++) network->wn_BSID[i] = 0xff;

        Connect(sdio, network);

        FreeVecPooled(WiFiBase->w_MemPool, network);
    }
#endif

    D(bug("[WiFi.0] Interface is up\n"));
}
