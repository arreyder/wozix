#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include "../../os/maux/x11/x11_proto.h"
#include "a2xterm_core.h"
static struct xt_grid g;
/* A2-1626: maux_resolve_literal stand-in -- a literal is copied (no I/O),
 * "xsrv" is an /etc/hosts hit, "dnshost" a DNS A answer, anything else
 * fails closed (out untouched). */
static int fake_calls;
static int fake_res(const char *h,char *out,unsigned cap) {
 const char *a=0; int dots=0; const char *p;
 fake_calls++;
 assert(cap>=16);
 for(p=h;*p;p++) { if(*p=='.') dots++; else if(*p<'0'||*p>'9') break; }
 if(!*p && dots==3) a=h;
 else if(!strcmp(h,"xsrv")) a="203.0.113.20";
 else if(!strcmp(h,"dnshost")) a="203.0.113.3";
 if(!a) return -1;
 strcpy(out,a); return 0;
}
static void feed(const char *s) {while(*s) xt_feed(&g,(unsigned char)*s++);}
int main(void) {
 xt_init(&g);
 feed("abc\bZ\rQ\nX");
 /* A2-1256: the CR is the newline, so Q starts the next row and the LF
    that follows it is its CRLF pair, not a second newline. */
 assert(g.cells[0][0]=='a' && g.cells[0][2]=='Z' &&
        g.cells[1][0]=='Q' && g.cells[2][0]=='X');
 feed("\033[2;3H!\033[2K");
 assert(g.x==3 && g.y==1 && g.cells[1][3]==' ');
 feed("\033[2J\033[24;80H@Z");
 assert(g.y==23 && g.x==1 && xt_line(&g,22)[79]=='@' && xt_line(&g,23)[0]=='Z');
 assert(g.count==1);
 g.view=1; assert(xt_line(&g,0)==g.history[0]);
 g.view=0; assert(xt_line(&g,22)[79]=='@');
 /* A2-1256: bare CR, CRLF and bare LF are each exactly one newline. */
 {
  xt_init(&g);
  feed("A\rB");
  assert(g.cells[0][0]=='A' && g.cells[1][0]=='B' && g.y==1 && g.x==1);
  feed("\r\nC");   /* the LF of a CRLF does nothing */
  assert(g.cells[2][0]=='C' && g.y==2 && g.x==1);
  feed("\nD");
  assert(g.cells[3][0]=='D' && g.y==3 && g.x==1);
  feed("\r\rE");   /* CR CR is two newlines: one blank row between */
  assert(g.cells[4][0]==' ' && g.cells[5][0]=='E' && g.y==5 && g.x==1);
  feed("\rX\nY");   /* a byte between CR and LF ends the pair */
  assert(g.cells[6][0]=='X' && g.cells[7][0]=='Y' && g.y==7 && g.x==1);
  feed("\r\033[1;1HZ\n");   /* ESC ends it too: the CSI runs, then LF */
  assert(g.cells[0][0]=='Z' && g.cells[6][0]=='X' && g.y==1 && g.x==0);
 }
 /* wrap: the 80th cell wraps to the next row at column 0 */
 {
  xt_init(&g);
  for (unsigned i=0;i<XT_COLS;i++) xt_feed(&g,(unsigned char)('a'+i%26));
  assert(g.cells[0][XT_COLS-1]=='b' && g.y==1 && g.x==0);
  xt_feed(&g,'c'); assert(g.cells[1][0]=='c' && g.x==1);
 }
 /* CRLF scrolls once per pair: 25 pairs leave 2 lines in history */
 {
  xt_init(&g);
  for (unsigned i=0;i<XT_ROWS+1;i++) { xt_feed(&g,'\r'); xt_feed(&g,'\n'); }
  assert(g.count==2 && g.y==XT_ROWS-1 && g.x==0);
 }
 /* CR-terminated lines scroll once per line and keep the history view */
 {
  xt_init(&g);
  for (unsigned i=0;i<2*XT_ROWS;i++) {
    xt_feed(&g,(unsigned char)('A'+i%26)); xt_feed(&g,'\r');
  }
  assert(g.count==XT_ROWS && g.y==XT_ROWS-1 && g.x==0);
  assert(xt_line(&g,22)[0]=='V' && xt_line(&g,23)[0]==' ');
  g.view=XT_ROWS; assert(xt_line(&g,0)[0]=='B');
  g.view=0;
 }
 feed("\033[1;1H\033[99A\033[99D");
 assert(g.x==0 && g.y==0);
 {
 char bytes[3]; assert(xt_key('a',0,bytes)==1 && bytes[0]=='a');
 assert(xt_key('A',4,bytes)==1 && bytes[0]==1);
 assert(xt_key(0xff52,0,bytes)==3 && bytes[2]=='A');
 }
 {
 unsigned char event[32]={0}, input=0;
 struct x11_event e;
 int fds[2]; char bytes[3];
 event[0]=X11_EV_KeyPress; event[1]=38;
 assert(x11_decode_event(event,sizeof event,&e)==X11_EV_KeyPress);
 assert(pipe(fds)==0);
 assert(xt_key('a',e.state,bytes)==1); input=bytes[0];
 assert(write(fds[1],&input,1)==1); input=0;
 assert(read(fds[0],&input,1)==1 && input=='a');
 close(fds[0]); close(fds[1]);
 }
 {
 unsigned char req[128]; uint32_t v[2]={0, X11_EV_MASK_Exposure|X11_EV_MASK_KeyPress};
 short rect[4]={0,0,640,384}; int n;
 n=x11_req_create_window(req,sizeof req,2,1,0,0,640,384,1,0,0,X11_CW_BackPixel|X11_CW_EventMask,v);
 assert(n>0 && req[0]==X11_CreateWindow);
 n=x11_req_poly_rectangle(req,sizeof req,2,3,1,rect,1);
 assert(n>0 && req[0]==X11_PolyFillRect);
 n=x11_req_image_text8(req,sizeof req,2,3,0,13,"abc");
 assert(n>0 && req[0]==X11_ImageText8 && req[1]==3);
 }
 {
 static uint16_t km[256][2];
 xt_builtin_keymap(km);
 assert(km[9][0]==0xff1b && km[22][0]==0xff08 && km[23][0]==0xff09 && km[36][0]==0xff0d);
 assert(km[24][0]=='q' && km[24][1]=='Q' && km[38][0]=='a' && km[53][0]=='x' && km[53][1]=='X');
 assert(km[10][0]=='1' && km[10][1]=='!' && km[65][0]==' ' && km[61][1]=='?');
 assert(km[111][0]==0xff52 && km[113][0]==0xff51 && km[114][0]==0xff53 && km[116][0]==0xff54);
 assert(km[112][0]==0xff55 && km[117][0]==0xff56);
 assert(XT_CELL_W==8 && XT_CELL_H==13 && XT_FONT_ASCENT<=XT_CELL_H);
 }
 /* A2-1379: a queued Expose batch holds the repaint until its last event;
    `count` is the number of Expose events still to come. */
 {
  assert(xt_expose_pending(0)==0 && xt_expose_pending(1) && xt_expose_pending(8));
 }
 /* A2-1470: 8-color SGR pen state, per-cell attrs, reset/defaults. */
 {
  signed char fg,bg; unsigned char at;
  xt_init(&g);
  feed("\033[31mR\033[1;32mG\033[44mB\033[0mN");
  xt_cell(&g,0,0,&fg,&bg,&at); assert(fg==1&&bg==-1&&!(at&XT_ATTR_BOLD));
  xt_cell(&g,1,0,&fg,&bg,&at); assert(fg==2&&bg==-1&&(at&XT_ATTR_BOLD));
  xt_cell(&g,2,0,&fg,&bg,&at); assert(fg==2&&bg==4&&(at&XT_ATTR_BOLD));
  xt_cell(&g,3,0,&fg,&bg,&at); assert(fg==-1&&bg==-1&&at==0);
  feed("\033[33;45mY\033[39mZ\033[49mW");
  xt_cell(&g,4,0,&fg,&bg,&at); assert(fg==3&&bg==5);
  xt_cell(&g,5,0,&fg,&bg,&at); assert(fg==-1&&bg==5);
  xt_cell(&g,6,0,&fg,&bg,&at); assert(fg==-1&&bg==-1&&at==0); /* bold was reset by 0m above */
  /* empty SGR resets; unknown codes are consumed with no cell */
  feed("\033[36mC\033[mD\033[999mE\033[38;5;99mF");
  xt_cell(&g,7,0,&fg,&bg,&at); assert(fg==6);
  xt_cell(&g,8,0,&fg,&bg,&at); assert(fg==-1&&bg==-1&&at==0);
  xt_cell(&g,9,0,&fg,&bg,&at); assert(fg==-1);
  xt_cell(&g,10,0,&fg,&bg,&at); assert(fg==-1&&bg==-1);   /* F: 38;5;n consumed */
  /* 22 clears bold only; 30..37/40..47 extremes */
  feed("\033[1;30;47mK\033[22mL");
  xt_cell(&g,11,0,&fg,&bg,&at); assert(fg==0&&bg==7&&(at&XT_ATTR_BOLD));
  xt_cell(&g,12,0,&fg,&bg,&at); assert(fg==0&&bg==7&&!(at&XT_ATTR_BOLD));
  /* SGR bytes never land in cells; erase-line clears attrs */
  assert(g.cells[0][0]=='R' && g.cells[0][7]=='C');
  feed("\033[1;1H\033[32m\033[K");
  xt_cell(&g,0,0,&fg,&bg,&at); assert(g.cells[0][0]==' '&&fg==-1&&bg==-1&&at==0);
  /* dirty bitset: printed/erased cells are dirty until the row clears */
  assert(g.cells[0][1]==' '&&xt_dirty(&g,1,0));
  xt_clear_dirty_row(&g,0);
  assert(!xt_dirty(&g,1,0));
 }
 /* A2-1626: -d host:N resolution through an injected resolver. */
 {
  char o[48];
  assert(xt_display_res("203.0.113.2:0",fake_res,o,sizeof o)==1 && !strcmp(o,"203.0.113.2:0"));
  assert(fake_calls==1);                         /* a literal is the fake's no-I/O copy */
  assert(xt_display_res("xsrv:1",fake_res,o,sizeof o)==1 && !strcmp(o,"203.0.113.20:1"));
  assert(xt_display_res("dnshost:0.0",fake_res,o,sizeof o)==1 && !strcmp(o,"203.0.113.3:0.0"));
  assert(xt_display_res("nowhere:2",fake_res,o,sizeof o)==-1);
  fake_calls=0;
  assert(xt_display_res(":0",fake_res,o,sizeof o)==0 && fake_calls==0);
  assert(xt_display_res("xsrv:1",0,o,sizeof o)==0);
  assert(xt_display_res("nocolon",fake_res,o,sizeof o)==0 && fake_calls==0);
  assert(xt_display_res("xsrv:10.0",fake_res,o,16)==0 && fake_calls==1);  /* result too long */
  assert(xt_display_res("averyveryverylonghostname:0",fake_res,o,12)==0 && fake_calls==1);
 }
 puts("a2xterm core: PASS");
 return 0;
}
