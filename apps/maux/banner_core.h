/* banner_core.h -- 5x7 banner font and renderer (A2-670).
 *
 * Pure C, no allocation: the glyph table is 5 column bytes per character
 * (bit 0 is the top pixel) and the renderer writes the banner lines the
 * tool prints. Generated once and committed, so the tool needs no font file.
 */
#ifndef BANNER_CORE_H
#define BANNER_CORE_H

#include <string.h>

#define BN_GLYPH_W 5
#define BN_GLYPH_H 7
#define BN_SPACING 1
#define BN_MAX_GLYPHS 40

struct bn_glyph { char ch; unsigned char col[BN_GLYPH_W]; };

static const struct bn_glyph bn_font[] = {
    { 'A', { 0x7E, 0x09, 0x09, 0x09, 0x7E } },   /* A */
    { 'B', { 0x7F, 0x49, 0x49, 0x49, 0x36 } },   /* B */
    { 'C', { 0x3E, 0x41, 0x41, 0x41, 0x22 } },   /* C */
    { 'D', { 0x7F, 0x41, 0x41, 0x41, 0x3E } },   /* D */
    { 'E', { 0x7F, 0x49, 0x49, 0x49, 0x41 } },   /* E */
    { 'F', { 0x7F, 0x09, 0x09, 0x09, 0x01 } },   /* F */
    { 'G', { 0x3E, 0x41, 0x49, 0x49, 0x7A } },   /* G */
    { 'H', { 0x7F, 0x08, 0x08, 0x08, 0x7F } },   /* H */
    { 'I', { 0x00, 0x41, 0x7F, 0x41, 0x00 } },   /* I */
    { 'J', { 0x20, 0x40, 0x41, 0x3F, 0x01 } },   /* J */
    { 'K', { 0x7F, 0x08, 0x14, 0x22, 0x41 } },   /* K */
    { 'L', { 0x7F, 0x40, 0x40, 0x40, 0x40 } },   /* L */
    { 'M', { 0x7F, 0x02, 0x0C, 0x02, 0x7F } },   /* M */
    { 'N', { 0x7F, 0x02, 0x04, 0x08, 0x7F } },   /* N */
    { 'O', { 0x3E, 0x41, 0x41, 0x41, 0x3E } },   /* O */
    { 'P', { 0x7F, 0x09, 0x09, 0x09, 0x06 } },   /* P */
    { 'Q', { 0x3E, 0x41, 0x51, 0x21, 0x5E } },   /* Q */
    { 'R', { 0x7F, 0x09, 0x19, 0x29, 0x46 } },   /* R */
    { 'S', { 0x46, 0x49, 0x49, 0x49, 0x31 } },   /* S */
    { 'T', { 0x01, 0x01, 0x7F, 0x01, 0x01 } },   /* T */
    { 'U', { 0x3F, 0x40, 0x40, 0x40, 0x3F } },   /* U */
    { 'V', { 0x1F, 0x20, 0x40, 0x20, 0x1F } },   /* V */
    { 'W', { 0x7F, 0x20, 0x18, 0x20, 0x7F } },   /* W */
    { 'X', { 0x63, 0x14, 0x08, 0x14, 0x63 } },   /* X */
    { 'Y', { 0x03, 0x04, 0x78, 0x04, 0x03 } },   /* Y */
    { 'Z', { 0x61, 0x51, 0x49, 0x45, 0x43 } },   /* Z */
    { '0', { 0x3E, 0x51, 0x49, 0x45, 0x3E } },   /* 0 */
    { '1', { 0x00, 0x42, 0x7F, 0x40, 0x00 } },   /* 1 */
    { '2', { 0x42, 0x61, 0x51, 0x49, 0x46 } },   /* 2 */
    { '3', { 0x21, 0x41, 0x45, 0x4B, 0x31 } },   /* 3 */
    { '4', { 0x18, 0x14, 0x12, 0x7F, 0x10 } },   /* 4 */
    { '5', { 0x27, 0x45, 0x45, 0x45, 0x39 } },   /* 5 */
    { '6', { 0x3C, 0x4A, 0x49, 0x49, 0x30 } },   /* 6 */
    { '7', { 0x01, 0x71, 0x09, 0x05, 0x03 } },   /* 7 */
    { '8', { 0x36, 0x49, 0x49, 0x49, 0x36 } },   /* 8 */
    { '9', { 0x06, 0x49, 0x49, 0x29, 0x1E } },   /* 9 */
    { '\0', { 0x00, 0x00, 0x00, 0x00, 0x00 } },   /* space */
    { '-', { 0x08, 0x08, 0x08, 0x08, 0x08 } },   /* minus */
    { '.', { 0x00, 0x60, 0x60, 0x00, 0x00 } },   /* dot */
    { '!', { 0x00, 0x00, 0x5F, 0x00, 0x00 } },   /* bang */
    { '?', { 0x02, 0x01, 0x59, 0x09, 0x06 } },   /* quest */
};
#define BN_FONT_N (int)(sizeof bn_font / sizeof bn_font[0])

/* Look up one character (case-folded); NULL when it is not in the font. */
static const struct bn_glyph *bn_lookup(char c)
{
    int i;
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 'a' + 'A');
    for (i = 0; i < BN_FONT_N; i++)
        if (bn_font[i].ch == c)
            return &bn_font[i];
    for (i = 0; i < BN_FONT_N; i++)
        if (bn_font[i].ch == '?')
            return &bn_font[i];
    return 0;
}

/* Glyphs in s, up to BN_MAX_GLYPHS (0 for an empty string). */
static int bn_count(const char *s)
{
    int n = 0;
    if (!s)
        return 0;
    for (; *s && n < BN_MAX_GLYPHS; s++)
        n++;
    return n;
}

/* Columns one banner line needs for s, or -1 when it cannot fit cols. */
static int bn_width(const char *s, int cols)
{
    int n = bn_count(s);
    int w = n > 0 ? n * (BN_GLYPH_W + BN_SPACING) - BN_SPACING : 0;
    if (cols > 0 && w > cols)
        return -1;
    return w;
}

/* Render line `row` (0..BN_GLYPH_H-1) of the banner for s into out (cap bytes).
 * Returns the stored length, or -1 when it does not fit. */
static int bn_line(const char *s, int row, char *out, int cap)
{
    int n = bn_count(s), i, at = 0;
    if (cap < 2)
        return -1;
    if (row < 0 || row >= BN_GLYPH_H)
        return -1;
    out[0] = '\0';
    for (i = 0; i < n; i++) {
        const struct bn_glyph *g = bn_lookup(s[i]);
        int c;
        if (!g) {
            if (at + 1 < cap)
                out[at++] = ' ';
            if (i + 1 < n && at + 1 < cap)
                out[at++] = ' ';
            continue;
        }
        for (c = 0; c < BN_GLYPH_W; c++) {
            if (at + 1 >= cap)
                return -1;
            out[at++] = (g->col[c] & (1 << row)) ? '#' : ' ';
        }
        if (i + 1 < n && at + 1 < cap)
            out[at++] = ' ';
    }
    out[at] = '\0';
    return at;
}

/* How many banner lines print (always BN_GLYPH_H for a non-empty string). */
#define BN_LINES(s) (bn_count(s) > 0 ? BN_GLYPH_H : 0)

#endif /* BANNER_CORE_H */

