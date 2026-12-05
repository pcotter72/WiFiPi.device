/* SPDX-License-Identifier: MPL-2.0
 *
 * wifipi.mni statistics snapshot — served via the private LVO -144 call and
 * read by a companion tool (like genet-mni-stats).  APPEND-ONLY: never reorder
 * or remove fields, so old tools keep working against a grown struct.
 */
#ifndef WIFIPI_MNI_STATS_H
#define WIFIPI_MNI_STATS_H

#include <exec/types.h>

struct WiFiPiMNIStats {
    ULONG gms_Length;       /* sizeof(struct WiFiPiMNIStats) at fill time     */

    ULONG gms_TxPackets;
    ULONG gms_TxBytes;
    ULONG gms_RxPackets;
    ULONG gms_RxBytes;
    ULONG gms_TxErrors;
    ULONG gms_RxErrors;
    ULONG gms_RxDropped;    /* no buffer / ethertype-filtered                 */

    UBYTE gms_Mac[6];
    UBYTE gms_Connected;    /* associated to AP                               */
    UBYTE gms_Online;       /* hardware up                                    */

    WORD  gms_RSSI;         /* dBm, when connected                            */
    WORD  gms_Channel;
    WORD  gms_Noise;        /* dBm, when connected (for signal-quality calc)   */
    /* --- append future fields below; bump gms_Length producers accordingly - */
};

/* Minimum length a caller must provide (the pre-extension baseline). */
#define WIFIPI_MNI_STATS_BASELEN  (sizeof(struct WiFiPiMNIStats))

#endif /* WIFIPI_MNI_STATS_H */
