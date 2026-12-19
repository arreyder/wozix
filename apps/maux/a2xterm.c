/* a2xterm prototype: remote X11 terminal. The guest child runs on a
 * kernel PTY slave (A2-1383: isatty()==1, raw/canonical discipline,
 * kernel ^C/^D); the host mock-X11 build keeps its pipe child. */

#ifdef A2XTERM_HOST
#define _GNU_SOURCE
#include "../../scripts/a2xterm-host/shim.h"
#include "../../scripts/spawn-host/shim.h"
#else
#include <maux.h>
#include <net.h>
#endif
/* A2-1569: _GNU_SOURCE must precede every system header (the help header
 * includes <string.h>). */
#include "cli_help.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../../os/maux/x11/x11_client.h"
#include "a2xterm_core.h"
#include "pty_relay_core.h"
#ifndef A2XTERM_HOST                /* guest: PTY slave child (A2-1383) */
#include <pty.h>
#endif
#if !defined(A2XTERM_HOST) && !defined(A2XTERM_USE_LC)
/* A2-1687: the LC build gets maux_resolve_literal from resolve.c (below,
 * in the overlay); a plain guest build (the drawing bench) needs the
 * declaration. Not included above the overlay: that moved 92 B of the
 * resolver's state into flat .noinit and overflowed the shipped build. */
#include <resolve.h>
#endif
#if !defined(A2XTERM_HOST) && defined(A2XTERM_USE_LC)
/* A2-1626: the shared chip resolver (A2-1374/A2-1614), compiled into this unit so their code lands in the Language Card overlay
 * instead of the flat $0800-$BDFF image (the archive members are then never
 * pulled). Only text moves: rodata (the /etc/hosts and resolv.conf paths the
 * kernel reads) and BSS stay in flat RAM, which the kernel can always see.
 * resolve_core.h's static parsers are first defined here, so they go to the
 * overlay too. Measured (-Oz, LTO): the resolver is +7,239 B of .lc, +816 B
 * of BSS. The CoGS RESOLVE backend (resolve_cogs.c) is NOT linked: it would
 * add +2,047 B .lc, +3,070 B flat text and +1,330 B BSS (heap_start $B738,
 * over the $B700 gate even with the overlay full), so a2xterm resolves via
 * /etc/hosts -> W5100 DNS and leaves anything else to the a2netgw gateway. */
#pragma clang section text=".lc.text"
#include "../../sdk/maux/common/resolve.c"
#pragma clang section text=""
#endif

/* A2-1073: cell metrics are read in every drawing loop; clang-only so the
 * host tests are unchanged (.zp.bss is zeroed by the SDK crt0). */
#if defined(__clang__)
#define XT_ZP __attribute__((section(".zp.bss")))
#else
#define XT_ZP
#endif

/* A2-1470: 8-color palette pixels. Bold shares the normal palette
 * (the bitmap "fixed" font has no bold face); the bit still dirties
 * cells. Dirty tracking lives in the grid (cell_dirty bitset), which
 * replaces the old previous-frame char copy and saves 7,680 B of BSS
 * that a2xterm's tight $BE00 region cannot spare. */
static uint32_t xt_pal[8];
static uint32_t xt_def_fg, xt_def_bg, xt_cur_fg, xt_cur_bg;
static struct xt_grid grid;
static struct pr_state xt_pr;   /* A2-1383: wire->master fold state */
static unsigned char req[128];
static int previous_cursor = -1, previous_cursor_x = -1, first_frame = 1;
static int previous_view = -1;
static uint16_t keymap[256][2];
static XT_ZP unsigned cell_w, cell_h;   /* A2-1073: 10/10 refs, never address-taken */
static unsigned font_ascent;

static int send_req(struct x11_conn *c,int n) {
    return n<0 || x11_send_buf(c,req,n)<0 ? -1:0;
}
/* Emit one changed cell span [lo,hi] of row y: a clear rectangle for
 * exactly the span plus its text, in one gateway write. */
