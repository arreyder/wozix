#ifndef A2XTERM_CORE_H
#define A2XTERM_CORE_H
#include <string.h>
#include <stdint.h>
#define XT_COLS 80
#define XT_ROWS 24
struct xt_grid {
    char cells[XT_ROWS][XT_COLS];
    char history[XT_ROWS][XT_COLS];
    unsigned char x,y,state,param[2],which,head,count,view,top;
};
static void xt_init(struct xt_grid *g) {
    memset(g,0,sizeof *g); memset(g->cells,' ',sizeof g->cells);
}
static unsigned xt_slot(const struct xt_grid *g, unsigned y) {
    unsigned slot = g->top + y;
    return slot < XT_ROWS ? slot : slot - XT_ROWS;
}
static void xt_scroll(struct xt_grid *g) {
    char *line = g->cells[g->top];
    memcpy(g->history[g->head],line,XT_COLS);
    if (++g->head == XT_ROWS) g->head=0;
    if (g->count<XT_ROWS) ++g->count;
    memset(line,' ',XT_COLS);
    if (++g->top == XT_ROWS) g->top=0;
}
static const char *xt_line(const struct xt_grid *g,unsigned y) {
    unsigned index=g->count-g->view+y;
    if(index<g->count) {
        unsigned slot=g->head+XT_ROWS-g->count+index;
        if(slot>=XT_ROWS) slot-=XT_ROWS;
        return g->history[slot];
    }
    return g->cells[xt_slot(g, index-g->count)];
}
static void xt_newline(struct xt_grid *g) {
    if (++g->y >= XT_ROWS) { g->y=XT_ROWS-1; xt_scroll(g); }
}
static void xt_feed(struct xt_grid *g,unsigned char c) {
    unsigned n;
    if (g->state==1) {
        g->state=c=='['?2:0; g->param[0]=g->param[1]=g->which=0; return;
    }
    if (g->state==2) {
        if (c>='0' && c<='9') {
            n=(unsigned)g->param[g->which]*10+c-'0';
            g->param[g->which]=(unsigned char)(n>255?255:n); return;
        }
        if (c==';' && !g->which) { g->which=1; return; }
        n=g->param[0]?g->param[0]:1;
        if(c=='H'||c=='f') {
            g->y=(unsigned char)(n>XT_ROWS?XT_ROWS-1:n-1);
            n=g->param[1]?g->param[1]:1;
            g->x=(unsigned char)(n>XT_COLS?XT_COLS-1:n-1);
        } else if(c=='J' && g->param[0]==2) {
            memset(g->cells,' ',sizeof g->cells);
        } else if(c=='K') {
            memset(g->cells[xt_slot(g, g->y)]+g->x,' ',XT_COLS-g->x);
        } else if(c=='A') g->y=(unsigned char)(n>g->y?0:g->y-n);
        else if(c=='B') g->y=(unsigned char)(n+g->y>=XT_ROWS?XT_ROWS-1:g->y+n);
        else if(c=='C') g->x=(unsigned char)(n+g->x>=XT_COLS?XT_COLS-1:g->x+n);
        else if(c=='D') g->x=(unsigned char)(n>g->x?0:g->x-n);
        g->state=0; return;
    }
    if(c==27) {g->state=1;return;}
    if(c=='\r') {g->x=0;return;}
    if(c=='\n') {xt_newline(g);return;}
    if(c==8) {if(g->x) --g->x;return;}
    if(c>=32 && c<127) {
        g->cells[xt_slot(g, g->y)][g->x]=c;
        if(++g->x>=XT_COLS) {g->x=0;xt_newline(g);}
    }
}
/* A2-1047: zero-query fast startup. Default metrics and the standard
 * X11 evdev US-ASCII keymap (keycode = evdev + 8), so startup needs no
 * GetKeyboardMapping or QueryFont wire traffic. `-q` in a2xterm opts
 * back into the live server queries for non-evdev servers. */
