/* cross_sizes.c — A2-1875: exact ARM (ILP32) object sizes for the SRAM
 * audit.  Compiled by scripts/check-wpu-cross.sh with the same Cortex-M33
 * flags as the firmware; arm-none-eabi-nm reads the array sizes back, so
 * the numbers are the real target struct sizes (not a host approximation).
 */
#include "wpu_rp2350_bridge.h"
#include "wpu_usb_cdc.h"

const unsigned char wpu_probe_usb_cdc[sizeof(wpu_usb_cdc_t)];
const unsigned char wpu_probe_bridge[sizeof(wpu_bridge_t)];
const unsigned char wpu_probe_proto[sizeof(wpu_proto_t)];