static int draw_span(struct x11_conn *c,uint32_t w,uint32_t gc,uint32_t bg,
                     int y,int lo,int hi,const char *line) {
    short r[4]={(short)(lo*cell_w),(short)(y*cell_h),
                (short)((hi-lo+1)*cell_w),(short)cell_h};
    int clear_len = x11_req_poly_rectangle(req, sizeof req, w, bg, 1, r, 1);
    int text_len;
    if (clear_len < 0)
        return -1;
    text_len = x11_req_image_text8_n(req + clear_len, sizeof req - clear_len,
                                     w, gc, lo*cell_w, font_ascent + y * cell_h,
                                     line + lo, hi - lo + 1);
    if (text_len < 0 || send_req(c, clear_len + text_len))
        return -1;
    return 0;
}
/* Draw [lo,hi] of row y as maximal same-attr runs (A2-1470),
 * pointing the text/fill GCs at each run's colors only on change. */
static XT_LC int draw_runs(struct x11_conn *c,uint32_t w,uint32_t gc,uint32_t bg,
                     int y,int lo,int hi,const char *line) {
    int x=lo;
    while(x<=hi) {
        signed char fg,bgc; unsigned char at; int e=x+1;
        xt_cell(&grid,x,y,&fg,&bgc,&at);
        while(e<=hi) {
            signed char f2,b2; unsigned char a2;
            xt_cell(&grid,e,y,&f2,&b2,&a2);
            if(f2!=fg||b2!=bgc||a2!=at) break;
            e++;
        }
        {
            uint32_t fgpx=fg<0?xt_def_fg:xt_pal[fg];
            uint32_t bgpx=bgc<0?xt_def_bg:xt_pal[bgc];
            if(fgpx!=xt_cur_fg) {
                if(send_req(c,x11_req_change_gc(req,sizeof req,gc,X11_GC_Foreground,fgpx))) return -1;
                xt_cur_fg=fgpx;
            }
            if(bgpx!=xt_cur_bg) {
                if(send_req(c,x11_req_change_gc(req,sizeof req,bg,X11_GC_Foreground,bgpx))) return -1;
                xt_cur_bg=bgpx;
            }
        }
        if(draw_span(c,w,gc,bg,y,x,e-1,line)) return -1;
        x=e;
    }
    return 0;
}
static XT_LC int draw(struct x11_conn *c,uint32_t w,uint32_t gc,uint32_t bg) {
    int y, cursor=grid.view ? -1 : grid.y;
    /* A2-1470: a scrollback view change is a full repaint (history
     * rows carry no dirty bits); cell changes come from the grid's
     * dirty bitset (print/erase/clear/scroll set it in xt_feed). */
    int full=first_frame || previous_view!=(int)grid.view, cursor_covered=0;
    int cursor_moved = previous_cursor!=cursor ||
        previous_cursor_x != (cursor>=0 ? (int)grid.x : -1);
    for(y=0;y<XT_ROWS;y++) {
        const char *line=xt_line(&grid,y);
        int lo,hi,x;
        if(full) {
            if(draw_runs(c,w,gc,bg,y,0,XT_COLS-1,line)) return -1;
            xt_clear_dirty_row(&grid,y);
            if(y==cursor) cursor_covered=1;
            continue;
        }
        /* Dirty-cell span: first..last dirty cell of the row.
         * Unchanged rows emit zero bytes. */
        lo=XT_COLS; hi=-1;
        for(x=0;x<XT_COLS;x++)
            if(xt_dirty(&grid,x,y)) {
                if(x<lo) lo=x;
                hi=x;
            }
        /* The old cursor cell shows a '_' overlay. If the cursor is no
         * longer exactly there, that cell must be redrawn with its real
         * character even when the row text itself is unchanged. */
        if(y==previous_cursor && previous_cursor_x>=0 &&
           !(y==cursor && previous_cursor_x==(int)grid.x)) {
            if(previous_cursor_x<lo) lo=previous_cursor_x;
            if(previous_cursor_x>hi) hi=previous_cursor_x;
        }
        if(hi<0) continue;
        if(draw_runs(c,w,gc,bg,y,lo,hi,line)) return -1;
        xt_clear_dirty_row(&grid,y);
        if(y==cursor && (int)grid.x>=lo && (int)grid.x<=hi) cursor_covered=1;
    }
    previous_view=grid.view;
    first_frame=0; previous_cursor=cursor;
    previous_cursor_x=cursor>=0 ? grid.x : -1;
    /* The '_' overlay is only needed when this frame overwrote the
     * cursor cell (full redraw or a span covering it) or the cursor
     * moved onto a cell no span touched; an untouched cursor cell
     * already shows it, so an unchanged frame emits nothing. */
    if(cursor>=0 && (cursor_covered || cursor_moved)) {
        /* A2-1470: the overlay is drawn in the default pen, not the
         * last run's colors. */
        if(xt_cur_fg!=xt_def_fg &&
           send_req(c,x11_req_change_gc(req,sizeof req,gc,X11_GC_Foreground,xt_def_fg))) return -1;
        xt_cur_fg=xt_def_fg;
        return send_req(c,x11_req_image_text8(req,sizeof req,w,gc,grid.x*cell_w,font_ascent+cursor*cell_h,"_"));
    }
    return 0;
}

