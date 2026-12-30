/* Read DOS-order 35-track DOS 3.3 images. B/A/I headers supply payload length. */

#include "cli_help.h"
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>

#define SECTOR 256
static unsigned char cat[SECTOR], ts[SECTOR], data[SECTOR], seen[70];
static int fd;
static int getsec(unsigned t,unsigned s,unsigned char *out) {
    long at;
    int n,done=0;
    if(t>=35 || s>=16) return -1;
    at=((long)t*16+s)*256;
    if(lseek(fd,at,SEEK_SET)!=at) return -1;
    while(done<SECTOR) {
        n=read(fd,out+done,SECTOR-done);
        if(n<=0) return -1;
        done+=n;
    }
    return 0;
}
static int mark(unsigned t,unsigned s) {
    unsigned n=t*16+s;
    if(t>=35 || s>=16 || (seen[n>>3] & (1u<<(n&7)))) return -1;
    seen[n>>3]|=(unsigned char)(1u<<(n&7)); return 0;
}
static void name_of(const unsigned char *e,char name[31]) {
    /* A2-1797: single pass remembering the last non-space index
     * (was copy-all-30 then a separate trim scan). */
    int i,end=-1;
    for(i=0;i<30;i++) {
        char c=(char)(e[i+3]&127);
        name[i]=c;
        if(c!=' ') end=i;
    }
    name[end+1]=0;
}
static int same_name(const char *a,const char *b) {
    while(*a && *b) {
        if(toupper((unsigned char)*a++)!=toupper((unsigned char)*b++)) return 0;
    }
    return *a==*b;
}
/* A2-1797: -l lines assembled in a 512 B buffer, one write per flush
 * (was a printf per entry); byte-identical to "%02X %5u %s\n". */
static char lbuf[512];
static unsigned llen;
static const char hexd2[]="0123456789ABCDEF";
static void lflush(void) {
    if(llen) {
        unsigned n=0;
        while(n<llen) {
            int k=write(1,lbuf+n,llen-n);
            if(k<=0) break;
            n+=(unsigned)k;
        }
        llen=0;
    }
}
static int write_bytes(int out,const unsigned char *p,unsigned size) {
    unsigned n=0; int k;
    while(n<size) {k=write(out,p+n,size-n);if(k<=0)return -1;n+=(unsigned)k;}
    return 0;
}
static int extract(unsigned track,unsigned sector,unsigned type,const char *path) {
    unsigned next_t,next_s,i,offset,logical=0,skip=0;
    unsigned remaining=0; int sized=(type==4 || type==1 || type==2),first=1;
    int out=open(path,O_WRONLY|O_CREAT|O_EXCL,0644),ok=-1;
    if(out<0) {perror(path);return -1;}
    memset(seen,0,sizeof seen);
    while(track) {
        if(mark(track,sector)||getsec(track,sector,ts)) goto done;
        next_t=ts[1]; next_s=ts[2]; offset=ts[5]|((unsigned)ts[6]<<8);
        if(offset<logical || offset>560) goto done;
        memset(data,0,sizeof data);
        while(logical<offset) {
            if(sized && first) goto done;
            if(sized && remaining<SECTOR) {if(write_bytes(out,data,remaining))goto done;remaining=0;break;}
            if(write_bytes(out,data,SECTOR))goto done;
            if(sized) remaining-=SECTOR;
            logical++;
        }
        if(sized && !first && !remaining) break;
        for(i=0;i<122;i++) {
            unsigned t=ts[12+i*2],s=ts[13+i*2],j;
            if(!t && !s) {
                for(j=i+1;j<122 && !ts[12+j*2] && !ts[13+j*2];j++);
                if(j==122 && !next_t) break;
                memset(data,0,sizeof data);
            } else if(getsec(t,s,data)) goto done;
            if(logical>=560) goto done;
            skip=0;
            if(first && sized) {
                skip=type==4 ? 4 : 2;
                remaining=type==4 ? (unsigned)data[2]|((unsigned)data[3]<<8)
                                  : (unsigned)data[0]|((unsigned)data[1]<<8);
            }
            first=0;
            if(sized) {
                unsigned n=SECTOR-skip;
                if(n>remaining) n=remaining;
                if(write_bytes(out,data+skip,n)) goto done;
                remaining-=n;
            } else if(write_bytes(out,data,SECTOR)) goto done;
            logical++;
            if(sized && !remaining) break;
        }
        if(sized && !first && !remaining) break;
        track=next_t;sector=next_s;
    }
    if(sized && (first || remaining)) goto done;
    ok=0;
done:
    if(close(out)<0) ok=-1;
    if(ok) {unlink(path);fprintf(stderr,"dos33cp: invalid or unreadable file\n");}
    return ok;
}
int main(int argc,char **argv) {
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr,"usage: dos33cp -l image | -x image name output\n");
        return 0;
    }
    unsigned track,sector,nt,ns,i; char name[31]; int list;
    if(argc<3 || (strcmp(argv[1],"-l") && strcmp(argv[1],"-x"))) {
        fprintf(stderr,"usage: dos33cp -l image | -x image name output\n");return 2;
    }
    list=!strcmp(argv[1],"-l");
    if((list && argc!=3) || (!list && argc!=5)) return 2;
    fd=open(argv[2],O_RDONLY);if(fd<0) {perror(argv[2]);return 1;}
    if(getsec(17,0,cat) || cat[0x34]!=35 || cat[0x35]!=16 ||
       cat[0x36]!=0 || cat[0x37]!=1) {fprintf(stderr,"dos33cp: invalid VTOC\n");return 1;}
    track=cat[1];sector=cat[2];memset(seen,0,sizeof seen);
    while(track) {
        if(mark(track,sector)||getsec(track,sector,cat)) {if(list) lflush();fprintf(stderr,"dos33cp: invalid catalog\n");return 1;}
        nt=cat[1];ns=cat[2];
        for(i=0;i<7;i++) {
            const unsigned char *e=cat+11+i*35;
            if(e[0]==0 || e[0]==255) continue;
            name_of(e,name);
            if(list) {
                unsigned v=(unsigned)e[33]|((unsigned)e[34]<<8);
                char dig[6]; int nd=0,j;
                if(llen>sizeof lbuf-40) lflush();
                lbuf[llen++]=hexd2[e[2]>>4];
                lbuf[llen++]=hexd2[e[2]&15];
                lbuf[llen++]=' ';
                do { dig[nd++]=(char)('0'+(int)(v%10u)); v/=10u; } while(v);
                for(j=nd;j<5;j++) lbuf[llen++]=' ';
                while(nd>0) lbuf[llen++]=dig[--nd];
                lbuf[llen++]=' ';
                for(j=0;name[j];j++) lbuf[llen++]=name[j];
                lbuf[llen++]='\n';
            }
            else if(same_name(name,argv[3])) {int rc=extract(e[0],e[1],e[2]&127,argv[4]);close(fd);return rc?1:0;}
        }
        track=nt;sector=ns;
    }
    close(fd);
    if(!list) {fprintf(stderr,"dos33cp: file not found\n");return 1;}
    lflush();
    return 0;
}
