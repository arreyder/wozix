/* Inspect or configure a W5100 without scanning unrelated slots. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#define REG(a) (*(volatile unsigned char *)(a))
#define RDCASE(s,b) case s: switch(reg) { \
    case 0:return REG(b); case 1:return REG((b)+1); \
    case 2:return REG((b)+2); default:return REG((b)+3); }
#define STORE(a) __asm__ volatile("sta " a :: "a"(v) : "memory")
#define WRCASE(s,a,b,c,d) case s: switch(reg) { \
    case 0:STORE(a);break; case 1:STORE(b);break; \
    case 2:STORE(c);break; default:STORE(d);break; } break

/* Every store has a constant address. Indexed stores to W5100 data ports can
 * perform a dummy read and advance the chip's indirect address unexpectedly. */
static unsigned char rd(unsigned char slot, unsigned char reg) {
    switch(slot) {
    RDCASE(1,0xC094) RDCASE(2,0xC0A4) RDCASE(3,0xC0B4) RDCASE(4,0xC0C4)
    RDCASE(5,0xC0D4) RDCASE(6,0xC0E4) RDCASE(7,0xC0F4)
    default:return 0;
    }
}
static __attribute__((noinline)) void wr(unsigned char slot, unsigned char reg, unsigned char v) {
    switch(slot) {
    WRCASE(1,"$C094","$C095","$C096","$C097");
    WRCASE(2,"$C0A4","$C0A5","$C0A6","$C0A7");
    WRCASE(3,"$C0B4","$C0B5","$C0B6","$C0B7");
    WRCASE(4,"$C0C4","$C0C5","$C0C6","$C0C7");
    WRCASE(5,"$C0D4","$C0D5","$C0D6","$C0D7");
    WRCASE(6,"$C0E4","$C0E5","$C0E6","$C0E7");
    WRCASE(7,"$C0F4","$C0F5","$C0F6","$C0F7");
    }
}
static int ip(const char *s, unsigned char out[4]) {
    int i;
    for(i=0;i<4;i++) {
        unsigned n=0, digits=0;
        while(*s>='0' && *s<='9') {
            n=n*10+(unsigned)(*s++-'0');
            if(++digits>3 || n>255) return -1;
        }
        if(!digits || (i<3 && *s++!='.')) return -1;
        out[i]=(unsigned char)n;
    }
    return *s ? -1 : 0;
}
static int hex(char c) {
    if(c>='0' && c<='9') return c-'0';
    if(c>='a' && c<='f') return c-'a'+10;
    if(c>='A' && c<='F') return c-'A'+10;
    return -1;
}
static int mac(const char *s, unsigned char out[6]) {
    int i,a,b;
    for(i=0;i<6;i++) {
        if(!s[0] || !s[1] || (a=hex(s[0]))<0 || (b=hex(s[1]))<0) return -1;
        out[i]=(unsigned char)(a*16+b); s+=2;
        if(i<5 && *s++!=':') return -1;
    }
    return *s ? -1 : 0;
}
static void print_ip(const unsigned char *p) {
    printf("%u.%u.%u.%u",p[0],p[1],p[2],p[3]);
}
/* __init records the selected slot in dmesg. The resident LC driver has no
 * userland syscall, so consume that bounded boot record rather than probe
 * every slot a second time. An explicit --slot is an operator override. */
static int detected_slot(void) {
    static const char tag[]="Driver w5100: W5100 slot ";
    unsigned char buf[96];
    unsigned matched=0, i;
    int fd=open("/var/log/dmesg",O_RDONLY), n;
    if(fd<0) return 0;
    while((n=read(fd,buf,sizeof buf))>0) {
        for(i=0;i<(unsigned)n;i++) {
            unsigned char c=buf[i]&127;
            if(matched==sizeof tag-1) {
                close(fd);
                return c>='1' && c<='7' ? c-'0' : 0;
            }
            matched=(c==(unsigned char)tag[matched]) ? matched+1 : (c==(unsigned char)tag[0]);
        }
    }
    close(fd);
    return 0;
}
int main(int argc,char **argv) {
    unsigned char slot=0, mr, hi, lo, a,b,c, flags, cfg[18], check[18];
    int i, set=0, ok;
    if(argc>=3 && !strcmp(argv[1],"--slot")) {
        if(strlen(argv[2])!=1 || argv[2][0]<'1' || argv[2][0]>'7') {
            fputs("w5100ctl: slot must be 1..7\n",stderr); return 2;
        }
        slot=(unsigned char)(argv[2][0]-'0'); argv+=2; argc-=2;
    }
    if(argc==6 && !strcmp(argv[1],"set")) {
        if(ip(argv[2],cfg+14) || ip(argv[3],cfg+4) || ip(argv[4],cfg) || mac(argv[5],cfg+8)) {
            fputs("w5100ctl: invalid address\n",stderr); return 2;
        }
        if(geteuid()!=0) { fputs("w5100ctl: root required\n",stderr); return 1; }
        set=1;
    } else if(argc!=1) {
        fputs("usage: w5100ctl [--slot 1..7] [set IP MASK GW MAC]\n",stderr); return 2;
    }
    if(!slot) slot=(unsigned char)detected_slot();
    if(!slot) { fputs("w5100ctl: device absent or readback failed\n",stderr); return 1; }
    /* The driver and utility share the indirect address registers. Prevent a
     * timer-driven context switch until the saved registers are restored. The
     * flags travel in a variable, so no compiler spill can interleave with a
     * byte this code left on the hardware stack. */
    __asm__ volatile("php\n\tpla\n\tsei" : "=a"(flags) :: "cc", "memory");
    mr=rd(slot,0)&0x7f; hi=rd(slot,1); lo=rd(slot,2);
    wr(slot,0,3); wr(slot,1,0); wr(slot,2,0x17);
    a=rd(slot,3); b=rd(slot,3); c=rd(slot,3);
    ok=(a==7 && b==0xd0 && c==8);
    if(ok) {
        wr(slot,1,0); wr(slot,2,1);
        if(set) for(i=0;i<18;i++) wr(slot,3,cfg[i]);
        wr(slot,1,0); wr(slot,2,1);
        for(i=0;i<18;i++) check[i]=rd(slot,3);
        if(set && memcmp(cfg,check,18)) ok=0;
    }
    wr(slot,1,hi); wr(slot,2,lo); wr(slot,0,mr);
    __asm__ volatile("pha\n\tplp" :: "a"(flags) : "cc", "memory");
    if(!ok) { fputs("w5100ctl: device absent or readback failed\n",stderr); return 1; }
    printf("slot %u ip ",slot); print_ip(check+14);
    fputs(" mask ",stdout); print_ip(check+4);
    fputs(" gw ",stdout); print_ip(check);
    printf(" mac %02x:%02x:%02x:%02x:%02x:%02x\n",check[8],check[9],check[10],check[11],check[12],check[13]);
    return 0;
}