/* A2-1470: allocate the 8-color palette before any window exists, so
 * no event can interleave with a reply. On any failure the palette
 * falls back to black/white extremes and monochrome output is
 * unchanged. Cost: 8 request/reply exchanges at startup. */
/* A2-1626: back in flat RAM (XT_NOINLINE, was XT_LC): with the printf core
 * gone the flat image has the room, and the overlay needs it for the
 * resolver. Cold: runs once at startup. */
static XT_NOINLINE void xt_alloc_palette(struct x11_conn *c) {
    static const unsigned char rgb[8][3]={
        {0,0,0},{205,0,0},{0,205,0},{205,205,0},
        {0,0,238},{205,0,205},{0,205,205},{229,229,229}};
    int i;
    xt_def_fg=c->setup.white_pixel; xt_def_bg=c->setup.black_pixel;
    xt_cur_fg=xt_def_fg; xt_cur_bg=xt_def_bg;
    for(i=0;i<8;i++) {
        uint32_t px=x11_alloc_color(c,(unsigned)rgb[i][0]*257u,
                                    (unsigned)rgb[i][1]*257u,
                                    (unsigned)rgb[i][2]*257u);
        xt_pal[i]=px==(uint32_t)-1 ? (i==7?xt_def_fg:xt_def_bg) : px;
    }
    xt_pal[0]=xt_def_bg; xt_pal[7]=xt_def_fg;
}
int main(int argc,char **argv) {
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fputs("usage: a2xterm [-d display] [-e command] [-q] [-f font]\n", stderr);
        return 0;
    }
    struct x11_conn c; struct net_status st;
    /* Event scratch reuses req[96..127]: child pipe bytes in req are
     * already fed to the grid, and draw() rewrites req afterwards.
     * A stack x11_event cost the last bytes of check-tool-stack room. */
    struct x11_event *evp = (struct x11_event *)(req + 96);
    uint32_t win,gc,bg,font,cw[2]; int to[2],from[2],pid,n,i,dirty=1,status; unsigned char pending_expose=0;
    /* A2-1411: the spawn action block lives in req (idle between setup and
     * the event loop) -- an 11-byte frame saving that brings main's soft
     * stack under check-tool-stack's frame + 256 B room rule. */
    unsigned char *actions = req;
    char *av[4]; const char *display=0,*cmd=0,*fontname=0; int query=0;
    unsigned fontlen=5;   /* "fixed", the A2-1047 default */
    /* Connect errors reuse the idle req scratch (pre-first-frame):
     * a 128 B err[] in main broke check-tool-stack after A2-1047. */
    for(i=1;i<argc;i++) {
        if(!strcmp(argv[i],"-d") && i+1<argc) display=argv[++i];
        else if(!strcmp(argv[i],"-e") && i+1<argc) cmd=argv[++i];
        else if(!strcmp(argv[i],"-q")) query=1;
        /* A2-1256: -f <font> selects a readable server font; its metrics
         * are queried before the window is mapped (like -q). */
        else if(!strcmp(argv[i],"-f") && i+1<argc &&
                (fontlen=(unsigned)strlen(argv[++i])) && fontlen<=X11_FONT_NAME_MAX)
            fontname=argv[i];
        else {fputs("usage: a2xterm [-d display] [-e command] [-q] [-f font]\n",stderr); return 2;}
    }
