/* tusb_config.h — A2-1875: minimal TinyUSB device config for the
 * standalone Pico 2 WH USB CDC firmware (pico/main_cdc.c).
 *
 * Only the device CDC class is enabled; the module runtime never uses USB
 * beyond the framed byte stream.  The .uf2 path is bench bring-up and stays
 * behind WPU-PICO-SKIP until the owner provisions the pinned Pico SDK, so
 * these values are deliberately small and standard; adjust to the pinned
 * SDK's tinyusb if it ever disagrees.
 */
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#define CFG_TUSB_MCU OPT_MCU_RP2040 /* the RP2350 shares the RP2040 port */
#define CFG_TUSB_OS OPT_OS_PICO
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

#define CFG_TUD_ENABLED 1
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED

#define CFG_TUD_CDC 1
#define CFG_TUD_CDC_RX_BUFSIZE 256
#define CFG_TUD_CDC_TX_BUFSIZE 256
#define CFG_TUD_CDC_EP_BUFSIZE 64

#endif /* _TUSB_CONFIG_H_ */
