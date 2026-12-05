/* SPDX-License-Identifier: MPL-2.0
 *
 * wifipi.mni scan result entry — returned by the private LVO -150
 * (mni_21_scan), which lets a companion tool scan for nearby networks WHILE
 * the MNI driver is online and owns the chip (the SANA wifipi.device can't be
 * cold-opened then without a second, conflicting chip init).
 *
 * Flat, fixed-size, APPEND-ONLY: never reorder or remove fields, only grow at
 * the end, so old tools keep working against a newer driver.
 */
#ifndef WIFIPI_MNI_SCAN_H
#define WIFIPI_MNI_SCAN_H

#include <exec/types.h>

struct WiFiPiMNIScanEntry {
    char  se_SSID[34];      /* NUL-terminated (<=32 chars + NUL + 1 pad)      */
    WORD  se_Signal;        /* RSSI in dBm                                    */
    UWORD se_Channel;       /* primary channel number                        */
    UWORD se_Band;          /* 0 = 2.4 GHz, 1 = 5 GHz                         */
    UBYTE se_BSSID[6];      /* AP MAC                                         */
    /* --- append future fields below (keep the struct even-sized) ---------- */
};

#define WIFIPI_MNI_SCAN_ENTRY_SIZE (sizeof(struct WiFiPiMNIScanEntry))

#endif /* WIFIPI_MNI_SCAN_H */