#ifndef A2XTERM_HOST
    /* A2-1626: resolve the display host over the chip (/etc/hosts -> W5100
     * DNS). A2-1614 measured the flat-linked resolver at +9,566 B against
     * 1,429 B of heap-gate room; here the resolver's code is in .lc.text (see
     * the top of this file) and the printf core is gone from the link, so the
     * flat image shrank. The resolved display lives in req[80..127] (connect
     * errors use req[0..79]). A name the chip cannot place keeps the gateway
     * path: net_open falls back to a2netgw, which resolves it host-side. */
    if(display) {
        n=xt_display_res(display,maux_resolve_literal,(char *)req+80,48);
        if(n>0) display=(const char *)req+80;
        else if(n<0) {
            /* fputs, not fprintf: the print core is ~4 KiB of this image */
            fputs("a2xterm: cannot resolve ",stderr); fputs(display,stderr);
            fputs(" over the chip; trying the gateway\n",stderr);
        }
    }
#endif
    if(x11_connect(&c,display,0,0,0,(char *)req,80)) {
        fputs("a2xterm: ",stderr); fputs((char *)req,stderr); fputc('\n',stderr); return 1;
    }
#ifdef A2XTERM_HOST
    host_xfd=c.fd;
#endif
    xt_alloc_palette(&c);   /* A2-1470: before the window/GCs exist */
    font=x11_new_id(&c);
    if(!query) xt_builtin_keymap(keymap);   /* -f alone still types from the builtin map */
    if(query || fontname) {
        if((query && x11_keyboard_map(&c,keymap)) ||
           x11_fixed_font(&c,font,fontname?fontname:"fixed",(unsigned char)fontlen,
                          &cell_w,&cell_h,&font_ascent)) {
            fputs("a2xterm: keyboard or font query failed\n",stderr); x11_close(&c); return 1;
        }
    } else {
        /* A2-1047 zero-query startup: built-in 8x13 metrics; OpenFont
         * still loads "fixed" (no reply). */
        cell_w=XT_CELL_W; cell_h=XT_CELL_H; font_ascent=XT_FONT_ASCENT;
        memset(req,0,20); req[0]=45; req[2]=5; x11_put32(req+4,font);
        x11_put16(req+8,5); memcpy(req+12,"fixed",5);
        if(send_req(&c,20)) {
            fputs("a2xterm: fixed font open failed\n",stderr); x11_close(&c); return 1;
        }
    }
    win=x11_new_id(&c);gc=x11_new_id(&c);bg=x11_new_id(&c);
    cw[0]=c.setup.black_pixel;cw[1]=X11_EV_MASK_Exposure|X11_EV_MASK_KeyPress|X11_EV_MASK_Structure;
    if(send_req(&c,x11_req_create_window(req,sizeof req,win,c.setup.root,10,10,XT_COLS*cell_w,XT_ROWS*cell_h,1,X11_CopyFromParent,0,X11_CW_BackPixel|X11_CW_EventMask,cw)) ||
       send_req(&c,x11_req_create_gc(req,sizeof req,gc,win,X11_GC_Foreground|X11_GC_Background,c.setup.white_pixel,c.setup.black_pixel,1)) ||
       send_req(&c,x11_req_create_gc(req,sizeof req,bg,win,X11_GC_Foreground,c.setup.black_pixel,0,1)) ||
       send_req(&c,x11_req_change_gc(req,sizeof req,gc,X11_GC_Font,font)) ||
       /* A2-1379: pin the window to one terminal size before it maps. */
       send_req(&c,x11_req_set_wm_normal_hints(req,sizeof req,win,XT_COLS*cell_w,XT_ROWS*cell_h)) ||
       send_req(&c,x11_req_map_window(req,sizeof req,win))) {x11_close(&c);return 1;}
    {
        int wr_fd, rd_fd;      /* to the child / from the child */
#ifdef A2XTERM_HOST
        if(maux_pipe(to)<0) {x11_close(&c);return 1;}
        if(maux_pipe(from)<0) {
            close(to[0]);close(to[1]);x11_close(&c);return 1;
        }
        wr_fd=to[1]; rd_fd=from[0];
        av[0]="/bin/sh";
        av[1]=cmd?"-c":"-i"; av[2]=(char *)cmd; av[3]=0;
        actions[0]=MAUX_FDACT_DUP; actions[1]=0; actions[2]=to[0];
        actions[3]=MAUX_FDACT_DUP; actions[4]=1; actions[5]=from[1];
        actions[6]=MAUX_FDACT_DUP; actions[7]=2; actions[8]=from[1];
        actions[9]=MAUX_FDACT_END; actions[10]=0;
        pid=maux_spawn(av[0],av,actions,maux_environ);
        close(to[0]);close(from[1]);
        if(pid<0) {
            close(to[1]);close(from[0]);x11_close(&c);return 1;
        }
#else
        /* A2-1383: PTY slave for the shell child. No "-i": stdin is a
         * tty, so msh stages raw mode itself and registers fg jobs
         * for kernel ^C. Keys go through pr_to_master (Enter -> the
         * $8D commit byte, ^C plain so the kernel signals). */
        int slave=-1;
        if(pty_open_any(&wr_fd,&slave,0)<0) {
            fputs("a2xterm: no free PTY pair\n",stderr); x11_close(&c); return 1;
        }
        rd_fd=wr_fd;
        av[0]="/bin/msh";
        if(cmd) { av[1]="-c"; av[2]=(char *)cmd; av[3]=0; }
        else { av[1]=0; av[2]=0; av[3]=0; }
        actions[0]=MAUX_FDACT_DUP; actions[1]=0; actions[2]=slave;
        actions[3]=MAUX_FDACT_DUP; actions[4]=1; actions[5]=slave;
        actions[6]=MAUX_FDACT_DUP; actions[7]=2; actions[8]=slave;
        actions[9]=MAUX_FDACT_END; actions[10]=0;
        pid=maux_spawn(av[0],av,actions,maux_environ);
        close(slave);
        if(pid<0) {
            close(wr_fd);x11_close(&c);return 1;
        }
#endif
        to[1]=wr_fd; from[0]=rd_fd;   /* the loop below uses to[]/from[] */
    }
    xt_init(&grid);
    for(;;) {
        /* A2-1399: no 60 Hz deadline. A //e with neither an AppleMouse nor
         * a Mockingboard has no timer source, so a deadline-bearing
         * SYS_POLL answers ERR_NOSYS and the loop broke before the child's
         * first output (no frame, clean rc 0). Block on whichever comes
         * first instead: the child's PTY and the X11 socket. c.fd is a net
         * HANDLE, not a kernel fd, so ask the net layer for the real one. */
#ifdef A2XTERM_HOST
        int has_event, ready=maux_poll(MAUX_POLL_FD(from[0]),(unsigned long)clock()+1UL);
#else
        /* A2-1421: the frame transport is pull-only -- the gateway never
         * pushes, and the credit window is granted by an exchange -- so
         * every iteration asks (net_poll, one frame exchange on the
         * serial transport) and then waits at most one //e frame.  A
         * tick deadline is meaningless on a machine with no timer source:
         * PRC_POLL's tickless fallback busy-waits the deadline's low byte
         * frames on the VBL softswitch and reports its 0 timeout. */
        int np=net_poll();
        unsigned char wmask=(unsigned char)MAUX_POLL_FD(from[0]);
        int has_event, nfd=net_poll_fd();
        int ready;
        if(nfd>=0 && nfd<8) wmask|=(unsigned char)MAUX_POLL_FD(nfd);
        ready=maux_poll(wmask, clock()<0 ? 1UL : (unsigned long)clock()+1UL);
#endif
        if(ready<0) break;
        /* A2-1509: the mask carries the X11 socket as well (A2-1421), so
         * read the PTY only when its OWN bit is set.  A blocking PTY read
         * on an X-socket wake wedged when the server had sent its bytes
         * and closed while the child sat quiet: check-net-raw's a2xterm
         * never reached the event read that sees the EOF. */
        if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0]))) {
            n=read(from[0],req,sizeof req);
            if(n<=0) break;
            grid.view=0;
            for(i=0;i<n;i++) xt_feed(&grid,req[i]&127);
            dirty=1;
        }
        if(net_status(&st)<0 || !st.connected) break;
        /* A2-1418: attempt the read every iteration.  On the target the
         * 0-timeout read now pumps the frame transport's credit window
         * with one status exchange and returns 0 immediately when
         * nothing waits (x11_read_event), so it cannot block -- and it
         * is what lets the host's key burst through at all.  A 0 return
         * must fall through to the draw below, not continue. */
