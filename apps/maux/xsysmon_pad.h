#ifndef XSYSMON_PAD_H
#define XSYSMON_PAD_H
#include <stddef.h>
#include <string.h>
/* The graph window fits 48 fixed-width cells at x=8. */
#define XSYSMON_RATE_COLS 48
static void xsysmon_pad_rate(char *s, size_t cap)
{
    size_t n = strlen(s);
    while (n < XSYSMON_RATE_COLS && n + 1 < cap) s[n++] = ' ';
    s[n] = 0;
}
#endif
