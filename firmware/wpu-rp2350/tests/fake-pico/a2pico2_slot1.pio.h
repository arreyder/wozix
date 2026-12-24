/* Stand-in for the pioasm output (host wrapper test only). */
#include "fake_pico.h"
static const pio_program_t wpu_addr_program, wpu_read_program, wpu_write_program;
#define FAKE_PROG(n) \
    static inline pio_sm_config n##_program_get_default_config(uint o) \
    { pio_sm_config c = {0}; (void)o; return c; } \
    static inline void n##_program_set_config(pio_sm_config *c) { (void)c; }
FAKE_PROG(wpu_addr)
FAKE_PROG(wpu_read)
FAKE_PROG(wpu_write)
