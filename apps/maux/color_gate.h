/* color_gate.h -- shared --color gate for lsx/rgrep (A2-1470).
 * Pure helpers (no I/O): the caller passes isatty(1), TERM and NO_COLOR
 * presence, so host tests can drive every branch. `auto` (the default)
 * is on only for a remote ANSI/VT100-class terminal: a tty whose TERM
 * names an ANSI/VT100/xterm-family terminal, with NO_COLOR unset. The
 * local monochrome 80-col console has no such TERM, so it stays clean.
 * `always` is an explicit user request and wins (documented divergence
 * from the NO_COLOR convention); `never` always wins off. */
#ifndef COLOR_GATE_H
#define COLOR_GATE_H
#include <string.h>

#define COLOR_AUTO 0
#define COLOR_ALWAYS 1
#define COLOR_NEVER 2

/* Parse the value after --color(=...): NULL/"" means auto (GNU --color
 * with no value). Returns -1 on an unknown value. */
static int color_gate_parse(const char *v)
{
    if (!v || !*v || !strcmp(v, "auto"))
        return COLOR_AUTO;
    if (!strcmp(v, "always") || !strcmp(v, "yes") || !strcmp(v, "force"))
        return COLOR_ALWAYS;
    if (!strcmp(v, "never") || !strcmp(v, "no") || !strcmp(v, "none"))
        return COLOR_NEVER;
    return -1;
}

/* Is TERM an ANSI/VT100/xterm-family terminal name? */
static int color_gate_term_ansi(const char *term)
{
    static const char *const pats[] = {
        "ansi", "vt100", "vt102", "vt220", "vt320", "vt52",
        "xterm", "screen", "tmux", "linux", "cygwin", "rxvt",
        "st-", "alacritty", "kitty", 0
    };
    int i;
    if (!term || !*term)
        return 0;
    for (i = 0; pats[i]; i++)
        if (strstr(term, pats[i]))
            return 1;
    return 0;
}

/* Resolve a mode: `tty` is isatty(1), `no_color` is NO_COLOR presence.
 * A2-1569: unused in host test TUs that include this header without a
 * caller; the attribute has no codegen effect. cc65 has no __GNUC__ and
 * rejects __attribute__, so only spell it out for GNUC compilers. */
#ifdef __GNUC__
#define COLOR_GATE_UNUSED __attribute__((unused))
#else
#define COLOR_GATE_UNUSED
#endif
static COLOR_GATE_UNUSED int color_gate_on(int mode, int tty, const char *term, int no_color)
{
    if (mode == COLOR_NEVER)
        return 0;
    if (mode == COLOR_ALWAYS)
        return 1;
    return tty && !no_color && color_gate_term_ansi(term);
}
#endif
