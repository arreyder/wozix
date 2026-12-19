#include <stdio.h>

extern unsigned char failures;
unsigned char observed;
extern int seed0(int);
extern int seed3(int);

int main(void)
{
    static const unsigned inputs[] = {
        0, 1, 2, 42, 0x7f, 0x80, 0xff, 0x100, 0x101, 0x102,
        0x12a, 0x7fff, 0x8000, 0xff00, 0xffff,
    };
    unsigned char out[sizeof(inputs) / sizeof(*inputs) * 8];
    unsigned i, seed, pos = 0;
    for (i = 0; i < sizeof(inputs) / sizeof(*inputs); ++i) {
        for (seed = 0; seed < 2; ++seed) {
            unsigned result;
            failures = 0;
            observed = 0;
            result = seed == 0 ? seed0((int)inputs[i]) : seed3((int)inputs[i]);
            out[pos++] = (unsigned char)result;
            out[pos++] = (unsigned char)(result >> 8);
            out[pos++] = failures;
            out[pos++] = observed;
        }
    }
    return fwrite(out, 1, sizeof(out), stdout) != sizeof(out);
}
