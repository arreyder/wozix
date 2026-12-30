/* wpu_crc.c — CRC-16/CCITT-FALSE used by the WPU frame layer.
 *
 * Bitwise on purpose: no tables to keep in flash, deterministic across the
 * host and the RP2350, and it matches the CRC the maux slot recognizer
 * already uses for card ROM pages (apps/maux/lsslot_core.h).
 */
#include "wpu_bsp.h"

uint16_t wpu_crc16_update(uint16_t crc, const uint8_t *p, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        int bit;

        crc ^= (uint16_t)((uint16_t)p[i] << 8);
        for (bit = 0; bit < 8; bit++) {
            if (crc & 0x8000u)
                crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021u);
            else
                crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint16_t wpu_crc16(const uint8_t *p, size_t n)
{
    return wpu_crc16_update(0xFFFFu, p, n);
}