#ifdef A2XTERM_HOST
        has_event=st.avail>=32;
#else
        /* A2-1421: the pump's own IN bit is the readiness signal; the
         * poll's net-fd bit can also be set when the line already holds
         * the burst.  st.avail (a status-frame count) only helps for
         * large chip-transport bursts. */
        has_event=(st.avail>=32) || (np>=0 && (np & NET_POLL_IN))
                  || (nfd>=0 && nfd<8 && (ready & (int)MAUX_POLL_FD(nfd)));
#endif
        if(has_event) {
            int event = x11_read_event(&c,evp,0);
            if(event<0) break;
#ifdef A2XTERM_HOST
            if(!event) continue;
#endif
            if(event && evp->type==0) break;
            /* A2-1392 (fold A2-1457): coalesce a queued Expose burst
             * into one full repaint (pending_expose holds until the
             * last queued Expose, count==0, releases it). A
             * ConfigureNotify resize is likewise one full frame. */
            if(event && evp->type==X11_EV_Expose) {
                first_frame=1; dirty=1; pending_expose=(unsigned char)evp->count;
            } else if(event && evp->type==X11_EV_ConfigureNotify) {
                dirty=1;
            }
            if(event && evp->type==X11_EV_KeyPress) {
                unsigned sym=keymap[evp->detail][(evp->state&1)?1:0];
                if(!sym) sym=keymap[evp->detail][0];
                if(sym==0xff55 || sym==0xff56) {
                    if(sym==0xff55 && grid.view<grid.count) grid.view++;
                    if(sym==0xff56 && grid.view) grid.view--;
                    dirty=1; continue;
                }
                {
                    char out[3]; int len=xt_key(sym,evp->state,out);
#ifndef A2XTERM_HOST
                    if(len) {
                        unsigned char mout[3];
                        unsigned mn=pr_to_master(&xt_pr,(unsigned char *)out,(unsigned)len,mout);
                        if(mn && write(to[1],mout,mn)!=(int)mn) break;
                    }
#else
                    if(len && write(to[1],out,len)!=len) break;
#endif
                }
            }
        }
        if(dirty && !xt_expose_pending(pending_expose)) { if(draw(&c,win,gc,bg)) break; dirty=0; }
        (void)maux_poll(0,(unsigned long)clock()+1UL);
    }
#ifndef A2XTERM_HOST
    close(to[1]);            /* the one master fd (rd == wr) */
#else
    close(to[1]);close(from[0]);
#endif
    x11_close(&c);
    (void)waitpid(pid,&status,0);
    return 0;
}
