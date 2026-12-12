/* a2xterm prototype: remote X11 terminal with pipe-connected msh. */
#include <maux.h>
#include <net.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../../os/maux/x11/x11_client.h"
#include "a2xterm_core.h"

static struct xt_grid grid;
static unsigned char req[128];
static char row[XT_COLS+1];

static int send_req(struct x11_conn *c,int n) {
    return n<0 || x11_send_buf(c,req,n)<0 ? -1:0;
}
static int draw(struct x11_conn *c,uint32_t w,uint32_t gc,uint32_t bg) {
    int y;
    short r[4]={0,0,640,384};
    if(send_req(c,x11_req_poly_rectangle(req,sizeof req,w,bg,1,r,1))) return -1;
    for(y=0;y<XT_ROWS;y++) {
        memcpy(row,xt_line(&grid,y),XT_COLS); row[XT_COLS]=0;
        if(send_req(c,x11_req_image_text8(req,sizeof req,w,gc,0,13+y*16,row))) return -1;
    }
    if(!grid.view)
        return send_req(c,x11_req_image_text8(req,sizeof req,w,gc,
                        grid.x*8,13+grid.y*16,"_"));
    return 0;
}
int main(int argc,char **argv) {
    struct x11_conn c; struct net_status st; struct x11_event ev;
    uint32_t win,gc,bg,cw[2]; int to[2],from[2],pid,n,i,dirty=1,status;
    char *av[4],err[128]; const char *display=0,*cmd=0;
    for(i=1;i<argc;i++) {
        if(!strcmp(argv[i],"-d") && i+1<argc) display=argv[++i];
        else if(!strcmp(argv[i],"-e") && i+1<argc) cmd=argv[++i];
        else {fputs("usage: a2xterm [-d display] [-e command]\n",stderr); return 2;}
    }
    if(x11_connect(&c,display,0,0,0,err,sizeof err)) {fprintf(stderr,"a2xterm: %s\n",err);return 1;}
    win=x11_new_id(&c);gc=x11_new_id(&c);bg=x11_new_id(&c);
    cw[0]=c.setup.black_pixel;cw[1]=X11_EV_MASK_Exposure|X11_EV_MASK_KeyPress;
    if(send_req(&c,x11_req_create_window(req,sizeof req,win,c.setup.root,10,10,640,384,1,X11_CopyFromParent,0,X11_CW_BackPixel|X11_CW_EventMask,cw)) ||
       send_req(&c,x11_req_create_gc(req,sizeof req,gc,win,X11_GC_Foreground|X11_GC_Background,c.setup.white_pixel,c.setup.black_pixel,1)) ||
       send_req(&c,x11_req_create_gc(req,sizeof req,bg,win,X11_GC_Foreground,c.setup.black_pixel,0,1)) ||
       send_req(&c,x11_req_map_window(req,sizeof req,win))) {x11_close(&c);return 1;}
    if(pipe(to)<0 || pipe(from)<0) {x11_close(&c);return 1;}
    pid=fork();
    if(pid<0) {x11_close(&c);return 1;}
    if(!pid) {
        dup2(to[0],0);dup2(from[1],1);dup2(from[1],2);
        close(to[0]);close(to[1]);close(from[0]);close(from[1]);
        av[0]="/bin/msh"; av[1]=cmd?"-c":"-i"; av[2]=(char *)cmd; av[3]=0;
        execv(av[0],av);_exit(127);
    }
    close(to[0]);close(from[1]);xt_init(&grid);
    for(;;) {
        if(maux_poll(MAUX_POLL_FD(from[0]),(unsigned long)clock()+1UL)>0) {
            n=read(from[0],req,sizeof req);
            if(n<=0) break;
            grid.view=0;
            for(i=0;i<n;i++) xt_feed(&grid,req[i]&127);
            dirty=1;
        }
        if(net_status(&st)<0 || !st.connected) break;
        if(st.avail>=32 && x11_read_event(&c,&ev,0)>0) {
            if(ev.type==X11_EV_Expose) dirty=1;
            if(ev.type==X11_EV_KeyPress) {
                if(ev.detail==112 || ev.detail==117) {
                    if(ev.detail==112 && grid.view<grid.count) grid.view++;
                    if(ev.detail==117 && grid.view) grid.view--;
                    dirty=1; continue;
                }
                char ch=(char)key(ev.detail,ev.state);
                if(ch) (void)write(to[1],&ch,1);
                else {
                    const char *arrow = 0;
                    if(ev.detail==111) arrow="\033[A";
                    if(ev.detail==116) arrow="\033[B";
                    if(ev.detail==114) arrow="\033[C";
                    if(ev.detail==113) arrow="\033[D";
                    if(arrow) (void)write(to[1],arrow,3);
                }
            }
        }
        if(dirty) { if(draw(&c,win,gc,bg)) break; dirty=0; }
        (void)maux_poll(0,(unsigned long)clock()+1UL);
    }
    close(to[1]);close(from[0]);x11_close(&c);
    (void)waitpid(pid,&status,0);
    return 0;
}
