/* Static QR code that opens the local web UI over the SoftAP. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const char qr_ap_url[];
extern const int qr_ap_size;
extern const int qr_ap_stride;
extern const uint8_t qr_ap_bits[];

#ifdef __cplusplus
}
#endif
