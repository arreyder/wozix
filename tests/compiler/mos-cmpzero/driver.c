/* The guest writes observations. A host oracle decides whether they pass. */
extern unsigned char failures;
unsigned char observed;

#ifdef __CC65__
extern int check(int ok);
#define seed0 check
#define seed3 check
void observe(void) { ++observed; }
#else
extern int seed0(int ok);
extern int seed3(int ok);
#endif

enum { RESULT_SIZE = 32 };

#ifdef SIMULATED
#include <stdio.h>
static unsigned char buffer[RESULT_SIZE];
static volatile unsigned char *const result = buffer;
#else
static volatile unsigned char *const result = (volatile unsigned char *)0x0300;
#define MARK (*(volatile unsigned char *)0x037C)
#endif

#define SAMPLE(at, invoke, value) do {                          \
    failures = 0;                                              \
    observed = 0;                                              \
    returned = (unsigned)invoke(value);                         \
    result[(at)] = (unsigned char)returned;                     \
    result[(at) + 1] = (unsigned char)(returned >> 8);           \
    result[(at) + 2] = failures;                                \
    result[(at) + 3] = observed;                                \
} while (0)

int main(void)
{
    unsigned returned;
    result[0] = 'A'; result[1] = '2'; result[2] = 'L'; result[3] = 'B';
    result[4] = 1; result[5] = 0; result[6] = 0;
#ifdef __CC65__
    result[7] = 2;
#else
    result[7] = 3;
#endif
#ifndef SIMULATED
    MARK = 151;
#endif
    SAMPLE(8, seed0, 0);
    SAMPLE(12, seed3, 0);
    SAMPLE(16, seed0, 1);
    SAMPLE(20, seed3, 1);
    SAMPLE(24, seed0, 256);
    SAMPLE(28, seed3, 256);
    result[4] = 2;
#ifdef SIMULATED
    fwrite(buffer, 1, sizeof buffer, stdout);
#else
    MARK = 152;
#endif
    return 0;
}
