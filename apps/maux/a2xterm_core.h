#ifndef A2XTERM_CORE_H
#define A2XTERM_CORE_H
#include <string.h>
#define XT_COLS 80
#define XT_ROWS 24
struct xt_grid {
    char cells[XT_ROWS][XT_COLS];
    char history[XT_ROWS][XT_COLS];
    unsigned char x,y,state,param[2],which,head,count,view;
};
static void xt_init(struct xt_grid *g) {
    memset(g,0,sizeof *g); memset(g->cells,' ',sizeof g->cells);
}
static void xt_scroll(struct xt_grid *g) {
    memcpy(g->history[g->head],g->cells[0],XT_COLS);
    if (++g->head == XT_ROWS) g->head=0;
    if (g->count<XT_ROWS) ++g->count;
    memmove(g->cells[0],g->cells[1],(XT_ROWS-1)*XT_COLS);
    memset(g->cells[XT_ROWS-1],' ',XT_COLS);
}
static const char *xt_line(const struct xt_grid *g,unsigned y) {
    unsigned index=g->count-g->view+y;
    if(index<g->count) {
        unsigned slot=g->head+XT_ROWS-g->count+index;
        if(slot>=XT_ROWS) slot-=XT_ROWS;
        return g->history[slot];
    }
    return g->cells[index-g->count];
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
            memset(g->cells[g->y]+g->x,' ',XT_COLS-g->x);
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
        g->cells[g->y][g->x]=c;
        if(++g->x>=XT_COLS) {g->x=0;xt_newline(g);}
    }
}
/* Xorg evdev US keycodes. Other server keymaps need GetKeyboardMapping. */
static const char keys[] =
"\0\0331234567890-=\177\tqwertyuiop[]\n\0asdfghjkl;'\x60\0\\zxcvbnm,./";
static const char shifted[] =
"\0\033!@#$%^&*()_+\177\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?";
static int key(unsigned code,unsigned state) {
    unsigned shift=state&1, ctrl=state&4;
    char c;
    if (code==65) return ' ';
    if (code<9 || code-8>=sizeof(keys)-1) return 0;
    c=(shift?shifted:keys)[code-8];
    if(ctrl && c>='a' && c<='z') c-=96;
    else if(ctrl && c>='A' && c<='Z') c-=64;
    return (unsigned char)c;
}

#endif
