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
struct xt_key_entry { unsigned char code; uint16_t lo, hi; };
static const struct xt_key_entry xt_builtin_entries[] = {
    {9,0xff1b,0xff1b},
    {10,'1','!'},
    {11,'2','@'},
    {12,'3','#'},
    {13,'4','$'},
    {14,'5','%'},
    {15,'6','^'},
    {16,'7','&'},
    {17,'8','*'},
    {18,'9','('},
    {19,'0',')'},
    {20,'-','_'},
    {21,'=','+'},
    {22,0xff08,0xff08},
    {23,0xff09,0xff09},
    {24,'q','Q'},
    {25,'w','W'},
    {26,'e','E'},
    {27,'r','R'},
    {28,'t','T'},
    {29,'y','Y'},
    {30,'u','U'},
    {31,'i','I'},
    {32,'o','O'},
    {33,'p','P'},
    {34,'[','{'},
    {35,']','}'},
    {36,0xff0d,0xff0d},
    {38,'a','A'},
    {39,'s','S'},
    {40,'d','D'},
    {41,'f','F'},
    {42,'g','G'},
    {43,'h','H'},
    {44,'j','J'},
    {45,'k','K'},
    {46,'l','L'},
    {47,';',':'},
    {48,'\'','"'},
    {49,'`','~'},
    {51,'\\','|'},
    {52,'z','Z'},
    {53,'x','X'},
    {54,'c','C'},
    {55,'v','V'},
    {56,'b','B'},
    {57,'n','N'},
    {58,'m','M'},
    {59,',','<'},
    {60,'.','>'},
    {61,'/','?'},
    {65,' ',' '},
    {110,0xff50,0xff50},
    {111,0xff52,0xff52},
    {112,0xff55,0xff55},
    {113,0xff51,0xff51},
    {114,0xff53,0xff53},
    {115,0xff57,0xff57},
    {116,0xff54,0xff54},
    {117,0xff56,0xff56},
    {119,0xff63,0xff63},
};
#if defined(__GNUC__) || defined(__clang__)
#define XT_NOINLINE __attribute__((noinline))
#else
#define XT_NOINLINE
#endif
/* noinline + table walk: inlining/unrolling ~70 constant key puts into
 * main grew a2xterm .text ~900 B and broke check-tool-stack room. */
static XT_NOINLINE void xt_builtin_keymap(uint16_t map[256][2]) {
    const struct xt_key_entry *p;
    memset(map, 0, 256u * 2u * sizeof(uint16_t));
    for (p = xt_builtin_entries;
         p < xt_builtin_entries + sizeof(xt_builtin_entries) / sizeof(xt_builtin_entries[0]);
         p++) {
        map[p->code][0] = p->lo;
        map[p->code][1] = p->hi;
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
