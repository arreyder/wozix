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
    unsigned char cr;   /* A2-1256: last byte was a CR, so an LF is its CRLF pair */
};
static void xt_init(struct xt_grid *g) {
    memset(g,0,sizeof *g); memset(g->cells,' ',sizeof g->cells);
}
/* A2-1379: an Expose burst coalesces to one full repaint. An Expose event
 * carries `count`, the number of Expose events still queued for the window;
 * while count > 0 the repaint is held, and the last event (count == 0)
 * releases it. A batch of N exposes therefore costs one full frame, not N. */
static int xt_expose_pending(unsigned count) { return count != 0; }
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
/* A2-1256: Apple II lines end in a bare CR, so CR is a newline (row
 * advance + column 0) and a CRLF is one newline: the LF that follows a
 * CR is its pair and does nothing. Any other byte ends the pair. A bare
 * LF is also a newline, so LF-only output (a piped shell) does not
 * stair-step. */
static void xt_feed(struct xt_grid *g,unsigned char c) {
    unsigned n;
    if(c=='\n' && g->cr) {g->cr=0;return;}
    g->cr=0;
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
    if(c=='\r') {g->x=0;xt_newline(g);g->cr=1;return;}
    if(c=='\n') {g->x=0;xt_newline(g);return;}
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
/* Packed 5 B/entry (code, lo16 LE, hi16 LE): struct entries plus
 * inlined puts cost ~900 B of .text/.rodata, which shrank a2xterm's
 * check-tool-stack room below its main frame (A2-1047). Packed bytes
 * plus a plain zero loop keep the table build near 350 B total. */
static const unsigned char xt_builtin_data[] = {
    9,27,255,27,255,10,49,0,33,0,
    11,50,0,64,0,12,51,0,35,0,
    13,52,0,36,0,14,53,0,37,0,
    15,54,0,94,0,16,55,0,38,0,
    17,56,0,42,0,18,57,0,40,0,
    19,48,0,41,0,20,45,0,95,0,
    21,61,0,43,0,22,8,255,8,255,
    23,9,255,9,255,24,113,0,81,0,
    25,119,0,87,0,26,101,0,69,0,
    27,114,0,82,0,28,116,0,84,0,
    29,121,0,89,0,30,117,0,85,0,
    31,105,0,73,0,32,111,0,79,0,
    33,112,0,80,0,34,91,0,123,0,
    35,93,0,125,0,36,13,255,13,255,
    38,97,0,65,0,39,115,0,83,0,
    40,100,0,68,0,41,102,0,70,0,
    42,103,0,71,0,43,104,0,72,0,
    44,106,0,74,0,45,107,0,75,0,
    46,108,0,76,0,47,59,0,58,0,
    48,39,0,34,0,49,96,0,126,0,
    51,92,0,124,0,52,122,0,90,0,
    53,120,0,88,0,54,99,0,67,0,
    55,118,0,86,0,56,98,0,66,0,
    57,110,0,78,0,58,109,0,77,0,
    59,44,0,60,0,60,46,0,62,0,
    61,47,0,63,0,65,32,0,32,0,
    111,82,255,82,255,112,85,255,85,255,
    113,81,255,81,255,114,83,255,83,255,
    116,84,255,84,255,117,86,255,86,255,
};
#if defined(__GNUC__) || defined(__clang__)
#define XT_NOINLINE __attribute__((noinline))
#else
#define XT_NOINLINE
#endif
static XT_NOINLINE void xt_builtin_keymap(uint16_t map[256][2]) {
    const unsigned char *p;
    unsigned i;
    for (i = 0; i < 256; i++)
        map[i][0] = map[i][1] = 0;
    for (p = xt_builtin_data; p < xt_builtin_data + sizeof xt_builtin_data; p += 5) {
        map[p[0]][0] = (uint16_t)(p[1] | (p[2] << 8));
        map[p[0]][1] = (uint16_t)(p[3] | (p[4] << 8));
    }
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
