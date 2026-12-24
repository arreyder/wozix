/* fake busctrl: records the priority word main() programs (A2-3643). */
#ifndef FAKE_BUSCTRL_H
#define FAKE_BUSCTRL_H

#include <stdint.h>

typedef struct {
    volatile uint32_t priority;
} fake_busctrl_t;

extern fake_busctrl_t fake_busctrl;
#define busctrl_hw (&fake_busctrl)
#define BUSCTRL_BUS_PRIORITY_PROC1_BITS 0x00000010u

#endif
