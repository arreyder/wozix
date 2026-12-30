#ifndef A2XTERM_CORE_H
#define A2XTERM_CORE_H
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#define XT_COLS 80
#define XT_ROWS 24
/* A2-1470: per-cell SGR attrs, packed to fit a2xterm's tight $BE00
 * region (base headroom was only 1,762 B): one byte per cell holds
 * fg_code (low nibble) and bg_code (high nibble), code 0 = default,
 * else color+1. Bold and dirty are bitsets (1 bit/cell). All indexed
 * by the same ring slot as cells. The dirty bitset replaces the old
 * previous-frame char copy in a2xterm.c. */
#define XT_ATTR_BOLD 1
/* A2-1470: noinline keeps -Oz text growth (and thus __heap_start)
 * down; a2xterm's region had only ~1.7 KB spare at base. */
#if defined(__GNUC__) || defined(__clang__)
#define XT_NOINLINE __attribute__((noinline))
#else
#define XT_NOINLINE
#endif
/* A2-1488: built with the Language Card overlay (link-lc.ld, $D000-$FEFF)
 * so the SGR parser and renderer live in .lc.text and the flat image keeps
 * its A2-1470 size. Host test builds (A2XTERM_HOST) ignore the attribute. */
#if defined(A2XTERM_USE_LC) && !defined(A2XTERM_HOST)
#define XT_LC __attribute__((noinline, section(".lc.text")))
#else
#define XT_LC XT_NOINLINE
#endif
#define XT_NCELLS (XT_ROWS*XT_COLS)
#define XT_BITSET_BYTES ((XT_NCELLS+7)/8)
struct xt_grid {
    char cells[XT_ROWS][XT_COLS];
    /* A2-1470: heap-allocated in xt_init (1,920 B out of BSS; the
     * a2xterm $BE00 region had only 1,762 B headroom at base). */
    char history[XT_ROWS][XT_COLS];
    unsigned char cell_packed[XT_ROWS][XT_COLS];
    unsigned char cell_bold[XT_BITSET_BYTES];
    unsigned char cell_dirty[XT_BITSET_BYTES];
    signed char cur_fg, cur_bg;
    unsigned char cur_attr;
    unsigned char x,y,state,head,count,view,top;
    unsigned char param[8],nparam,which;
    unsigned char cr;   /* A2-1256: last byte was a CR, so an LF is its CRLF pair */
};
static void xt_bit_set(unsigned char *bs,unsigned idx,int on) {
    if(on) bs[idx>>3]|=(unsigned char)(1u<<(idx&7));
    else bs[idx>>3]&=(unsigned char)~(1u<<(idx&7));
}
static int xt_bit_get(const unsigned char *bs,unsigned idx) {
    return (bs[idx>>3]>>(idx&7))&1;
}
static void xt_set_dirty(struct xt_grid *g,unsigned slot,unsigned x,int on) {
    xt_bit_set(g->cell_dirty,slot*XT_COLS+x,on);
}
static void xt_clear_attrs(struct xt_grid *g,unsigned slot) {
    unsigned x;
    memset(g->cell_packed[slot],0,XT_COLS);
    for(x=0;x<XT_COLS;x++) {
        xt_bit_set(g->cell_bold,slot*XT_COLS+x,0);
        xt_set_dirty(g,slot,x,1);
    }
}
static void xt_init(struct xt_grid *g) {
    memset(g,0,sizeof *g); memset(g->cells,' ',sizeof g->cells);
    g->cur_fg=g->cur_bg=-1;
}
/* A2-1470: apply one SGR code to the pen state. Unknown codes are
 * consumed silently (the CSI final byte still ends the sequence). */
