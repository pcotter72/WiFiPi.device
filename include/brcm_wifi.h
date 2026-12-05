#ifndef _BRCM_WIFI_H
#define _BRCM_WIFI_H

#include <exec/types.h>

/* Enumerate crypto algorithms */
#define CRYPTO_ALGO_OFF                 0
#define CRYPTO_ALGO_WEP1                1
#define CRYPTO_ALGO_TKIP                2
#define CRYPTO_ALGO_WEP128              3
#define CRYPTO_ALGO_AES_CCM             4
#define CRYPTO_ALGO_AES_RESERVED1       5
#define CRYPTO_ALGO_AES_RESERVED2       6
#define CRYPTO_ALGO_NALG                7

/* wireless security bitvec */

#define WEP_ENABLED             0x0001
#define TKIP_ENABLED            0x0002
#define AES_ENABLED             0x0004
#define WSEC_SWFLAG             0x0008
/* to go into transition mode without setting wep */
#define SES_OW_ENABLED          0x0040
/* MFP */
#define MFP_CAPABLE             0x0200
#define MFP_REQUIRED            0x0400

/* WPA authentication mode bitvec */
#define WPA_AUTH_DISABLED       0x0000  /* Legacy (i.e., non-WPA) */
#define WPA_AUTH_NONE           0x0001  /* none (IBSS) */
#define WPA_AUTH_UNSPECIFIED    0x0002  /* over 802.1x */
#define WPA_AUTH_PSK            0x0004  /* Pre-shared key */
#define WPA_AUTH_RESERVED1      0x0008
#define WPA_AUTH_RESERVED2      0x0010

#define WPA2_AUTH_RESERVED1     0x0020
#define WPA2_AUTH_UNSPECIFIED   0x0040  /* over 802.1x */
#define WPA2_AUTH_PSK           0x0080  /* Pre-shared key */
#define WPA2_AUTH_RESERVED3     0x0200
#define WPA2_AUTH_RESERVED4     0x0400
#define WPA2_AUTH_RESERVED5     0x0800
#define WPA2_AUTH_1X_SHA256     0x1000  /* 1X with SHA256 key derivation */
#define WPA2_AUTH_FT            0x4000  /* Fast BSS Transition */
#define WPA2_AUTH_PSK_SHA256    0x8000  /* PSK with SHA256 key derivation */

#define WPA3_AUTH_SAE_PSK       0x40000 /* SAE with 4-way handshake */

struct bwfm_wsec_key {
    uint32_t k_Index;
    uint32_t k_Length;
    uint8_t  k_Data[32];
    uint32_t PAD[18];
    uint32_t k_Algo;
    uint32_t k_Flags;
    uint32_t PAD[3];
    uint32_t k_IV;
    uint32_t PAD;
    struct {
        uint32_t riv_High;
        uint16_t riv_Low;
        uint16_t PAD;
    }       k_RXIV;
    uint32_t PAD[2];
    uint8_t  k_EA[6];
    uint16_t PAD;
};

#define WSEC_PRIMARY_KEY    0x0002

/* PMK / passphrase delivered to BRCMF_C_SET_WSEC_PMK (cmd 268).  With the
 * PASSPHRASE flag the firmware derives the PMK itself (PBKDF2) and runs the
 * internal supplicant -- no host EAPOL needed. */
#define BWFM_WSEC_MAX_PSK_LEN   32
#define BWFM_WSEC_PASSPHRASE    (1 << 0)
struct bwfm_wsec_pmk {
    uint16_t key_len;
    uint16_t flags;
    uint8_t  key[2 * BWFM_WSEC_MAX_PSK_LEN + 1];
};

/* Argument for the "country" iovar.  cc_abbrev / cc_ccode hold the ISO code
 * ("DE", "GB", "US", "00"=world); cc_rev = -1 lets the firmware choose the
 * default regulatory revision.  Must be set after the CLM blob is uploaded. */
#define BRCMF_COUNTRY_BUF_SZ    4
struct brcmf_fil_country_le {
    char    cc_abbrev[BRCMF_COUNTRY_BUF_SZ];
    int32_t cc_rev;
    char    cc_ccode[BRCMF_COUNTRY_BUF_SZ];
};

#endif /* _BRCM_WIFI_H */
