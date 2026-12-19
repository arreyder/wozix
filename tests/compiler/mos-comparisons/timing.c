#include <stdint.h>
#include <stdio.h>

extern unsigned char failures, observed;
extern int seed0(int);
extern int seed3(int);
unsigned char observed;

static uint32_t cycles(void)
{
    volatile uint8_t *const tick = (volatile uint8_t *)0xFFF0;
    return (uint32_t)tick[0] | ((uint32_t)tick[1] << 8) |
           ((uint32_t)tick[2] << 16) | ((uint32_t)tick[3] << 24);
}

int main(void)
{
    unsigned i, sum = 0;
    uint32_t start = cycles();
    for (i = 0; i < 128; ++i) {
        // All configurations execute the right paths for these input pairs.
        sum += seed0(0);
        sum += seed0(1);
        sum += seed3(256);
    }
    printf("%lu %u %u %u\n", (unsigned long)(cycles() - start),
           sum, failures, observed);
    return 0;
}