static XT_LC void xt_sgr(struct xt_grid *g,unsigned code) {
    if(code==0) {g->cur_fg=g->cur_bg=-1;g->cur_attr=0;}
    else if(code==1) g->cur_attr|=XT_ATTR_BOLD;
    else if(code==22) g->cur_attr&=(unsigned char)~XT_ATTR_BOLD;
    else if(code>=30 && code<=37) g->cur_fg=(signed char)(code-30);
    else if(code==39) g->cur_fg=-1;
    else if(code>=40 && code<=47) g->cur_bg=(signed char)(code-40);
    else if(code==49) g->cur_bg=-1;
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
    xt_clear_attrs(g,g->top);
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
/* A2-1470: attrs of visible cell (x,y); history rows report defaults. */
static XT_LC void xt_cell(const struct xt_grid *g,unsigned x,unsigned y,
                        signed char *fg,signed char *bg,unsigned char *attr) {
    unsigned index=g->count-g->view+y, slot;
    if(index<g->count || x>=XT_COLS || y>=XT_ROWS) {
        *fg=*bg=-1; *attr=0; return;
    }
    slot=xt_slot(g,index-g->count);
    *fg=(signed char)((g->cell_packed[slot][x]&15)-1);
    *bg=(signed char)((g->cell_packed[slot][x]>>4)-1);
    *attr=xt_bit_get(g->cell_bold,slot*XT_COLS+x)?XT_ATTR_BOLD:0;
}
/* A2-1470: dirty flag of visible cell (x,y), and row clear for draw(). */
static XT_LC int xt_dirty(const struct xt_grid *g,unsigned x,unsigned y) {
    unsigned index=g->count-g->view+y;
    if(index<g->count || x>=XT_COLS || y>=XT_ROWS) return 0;
    return xt_bit_get(g->cell_dirty,xt_slot(g,index-g->count)*XT_COLS+x);
}
static XT_LC void xt_clear_dirty_row(struct xt_grid *g,unsigned y) {
    unsigned index=g->count-g->view+y, slot, x;
    if(index<g->count || y>=XT_ROWS) return;
    slot=xt_slot(g,index-g->count);
    for(x=0;x<XT_COLS;x++) xt_set_dirty(g,slot,x,0);
}
static void xt_newline(struct xt_grid *g) {
    if (++g->y >= XT_ROWS) { g->y=XT_ROWS-1; xt_scroll(g); }
}
/* A2-1256: Apple II lines end in a bare CR, so CR is a newline (row
 * advance + column 0) and a CRLF is one newline: the LF that follows a
 * CR is its pair and does nothing. Any other byte ends the pair. A bare
 * LF is also a newline, so LF-only output (a piped shell) does not
 * stair-step. */
static XT_LC void xt_feed(struct xt_grid *g,unsigned char c) {
    unsigned n;
    if(c=='\n' && g->cr) {g->cr=0;return;}
    g->cr=0;
    if (g->state==1) {
        g->state=c=='['?2:0;
        memset(g->param,0,sizeof g->param); g->nparam=1; g->which=0; return;
    }
    if (g->state==2) {
        if (c>='0' && c<='9') {
            n=(unsigned)g->param[g->which]*10+c-'0';
            g->param[g->which]=(unsigned char)(n>255?255:n); return;
        }
        if (c==';') {
            if(g->nparam<8) g->nparam++;
            g->which=g->nparam-1; return;
        }
        n=g->param[0]?g->param[0]:1;
        if(c=='H'||c=='f') {
            g->y=(unsigned char)(n>XT_ROWS?XT_ROWS-1:n-1);
            n=g->param[1]?g->param[1]:1;
            g->x=(unsigned char)(n>XT_COLS?XT_COLS-1:n-1);
        } else if(c=='J' && g->param[0]==2) {
            unsigned r;
            memset(g->cells,' ',sizeof g->cells);
            for(r=0;r<XT_ROWS;r++) xt_clear_attrs(g,r);
        } else if(c=='K') {
            unsigned slot=xt_slot(g, g->y), x0=g->x;
            memset(g->cells[slot]+x0,' ',XT_COLS-x0);
            memset(g->cell_packed[slot]+x0,0,XT_COLS-x0);
            for(n=x0;n<XT_COLS;n++) {
                xt_bit_set(g->cell_bold,slot*XT_COLS+n,0);
                xt_set_dirty(g,slot,n,1);
            }
        } else if(c=='m') {
            for(n=0;n<g->nparam;n++) xt_sgr(g,g->param[n]);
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
        unsigned slot=xt_slot(g, g->y);
        g->cells[slot][g->x]=c;
        g->cell_packed[slot][g->x]=
            (unsigned char)((g->cur_fg+1)&15) |
            (unsigned char)(((g->cur_bg+1)&15)<<4);
        xt_bit_set(g->cell_bold,slot*XT_COLS+g->x,g->cur_attr&XT_ATTR_BOLD);
        xt_set_dirty(g,slot,g->x,1);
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
/* A2-1626: resolve the host part of "-d host:N[.S]" before x11_connect.
 * `res` has maux_resolve_literal's shape (a dotted literal is copied with no
 * I/O, a name goes /etc/hosts -> W5100 DNS); host tests inject a fake.
 *   1  out holds "<dotted literal>:N[.S]" -- connect to out;
 *   0  use display as given: no host (":0" = localhost), no resolver, or a
 *      host/result that does not fit out;
 *  -1  the name did not resolve -- use display as given, so net.c's a2netgw
 *      fallback can still resolve it host-side.
 * Flat (XT_NOINLINE): the LC overlay is full with the resolver itself. */
typedef int (*xt_resolve_fn)(const char *host,char *out,unsigned cap);
static XT_NOINLINE int xt_display_res(const char *display,xt_resolve_fn res,
                                char *out,unsigned cap) {
    const char *colon=strrchr(display,':');
    unsigned hl,ll;
    char lit[16];
    if(!colon || colon==display || !res ||
       (hl=(unsigned)(colon-display))>=cap) return 0;
    memcpy(out,display,hl); out[hl]=0;      /* out = the bare host */
    if(res(out,lit,sizeof lit)) return -1;
    ll=(unsigned)strlen(lit);
    if(ll+strlen(colon)>=cap) return 0;
    memcpy(out,lit,ll); strcpy(out+ll,colon);
    return 1;
}
#endif
