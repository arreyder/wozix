/* b59ref.h -- C versions of the assembly helpers in b59asm.s (A2-890).
 *
 * The host builds (pdos_test) use these as the helpers; the 65C02 build links
 * the assembly, and test/asm_test.c runs both under mos-sim and compares them.
 * B59_NAME lets the test give the references other names. */
#ifndef B59REF_H
#define B59REF_H

#include <stdint.h>

#ifndef B59_NAME
#define B59_NAME(n) n
#endif

/* the offset of the first entry at first, first+32, ... below end that is in
 * use and called name (nlen bytes, then a NUL unless it is all 30), or -1 */
static int B59_NAME(mx_dirfind)(const uint8_t *zone, unsigned first, unsigned end,
                                const uint8_t *name, uint8_t nlen)
{
    unsigned off, i;

    if (nlen > 30)
        return -1;
    for (off = first; off < end; off += 32) {
        const uint8_t *e = zone + off;

        if (!(e[0] | e[1]))
            continue;
        for (i = 0; i < nlen && e[2 + i] == name[i]; ++i)
            ;
        if (i < nlen)
            continue;
        if (nlen < 30 && e[2 + nlen])
            continue;
        return (int)off;
    }
    return -1;
}

/* src up to its NUL or 30 characters into dst, NUL-terminated; the length */
static uint8_t B59_NAME(mx_namecpy)(char *dst, const uint8_t *src)
{
    uint8_t n = 0;

    while (n < 30 && src[n]) {
        dst[n] = (char)src[n];
        ++n;
    }
    dst[n] = 0;
    return n;
}

#endif
