#ifndef MAUX_NET_WINDOW_H
#define MAUX_NET_WINDOW_H
/* Deliberate opt-in. Any invalid value keeps the caller's current setting. */
static int net_window_parse(const char *s)
{
    if (!s || s[0] < '1' || s[0] > '8' || s[1]) return 0;
    return s[0] - '0';
}
#endif