#define XT_CELL_W 8
#define XT_CELL_H 13
#define XT_FONT_ASCENT 10
static void xt_key_put(uint16_t map[256][2], unsigned code,
                       unsigned lo, unsigned hi) {
    map[code][0] = (uint16_t)lo;
    map[code][1] = (uint16_t)hi;
}
#if defined(__GNUC__) || defined(__clang__)
#define XT_NOINLINE __attribute__((noinline))
#else
#define XT_NOINLINE
#endif
/* noinline: inlining unrolls ~70 constant key puts into main and grows
 * a2xterm .text by ~900 B, shrinking its check-tool-stack room. */
static XT_NOINLINE void xt_builtin_keymap(uint16_t map[256][2]) {
    /* String literals (not local arrays): keeps LLVM-MOS from copying
     * them onto main's soft stack (A2-1047 check-tool-stack). */
    const char *top = "qwertyuiop";
    const char *mid = "asdfghjkl";
    const char *bot = "zxcvbnm";
    const char *dig = "1234567890";
    const char *shd = "!@#$%^&*()";
    unsigned i;
    memset(map, 0, 256u * 2u * sizeof(uint16_t));
    xt_key_put(map, 9, 0xff1b, 0xff1b);       /* Escape */
    for (i = 0; dig[i]; i++)
        xt_key_put(map, 10 + i, (unsigned char)dig[i], (unsigned char)shd[i]);
    xt_key_put(map, 20, '-', '_');
    xt_key_put(map, 21, '=', '+');
    xt_key_put(map, 22, 0xff08, 0xff08);      /* BackSpace */
    xt_key_put(map, 23, 0xff09, 0xff09);      /* Tab */
    for (i = 0; top[i]; i++)
        xt_key_put(map, 24 + i, (unsigned char)top[i],
                   (unsigned char)(top[i] - 'a' + 'A'));
    xt_key_put(map, 34, '[', '{');
    xt_key_put(map, 35, ']', '}');
    xt_key_put(map, 36, 0xff0d, 0xff0d);      /* Return */
    for (i = 0; mid[i]; i++)
        xt_key_put(map, 38 + i, (unsigned char)mid[i],
                   (unsigned char)(mid[i] - 'a' + 'A'));
    xt_key_put(map, 47, ';', ':');
    xt_key_put(map, 48, '\'', '"');
    xt_key_put(map, 49, '`', '~');
    xt_key_put(map, 51, '\\', '|');
    for (i = 0; bot[i]; i++)
        xt_key_put(map, 52 + i, (unsigned char)bot[i],
                   (unsigned char)(bot[i] - 'a' + 'A'));
    xt_key_put(map, 59, ',', '<');
    xt_key_put(map, 60, '.', '>');
    xt_key_put(map, 61, '/', '?');
    xt_key_put(map, 65, ' ', ' ');            /* space */
    xt_key_put(map, 110, 0xff50, 0xff50);     /* Home */
    xt_key_put(map, 111, 0xff52, 0xff52);     /* Up */
    xt_key_put(map, 112, 0xff55, 0xff55);     /* Prior (Page_Up) */
    xt_key_put(map, 113, 0xff51, 0xff51);     /* Left */
    xt_key_put(map, 114, 0xff53, 0xff53);     /* Right */
    xt_key_put(map, 115, 0xff57, 0xff57);     /* End */
    xt_key_put(map, 116, 0xff54, 0xff54);     /* Down */
    xt_key_put(map, 117, 0xff56, 0xff56);     /* Next (Page_Down) */
    xt_key_put(map, 119, 0xff63, 0xff63);     /* Delete */
}
/* Translate one core keysym to terminal input. Zero means no input. */
static int xt_key(unsigned sym,unsigned state,char out[3]) {
    if(sym>=32 && sym<=126) {
        char ch=(char)sym;
        if((state&4) && ch>='a' && ch<='z') ch-=96;
        else if((state&4) && ch>='A' && ch<='Z') ch-=64;
        out[0]=ch;return 1;
    }
    if(sym==0xff08) out[0]=127;
    else if(sym==0xff09) out[0]=9;
    else if(sym==0xff0d) out[0]=10;
    else if(sym==0xff1b) out[0]=27;
    else if(sym>=0xff51 && sym<=0xff54) {
        static const char dirs[]="DACB";
        out[0]=27;out[1]='[';out[2]=dirs[sym-0xff51];return 3;
    } else return 0;
    return 1;
}
#endif
