/* Run the linked LC driver on a W65C02 with a bounded W5100 socket model. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "vrEmu6502.h"

static uint8_t ram[65536], chip[32768], mode, arhi, arlo;
static int card_slot, bad_io, c3_access, checks, failures, hold_command, cogs3;
static unsigned slot_writes[8];
static unsigned inject_at, max_masked, last_ticks, ar_writes, dat_ops;
static bool decimal_enabled, contend;
static uint16_t g_init, g_entry, g_mb;
static uint16_t txread, rxwrite, rxread;
static VrEmu6502 *cpu;
static uint16_t word(unsigned a) { return (uint16_t)(chip[a] << 8 | chip[a+1]); }
static void putword(unsigned a, uint16_t v) { chip[a]=v>>8; chip[a+1]=v; }
static void rxbyte(uint8_t b) { chip[0x6000+(rxwrite++ & 2047)]=b; }

static void command(int sock, uint8_t cmd) {
    unsigned base = 0x400u + (unsigned)sock * 0x100u;
    uint16_t w = word(base + 0x24), n = (uint16_t)(w - txread);
    unsigned i;
    if (hold_command) { chip[base+1]=cmd; return; }
    if (cmd == 0x10 || cmd == 8) chip[base+3]=0;  /* CLOSE / FIN close */
    if (cmd == 2) chip[base+3]=0x14;             /* LISTEN */
    if (cmd == 1) chip[base+3]=chip[base]==1 ? 0x13 : chip[base]==3 ? 0x32 : 0x22;
    if (cmd == 4) chip[base+3]=0x17;
    if (cmd == 0x20 && sock == 0) {
        if (chip[base] == 2) {
            const uint8_t hdr[] = {10,42,0,1,0x12,0x34,(uint8_t)(n>>8),(uint8_t)n};
            for (i=0;i<8;i++) rxbyte(hdr[i]);
        } else if (chip[base] == 3) {
            /* A2-1636: real Sn_MR_IPRAW RX framing (W5100 datasheet 5.2.3):
             * peer IP(4), length(2), then the IP payload alone. */
            const uint8_t hdr[] = {10,42,0,7,(uint8_t)(n>>8),(uint8_t)n};
            for (i=0;i<6;i++) rxbyte(hdr[i]);
        }
        while (txread != w) rxbyte(chip[0x4000+(txread++ & 2047)]);
        putword(base+0x26, (uint16_t)(rxwrite-rxread));
        chip[base+2] |= 0x10;
    }
    if (cmd == 0x40 && sock == 0) {
        rxread=word(base+0x28);
        putword(base+0x26, (uint16_t)(rxwrite-rxread));
    }
    chip[base+1]=0;
}
static uint8_t readmem(uint16_t a, bool dbg) {
    unsigned slot, reg, at;
    if (!dbg && a >= 0xC300 && a < 0xC400) c3_access++;
    if (a < 0xC090 || a >= 0xC100 || dbg) return ram[a];
    slot=(a-0xC080)>>4; reg=a&15;
    if (cogs3 && slot==3 && reg==5) return 0xA2;    /* an A2CoGS in slot 3: its ID */
    if (reg<4 || reg>7) { bad_io++; return 0; }
    if ((int)slot != card_slot) return 0;
    if (reg==7) dat_ops++;
    if (reg==4) return mode;
    if (reg==5) return arhi;
    if (reg==6) return arlo;
    at=((unsigned)arhi<<8|arlo)&0x7fff;
    if (mode&2) { unsigned next=(at+1)&0x7fff; arhi=next>>8; arlo=next; }
    return chip[at];
}
static void writemem(uint16_t a, uint8_t v) {
    unsigned slot, reg, at;
    if (a < 0xC090 || a >= 0xC100) { ram[a]=v; return; }
    slot=(a-0xC080)>>4; reg=a&15;
    if (reg<4 || reg>7) { bad_io++; return; }
    slot_writes[slot]++;
    if ((int)slot != card_slot) return;
    if (reg==4) { mode=v; return; }
    if (reg==5) { arhi=v; ar_writes++; return; }
    if (reg==6) { arlo=v; ar_writes++; return; }
    dat_ops++;
    at=((unsigned)arhi<<8|arlo)&0x7fff;
    if (at>=0x400 && at<0x800 && (at&0xFF)==0x01) command((int)((at-0x400)>>8), v);
    else if (at>=0x400 && at<0x800 && (at&0xFF)==0x02) chip[at]&=(uint8_t)~v;
    else chip[at]=v;
    if (mode&2) { unsigned next=(at+1)&0x7fff; arhi=next>>8; arlo=next; }
}
static void check(bool ok, const char *s) {
    checks++;
    if (!ok) { fprintf(stderr,"FAIL %s\n",s); failures++; }
}
static void checkf(bool ok, const char *fmt, ...) {
    va_list ap;
    checks++;
    if (ok) return;
    failures++;
    if (failures > 40) return;
    fprintf(stderr, "FAIL ");
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}
static bool call(uint16_t addr, uint8_t op, bool irq_enabled) {
    /* Set a known stack and I flag, call, and stop before changing flags. */
    uint8_t stub[] = {0xA2,0xF0,0x9A, irq_enabled?0x58:0x78,
                      decimal_enabled?0xF8:0xD8, 0xA9,op,0x20,(uint8_t)addr,(uint8_t)(addr>>8),
                      0x4C,0x20,0x03};
    unsigned ticks=0, masked=0;
    static const uint8_t isr[] = {
        0x48,0xDA,0x5A,             /* PHA, PHX, PHY */
        0xE6,0x70,                  /* INC $70: IRQ observed */
        0xA5,0x48,0x48,             /* save a ProDOS zero-page byte */
        0xA9,0x55,0x85,0x48,0x68,0x85,0x48,
        0x7A,0xFA,0x68,0x40        /* PLY, PLX, PLA, RTI */
    };
    memcpy(ram+0x400,isr,sizeof isr);
    if (contend) {
        /* An IRQ caller tries STATUS while the interrupted SEND owns the
         * indirect pointer. Store returned carry in $71. */
        const uint8_t nested[] = {
            0xA9,6,0x20,(uint8_t)g_entry,(uint8_t)(g_entry>>8),
            0xA9,0,0x69,0,0x85,0x71,
            0x7A,0xFA,0x68,0x40
        };
        memcpy(ram+0x405,nested,sizeof nested);
        ram[0x71]=0;
    }
    ram[0xFFFE]=0; ram[0xFFFF]=4; ram[0x70]=0;
    memcpy(ram+0x300,stub,sizeof stub);
    vrEmu6502Reset(cpu);
    for (int i=0;i<8;i++) vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu,0x300);
    while (vrEmu6502GetPC(cpu)!=0x320 && ticks++<2000000) {
        *vrEmu6502Int(cpu) = inject_at && ticks>=inject_at && !ram[0x70]
                           ? IntRequested : IntCleared;
        vrEmu6502Tick(cpu);
        if (irq_enabled && (vrEmu6502GetStatus(cpu)&FlagI)) masked++;
    }
    *vrEmu6502Int(cpu)=IntCleared;
    last_ticks=ticks;
    if (irq_enabled && masked>max_masked) max_masked=masked;
    check(ticks<2000000,"bounded driver call");
    check(vrEmu6502GetStackPointer(cpu)==0xF0,"stack restored");
    check(!!(vrEmu6502GetStatus(cpu)&FlagI)==!irq_enabled,"interrupt state restored");
    check(!!(vrEmu6502GetStatus(cpu)&FlagD)==decimal_enabled,"decimal state restored");
    return !(vrEmu6502GetStatus(cpu)&FlagC);
}
static void reset_chip(void) {
    memset(chip,0,sizeof chip); mode=0; arhi=0x12; arlo=0x34;
    chip[0x17]=7; chip[0x18]=0xD0; chip[0x19]=8;
    putword(0x420,0x0800); txread=rxread=rxwrite=0x07FE;
    putword(0x424,txread); putword(0x428,rxread);
    bad_io=c3_access=hold_command=0;
    memset(slot_writes,0,sizeof slot_writes);
}

/* ---- A2-948: the streamed copy loops, the reason codes, drop, and the slot patching ---- */
#define BUF 0x3000
#ifndef STREAM_SEND_MAX
#define STREAM_SEND_MAX 5600
#define STREAM_RECV_MAX 6100
#endif
static uint8_t snap[sizeof chip];
static unsigned rsn(void) { return ram[g_mb+42]; }
static void place(unsigned off) {
    txread=rxread=rxwrite=(uint16_t)off;
    putword(0x424,(uint16_t)off); putword(0x428,(uint16_t)off);
    putword(0x426,0); putword(0x420,0x0800);
}
static void inject_raw(const uint8_t *d, unsigned n) {
    for (unsigned i=0;i<n;i++) rxbyte(d[i]);
    putword(0x426,(uint16_t)(rxwrite-rxread));
}
static void inject_udp(const uint8_t *d, unsigned n) {
    uint8_t h[8]={10,42,0,1,0x12,0x34,(uint8_t)(n>>8),(uint8_t)n};
    for (unsigned i=0;i<8;i++) rxbyte(h[i]);
    inject_raw(d,n);
}
static void inject_ipraw(const uint8_t *d, unsigned n) {
    uint8_t h[6]={10,42,0,9,(uint8_t)(n>>8),(uint8_t)n};
    for (unsigned i=0;i<6;i++) rxbyte(h[i]);
    inject_raw(d,n);
}
static void setbuffer_(unsigned a, unsigned len) {
    ram[g_mb+28]=(uint8_t)a; ram[g_mb+29]=(uint8_t)(a>>8); ram[g_mb+30]=(uint8_t)len;
}
/* A fresh chip with socket 0 open in the given mode (1 TCP, 2 UDP) on slot 3. */
static void setup(int protocol) {
    reset_chip(); card_slot=3; inject_at=0;
    call(g_init,0,false);
    ram[g_mb+19]=(uint8_t)protocol;
    ram[g_mb+20]=0x23; ram[g_mb+21]=0x45;
    memcpy(ram+g_mb+22,"\x0a\x2a\x00\x01\x12\x34",6);
    call(g_entry,1,true);
    if (protocol==1) call(g_entry,2,true);
}
/* Where a transfer may change the chip: the socket registers, and (for a send) the TX ring
 * bytes it was asked to write. Everything else must come out as it went in. */
static bool untouched(unsigned txoff, unsigned txlen, bool is_send) {
    for (unsigned a=0;a<sizeof chip;a++) {
        if (a>=0x400 && a<0x500) continue;
        if (is_send && a>=0x4000 && a<0x4800) {
            unsigned rel=((a-0x4000)-txoff)&0x7FF;
            if (rel<txlen) continue;
        }
        if (is_send && a>=0x6000 && a<0x6800) continue;   /* the model's own loopback */
        if (chip[a]!=snap[a]) return false;
    }
    return true;
}
static void sweep(int protocol) {
    static uint8_t pat[256];
    setup(protocol);
    for (unsigned L=1; L<=255; L++) {
        unsigned ks[]={1,2,3,4,5,6,7,8,9,L-1,L,L+1,L+7,L+8,L+9,L/2+1,L/2+9,255,256};
        unsigned offs[32], no=0;
        offs[no++]=0; offs[no++]=0x123;
        for (unsigned j=0;j<sizeof ks/sizeof *ks;j++)
            if (ks[j]>=1 && ks[j]<=0x7FF) offs[no++]=(0x800-ks[j])&0x7FF;
        for (unsigned j=0;j<no;j++) {
            unsigned off=offs[j], i; bool ok; uint16_t exp;
            for (i=0;i<L;i++) pat[i]=(uint8_t)(i*37+L*5+off*3+1);
            place(off);
            memset(chip+0x4000,0xA5,0x800);
            memcpy(ram+0x2000,pat,L); setbuffer_(0x2000,L);
            memcpy(snap,chip,sizeof chip);
            ok=call(g_entry,4,true);
            checkf(ok && word(0x424)==(uint16_t)(off+L) && rsn()==0,
                   "send proto=%d L=%u off=%u", protocol, L, off);
            for (i=0;i<L;i++)
                if (chip[0x4000+((off+i)&0x7FF)]!=pat[i]) break;
            checkf(i==L && untouched(off,L,true),
                   "TX ring bytes/neighbours proto=%d L=%u off=%u (byte %u)", protocol, L, off, i);
            memset(ram+BUF,0xEE,300); ram[BUF-1]=0x77; setbuffer_(BUF,L);
            memcpy(snap,chip,sizeof chip);
            ok=call(g_entry,5,true);
            exp=(uint16_t)(off+L+(protocol==2?8:protocol==3?6:0));
            checkf(ok && ram[g_mb+31]==L && !memcmp(ram+BUF,pat,L) && ram[BUF+L]==0xEE &&
                   ram[BUF-1]==0x77 && word(0x428)==exp && word(0x426)==0 && untouched(0,0,false),
                   "recv proto=%d L=%u off=%u (got %u, RX_RD %04x want %04x)", protocol, L, off,
                   ram[g_mb+31], word(0x428), exp);
        }
    }
}
/* The mailbox length is one byte. Time a TCP stream across successive
 * calls, including command overhead and the short final chunk. */
static void streams(void) {
    const unsigned lengths[]={1,2,3,4,5,7,255,512,1024};
    for (unsigned off=2045;off<=2048;off++) {
        for (unsigned k=0;k<sizeof lengths/sizeof *lengths;k++) {
            unsigned len=lengths[k];
            setup(1);
            place(off);
            for (unsigned i=0;i<len;i++) ram[BUF+i]=(uint8_t)(i*73+i/256+17);
            memset(ram+BUF+2048,0xCC,len+1);
            for (unsigned op=4;op<=5;op++) {
                unsigned ticks=0;
                for (unsigned pos=0;pos<len;) {
                    unsigned n=len-pos>255 ? 255 : len-pos;
                    setbuffer_(BUF+(op-4)*2048+pos,n);
                    bool ok=call(g_entry,op,true);
                    ticks+=last_ticks;
                    pos+=n;
                    checkf(ok && word(op==4?0x424:0x428)==off+pos &&
                           (op==4 || ram[g_mb+31]==n),
                           "stream op=%u off=%u pos=%u",op,off,pos);
                }
                if (off==2048 && len>=512)
                    printf("w5100: TCP %s %u B %u cycles %.3f cycles/B %.2f kB/s @1.023 MHz\n",
                           op==4?"TX":"RX",len,ticks,(double)ticks/len,1023.0*len/ticks);
            }
            checkf(!memcmp(ram+BUF,ram+BUF+2048,len) && ram[BUF+2048+len]==0xCC &&
                   !word(0x426),"stream payload off=%u len=%u",off,len);
        }
    }
}

static void extra_tests(void) {
    unsigned i, k;
    static uint8_t big[400];
    for (i=0;i<sizeof big;i++) big[i]=(uint8_t)(i*11+3);

    /* every length against every ring phase, both protocols */
    sweep(1); sweep(2); sweep(3);

    /* the whole path on every slot: the loops' own I/O operands are patched too, so a miss
     * would hit slot 3 (or the wrong slot) rather than the card */
    for (int slot=1;slot<=7;slot++) {
        for (int s=1;s<=7;s++) ram[0x31A+s]=1;
        ram[0x31A+slot]=0;
        reset_chip(); card_slot=slot; inject_at=0;
        checkf(call(g_init,0,false) && ram[g_mb]==slot, "slot %d discovered", slot);
        ram[g_mb+19]=2; ram[g_mb+20]=0x23; ram[g_mb+21]=0x45;
        memcpy(ram+g_mb+22,"\x0a\x2a\x00\x01\x12\x34",6);
        memset(slot_writes,0,sizeof slot_writes); dat_ops=0;
        checkf(call(g_entry,1,true), "slot %d open", slot);
        place(0x7F9);
        for (i=0;i<77;i++) ram[0x2000+i]=(uint8_t)(i*3+slot);
        setbuffer_(0x2000,77);
        checkf(call(g_entry,4,true), "slot %d send", slot);
        memset(ram+BUF,0,100); setbuffer_(BUF,100);
        checkf(call(g_entry,5,true) && ram[g_mb+31]==77 && !memcmp(ram+BUF,ram+0x2000,77),
               "slot %d receive", slot);
        for (int s=1;s<=7;s++)
            if (s!=slot) checkf(slot_writes[s]==0, "slot %d transfer wrote to slot %d", slot, s);
        checkf(dat_ops>=154 && bad_io==0 && c3_access==0, "slot %d: data port seen on the card", slot);
    }

    /* MR left in another state by someone else: the driver puts back indirect+auto-increment */
    setup(2); place(5);
    for (i=0;i<5;i++) {
        static const uint8_t mrs[]={0,1,2,0x11,0x13};
        mode=mrs[i]; arhi=0x55; arlo=0x55;
        memcpy(ram+0x2000,"mrmr!",5); setbuffer_(0x2000,5);
        checkf(call(g_entry,4,true) && mode==3, "send with MR=%02x", mrs[i]);
        setbuffer_(BUF,5); memset(ram+BUF,0,8);
        checkf(call(g_entry,5,true) && !memcmp(ram+BUF,"mrmr!",5), "receive with MR=%02x", mrs[i]);
    }

    /* the reason byte: 0 after a success, and the right code for each refusal */
    setup(2);
    checkf(call(g_entry,6,true) && rsn()==0, "status ok, reason 0");
    ram[g_mb+42]=0x99;
    checkf(call(g_entry,6,true) && rsn()==0, "a success clears an old reason");
    checkf(!call(g_entry,8,true) && rsn()==2, "operation 8: R_BADOP");
    checkf(!call(g_entry,255,true) && rsn()==2, "operation 255: R_BADOP");
    place(0); memset(ram+0xB000,0x5A,0x1000);
    static const struct { unsigned a, n; bool ok; } bufs[] = {
        {0x0100,1,false},{0x01FF,1,false},{0x0200,1,true},{0xBF01,255,true},{0xBF02,255,false},
        {0xBFFF,1,true},{0xBFFF,2,false},{0xBFFE,2,true},{0xC000,1,false},{0xC300,4,false},
        {0xD000,1,false},{0xFF00,200,false},{0xBEFF,255,true}};
    for (i=0;i<sizeof bufs/sizeof *bufs;i++) {
        place(0); setbuffer_(bufs[i].a,bufs[i].n);
        memcpy(snap,chip,sizeof chip);
        bool ok=call(g_entry,4,true);
        checkf(ok==bufs[i].ok && rsn()==(bufs[i].ok?0u:3u) && (bufs[i].ok || word(0x424)==0),
               "send buffer %04x+%u: %s reason %u", bufs[i].a, bufs[i].n, ok?"ok":"refused", rsn());
        place(0); inject_udp(big,1); setbuffer_(bufs[i].a,bufs[i].n);
        ok=call(g_entry,5,true);
        checkf(ok==bufs[i].ok && rsn()==(bufs[i].ok?0u:3u),
               "recv buffer %04x+%u: %s reason %u", bufs[i].a, bufs[i].n, ok?"ok":"refused", rsn());
    }
    ram[g_mb+19]=3;
    checkf(call(g_entry,1,true) && chip[0x400]==3 && chip[0x414]==1 && chip[0x403]==0x32,
           "open with mode 3 (IPRAW): Sn_PROTO=1 ICMP, SOCK_OPENED");
    ram[g_mb+19]=4;
    checkf(!call(g_entry,1,true) && rsn()==4, "open with mode 4: R_STATE");
    ram[g_mb+19]=0;
    checkf(!call(g_entry,1,true) && rsn()==4, "open with mode 0: R_STATE");
    setup(1); { ram[g_mb+19]=1; }
    reset_chip(); card_slot=3; call(g_init,0,false);
    ram[g_mb+19]=1; call(g_entry,1,true);               /* TCP in SOCK_INIT: not connected */
    place(0); setbuffer_(0x2000,5);
    checkf(!call(g_entry,4,true) && rsn()==4 && word(0x424)==0, "TCP send before connect: R_STATE");
    setup(2); place(0); putword(0x420,2); setbuffer_(0x2000,5);
    checkf(!call(g_entry,4,true) && rsn()==5 && word(0x424)==0, "full TX ring: R_NOSPACE");
    putword(0x420,5);
    checkf(call(g_entry,4,true) && rsn()==0, "exactly enough TX room is enough");
    putword(0x420,0x800); hold_command=1;
    checkf(!call(g_entry,3,true) && rsn()==6, "stuck command: R_TIMEOUT");
    hold_command=0;
    setup(2); place(0x40); setbuffer_(BUF,5); inject_udp(big,20);
    checkf(!call(g_entry,5,true) && rsn()==7 && word(0x428)==0x40, "UDP too big for the buffer: R_REFUSED, still pending");
    place(0x40); inject_raw(big,3); setbuffer_(BUF,5);
    checkf(!call(g_entry,5,true) && rsn()==7 && word(0x428)==0x40, "UDP shorter than a header: R_REFUSED");
    place(0x40); inject_udp(big,255); { uint8_t h[8]={10,42,0,1,0,1,1,0x2C}; place(0x80);
        inject_raw(h,8); inject_raw(big,300); setbuffer_(BUF,255); }
    checkf(!call(g_entry,5,true) && rsn()==7, "UDP over 255 bytes: R_REFUSED");
    ram[g_mb+19]=0; ram[0x31A]=0;
    checkf(!call(g_entry,5,true) && rsn()==4, "receive with nothing open and data pending: R_STATE");
    reset_chip(); card_slot=0; call(g_init,0,false);
    for (i=0;i<=7;i++)
        checkf(!call(g_entry,(uint8_t)i,true) && rsn()==1, "absent driver, op %u: R_ABSENT", i);

    /* drop: the way out for a datagram that will never fit */
    static const unsigned starts[]={0,0x7F0,0x7F8,0x7FF,0x123,0x7A0};
    for (k=0;k<sizeof starts/sizeof *starts;k++) {
        unsigned st=starts[k]; uint16_t want;
        setup(2); place(st); setbuffer_(BUF,5);
        inject_udp(big,100); inject_udp((const uint8_t*)"hello",5);
        checkf(!call(g_entry,5,true) && rsn()==7 && word(0x428)==(uint16_t)st, "head datagram refused at %04x", st);
        checkf(call(g_entry,7,true) && rsn()==0, "drop at %04x", st);
        want=(uint16_t)(st+108);
        checkf(word(0x428)==want && word(0x426)==13, "drop moves RX_RD past one datagram at %04x (%04x)", st, word(0x428));
        memset(ram+BUF,0,16);
        checkf(call(g_entry,5,true) && ram[g_mb+31]==5 && !memcmp(ram+BUF,"hello",5), "the next datagram arrives at %04x", st);
        checkf(word(0x428)==(uint16_t)(want+13), "and RX_RD ends at %04x", want+13);
        checkf(call(g_entry,7,true) && word(0x428)==(uint16_t)(want+13), "drop with nothing pending changes nothing");

        setup(1); place(st); inject_raw(big,57);
        checkf(call(g_entry,7,true) && word(0x428)==(uint16_t)(st+57) && word(0x426)==0, "TCP drop discards what is pending at %04x", st);

        setup(1); place(st); inject_raw(big,400); inject_raw(big,200);
        checkf(call(g_entry,7,true) && word(0x428)==(uint16_t)(st+600) && word(0x426)==0,
               "TCP drop of 600 bytes (a pending count over 255) at %04x", st);

        setup(2); place(st); { uint8_t h[8]={10,42,0,1,0,1,0,200}; inject_raw(h,8); inject_raw(big,12); }
        checkf(call(g_entry,7,true) && word(0x428)==(uint16_t)(st+20) && word(0x426)==0, "a header that claims more than there is: drop takes what there is at %04x", st);
    }
    /* A2-1636: Sn_MR_IPRAW 6-byte RX header [IP(4)][length(2)] */
    for (k=0;k<sizeof starts/sizeof *starts;k++) {
        unsigned st=starts[k]; uint16_t want;
        static const uint8_t echo[12]={0,0,0x55,0xAA,0x12,0x34,0,7,1,2,3,4};
        setup(3); place(st); setbuffer_(BUF,64);
        inject_ipraw(echo,12); inject_ipraw(echo,12);
        memset(ram+g_mb+32,0,8); memset(ram+BUF,0,16);
        checkf(call(g_entry,5,true) && ram[g_mb+31]==12 && !memcmp(ram+BUF,echo,12) &&
               !memcmp(ram+g_mb+32,"\x0a\x2a\x00\x09\x00\x0c",6) &&
               word(0x428)==(uint16_t)(st+18) && word(0x426)==18,
               "IPRAW recv strips 6-byte header, peer IP+len, one packet at %04x", st);
        checkf(call(g_entry,5,true) && ram[g_mb+31]==12 && word(0x428)==(uint16_t)(st+36) && word(0x426)==0,
               "IPRAW second packet framed by the header length at %04x", st);
        setup(3); place(st); setbuffer_(BUF,5);
        inject_ipraw(big,100); inject_ipraw(echo,12);
        checkf(!call(g_entry,5,true) && rsn()==7 && word(0x428)==(uint16_t)st, "IPRAW too big: refused, pending at %04x", st);
        checkf(call(g_entry,7,true) && rsn()==0, "IPRAW drop at %04x", st);
        want=(uint16_t)(st+106);
        checkf(word(0x428)==want && word(0x426)==18, "IPRAW drop moves RX_RD past header+payload at %04x (%04x)", st, word(0x428));
        setbuffer_(BUF,64);
        checkf(call(g_entry,5,true) && ram[g_mb+31]==12 && !memcmp(ram+BUF,echo,12) && word(0x428)==(uint16_t)(want+18),
               "IPRAW next packet intact after drop at %04x", st);
        setup(3); place(st); { uint8_t h[6]={10,42,0,9,0,200}; inject_raw(h,6); inject_raw(big,12); }
        checkf(call(g_entry,7,true) && word(0x428)==(uint16_t)(st+18) && word(0x426)==0,
               "IPRAW damaged header: drop takes what there is at %04x", st);
        setup(3); place(st); inject_raw(big,5); setbuffer_(BUF,64);
        checkf(!call(g_entry,5,true) && rsn()==7 && word(0x428)==(uint16_t)st, "IPRAW shorter than a header: refused at %04x", st);
        setup(3); place(st); inject_ipraw(big,0); setbuffer_(BUF,64);
        checkf(call(g_entry,5,true) && ram[g_mb+31]==0 && word(0x428)==(uint16_t)(st+6), "IPRAW empty payload consumes header at %04x", st);
    }
    setup(2); place(0x30); inject_raw(big,40); ram[g_mb+19]=0;
    checkf(!call(g_entry,7,true) && rsn()==4 && word(0x428)==0x30, "drop with nothing open: R_STATE");

    /* an interrupt at every cycle-phase of a wrapped 255-byte send and receive */
    unsigned fired=0;
    for (int protocol=1;protocol<=2;protocol++) {
        for (unsigned at=3; at<7000; at+=47) {
            setup(protocol); place(0x7F0);
            for (i=0;i<255;i++) ram[0x2000+i]=(uint8_t)(i*13+at);
            setbuffer_(0x2000,255); ram[0x48]=0x91; ram[0x49]=0x92;
            inject_at=at;
            bool ok=call(g_entry,4,true);
            fired+=ram[0x70];
            inject_at=0;
            memset(ram+BUF,0,260); setbuffer_(BUF,255);
            inject_at=at;
            ok = ok && call(g_entry,5,true);
            fired+=ram[0x70];
            inject_at=0;
            checkf(ok && ram[g_mb+31]==255 && !memcmp(ram+BUF,ram+0x2000,255) &&
                   ram[0x48]==0x91 && ram[0x49]==0x92,
                   "IRQ at cycle %u of a wrapped 255-byte round trip (proto %d)", at, protocol);
        }
    }
    checkf(fired>150, "the interrupt really did arrive during the transfers (%u)", fired);

    /* Interrupt a live wrapped ring transaction with a second entry. */
    setup(2); place(0x7F0);
    memcpy(ram+0x2000,big,255); setbuffer_(0x2000,255);
    inject_at=1200; contend=true; ar_writes=0;
    bool sent=call(g_entry,4,true);
    unsigned contested_writes=ar_writes;
    checkf(sent && ram[0x70]==1 && ram[0x71]==1, "nested STATUS is refused during SEND");
    contend=false; inject_at=0;
    setbuffer_(BUF,255);
    checkf(call(g_entry,5,true) && !memcmp(ram+BUF,big,255),
           "all 255 bytes survive the competing pointer access");
    setup(2); place(0x7F0); setbuffer_(0x2000,255); ar_writes=0;
    checkf(call(g_entry,4,true) && ar_writes==contested_writes,
           "competitor caused zero extra address writes (%u vs %u)",
           contested_writes, ar_writes);

    /* cost: one address setting per ring segment, then the data port alone */
    setup(2); place(0x100);
    for (i=0;i<255;i++) ram[0x2000+i]=(uint8_t)i;
    setbuffer_(0x2000,255); ar_writes=0; dat_ops=0;
    checkf(call(g_entry,4,true), "255-byte send for the count");
    unsigned send_ticks=last_ticks, send_ar=ar_writes;
    setbuffer_(BUF,255); ar_writes=0;
    checkf(call(g_entry,5,true), "255-byte receive for the count");
    unsigned recv_ticks=last_ticks, recv_ar=ar_writes;
    printf("w5100: 255-byte UDP send %u cycles (%u address writes), receive %u cycles (%u address writes)\n",
           send_ticks, send_ar, recv_ticks, recv_ar);
    checkf(send_ticks<STREAM_SEND_MAX, "255-byte send under %u cycles (%u)", STREAM_SEND_MAX, send_ticks);
    checkf(recv_ticks<STREAM_RECV_MAX, "255-byte receive under %u cycles (%u)", STREAM_RECV_MAX, recv_ticks);
    checkf(send_ar<=40 && recv_ar<=40, "the address registers are not rewritten per byte (%u, %u)", send_ar, recv_ar);
}

/* ---- A2-1296: kernel-socket (sk_*) UDP at a2flash DATA size ----
 * Drives the $E0FE hook directly: a 1034-byte datagram (a2flash.py DATA)
 * must move whole (SK_UDP_CAP), and a write after a read must be
 * addressed to the datagram's sender, not only to the peer from open. */
static bool callx(uint16_t addr, uint8_t op, uint8_t x) {
    uint8_t stub[] = {0xA2,0xF0,0x9A, 0x58, 0xD8, 0xA2,x, 0xA9,op,0x20,(uint8_t)addr,(uint8_t)(addr>>8),
                      0x4C,0x20,0x03};
    unsigned ticks=0;
    memcpy(ram+0x400,"\x48\xDA\x5A\xE6\x70\xA5\x48\x48\xA9\x55\x85\x48\x48\xA9\x92\x85\x48\x7A\xFA\x68\x40",20);
    ram[0xFFFE]=0; ram[0xFFFF]=4; ram[0x70]=0;
    memcpy(ram+0x300,stub,sizeof stub);
    vrEmu6502Reset(cpu);
    for (int i=0;i<8;i++) vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu,0x300);
    while (vrEmu6502GetPC(cpu)!=0x320 && ticks++<2000000) {
        *vrEmu6502Int(cpu)=IntCleared;
        vrEmu6502Tick(cpu);
    }
    check(ticks<2000000,"sk: bounded driver call");
    check(vrEmu6502GetStackPointer(cpu)==0xF0,"sk: stack restored");
    return !(vrEmu6502GetStatus(cpu)&FlagC);
}
static void sk_pb(uint16_t buf, unsigned len) {
    memset(ram+0xE0E0,0,14);
    ram[0xE0E0]=(uint8_t)buf; ram[0xE0E1]=(uint8_t)(buf>>8);
    ram[0xE0E3]=(uint8_t)len; ram[0xE0E4]=(uint8_t)(len>>8);
}
static unsigned sk_len(void) { return ram[0xE0E3]|ram[0xE0E4]<<8; }
static void sk_udp_tests(void) {
    static uint8_t big2[1034];
    reset_chip(); card_slot=3; inject_at=0; contend=false; hold_command=0;
    check(call(g_init,0,false),"sk: init");
    uint16_t hook=(uint16_t)(ram[0xE0FE]|ram[0xE0FF]<<8);
    check(hook!=0,"sk: socket hook installed by init");
    memset(ram+0xE0E0,0,14);
    ram[0xE0E5]=0x19; ram[0xE0E6]=0x64;                    /* local port 6500 */
    memcpy(ram+0xE0E7,"\x0a\x2a\x00\x63",4);               /* open peer 10.42.0.99 */
    ram[0xE0EB]=0x19; ram[0xE0EC]=0x64;                    /* peer port 6500 */
    ram[0xE0ED]=2;                                        /* UDP */
    bool ok=callx(hook,1,0);
    int h=vrEmu6502GetAcc(cpu);
    check(ok && h==0,"sk: UDP open picks socket 0");
    check(!memcmp(chip+0x40C,"\x0a\x2a\x00\x63\x19\x64",6),"sk: destination is the open peer at first");

    for (unsigned i=0;i<sizeof big2;i++) big2[i]=(uint8_t)(i*7+(i>>8));
    place(0x700);                                         /* RX ring near its wrap */
    { const uint8_t hdr[8]={10,44,0,9,0xBE,0xEF,(uint8_t)(1034>>8),(uint8_t)1034};
      inject_raw(hdr,8); }
    inject_raw(big2,sizeof big2);
    memset(ram+0x3000,0,1200);
    sk_pb(0x3000,1034);
    ok=callx(hook,2,(uint8_t)h);
    checkf(ok && sk_len()==1034 && !memcmp(ram+0x3000,big2,1034),
          "sk: 1034-byte UDP datagram read whole (%u moved)", sk_len());
    check(word(0x428)==(uint16_t)(0x700+8+1034),"sk: RX_RD past the whole datagram");
    check(!memcmp(chip+0x40C,"\x0a\x2c\x00\x09\xbe\xef",6),
          "sk: destination now the sender 203.0.113.9:48879");

    for (unsigned i=0;i<sizeof big2;i++) ram[0x2000+i]=(uint8_t)(i*3+(i>>8)+1);
    place(0x700);                                         /* place() keeps the regs */
    sk_pb(0x2000,1034);
    ok=callx(hook,3,(uint8_t)h);
    checkf(ok && sk_len()==1034,"sk: 1034-byte UDP datagram written whole (%u moved)", sk_len());
    { unsigned bad=0;
      for (unsigned i=0;i<1034;i++)
          if (chip[0x4000+((0x700+i)&2047)]!=(uint8_t)(i*3+(i>>8)+1)) bad++;
      checkf(bad==0,"sk: TX ring holds the datagram across the wrap (%u bad)", bad); }
    check(!memcmp(chip+0x40C,"\x0a\x2c\x00\x09\xbe\xef",6),"sk: reply still addressed to the sender");

    sk_pb(0x2000,2049);
    check(!callx(hook,3,(uint8_t)h),"sk: 2049-byte UDP write refused whole");
    place(0x100); inject_udp(big2,100);
    sk_pb(0x3000,10);
    ok=callx(hook,2,(uint8_t)h);
    check(ok && sk_len()==10 && !memcmp(ram+0x3000,big2,10),"sk: short UDP read truncates");
    sk_pb(0x3000,10);
    check(!callx(hook,2,(uint8_t)h),"sk: rest of a truncated datagram is dropped");
    check(callx(hook,4,(uint8_t)h),"sk: close");
}

/* ---- A2-1613: kernel-socket (sk_*) IPRAW/ICMP ----
 * Open proto 3: Sn_MR=3, Sn_PROTO=1, SR=SOCK_OPENED; STAT reports OUT;
 * a bare ICMP echo request write moves whole; the model's SEND loopback
 * returns them behind the chip's 6-byte [IP][len] RX header (A2-1636); the
 * read strips it, returns the ICMP bytes, and aims Sn_DIPR at the sender; an idle read waits (EAGAIN) instead of ending. */
static void sk_ipraw_tests(void) {
    static const uint8_t echo_req[12]={8,0,0x12,0x34,0x12,0x34,0,7,1,2,3,4};
    reset_chip(); card_slot=3; inject_at=0; contend=false; hold_command=0;
    check(call(g_init,0,false),"sk_ipraw: init");
    uint16_t hook=(uint16_t)(ram[0xE0FE]|ram[0xE0FF]<<8);
    check(hook!=0,"sk_ipraw: socket hook installed by init");
    memset(ram+0xE0E0,0,14);
    memcpy(ram+0xE0E7,"\x0a\x2a\x00\x01",4);               /* peer 10.42.0.1 */
    ram[0xE0ED]=3;                                        /* IPRAW */
    bool ok=callx(hook,1,0);
    int h=vrEmu6502GetAcc(cpu);
    check(ok && h==0,"sk_ipraw: IPRAW open picks socket 0");
    check(chip[0x400]==3 && chip[0x414]==1 && chip[0x403]==0x32,
          "sk_ipraw: Sn_MR_IPRAW, Sn_PROTO=ICMP, SOCK_OPENED");
    ok=callx(hook,0,(uint8_t)h);
    check(ok && (vrEmu6502GetAcc(cpu)&2),"sk_ipraw: STAT reports OUT when open");
    memcpy(ram+0x2000,echo_req,sizeof echo_req);
    place(0x100);
    sk_pb(0x2000,sizeof echo_req);
    ok=callx(hook,3,(uint8_t)h);
    checkf(ok && sk_len()==sizeof echo_req,"sk_ipraw: echo request written whole (%u moved)", sk_len());
    /* The model looped the TX bytes into RX: an IP datagram for ping to read. */
    memset(ram+0x3000,0,64);
    sk_pb(0x3000,64);
    ok=callx(hook,2,(uint8_t)h);
    checkf(ok && sk_len()==sizeof echo_req && !memcmp(ram+0x3000,echo_req,sizeof echo_req),
          "sk_ipraw: ICMP payload read back, 6-byte header stripped (%u moved)", sk_len());
    checkf(!memcmp(chip+0x40C,"\x0a\x2a\x00\x07",4) && word(0x426)==0 && word(0x428)==0x100+6+sizeof echo_req,
           "sk_ipraw: Sn_DIPR = sender IP, RX_RD past header+payload (%04x)", word(0x428));
    sk_pb(0x3000,64);
    check(!callx(hook,2,(uint8_t)h),"sk_ipraw: idle read waits, does not end");
    check(callx(hook,4,(uint8_t)h),"sk_ipraw: close");
}


/* ---- A2-3525 DRV-01: listener SK_MODE arm/disarm/no-auto-arm contract ----
 * Exercises every pre-existing listener path with listener slots 3 and 2
 * deliberately different from the physical socket index (0), which catches
 * any path that leaves X != sk_l when the entry stubs index ls_live/ls_sock. */
static void sk_listener_tests(void) {
    reset_chip(); card_slot=3; inject_at=0; contend=false; hold_command=0;
    memset(ram+0xE0E0,0,14);
    check(call(g_init,0,false),"sk_listener: init");
    uint16_t hook=(uint16_t)(ram[0xE0FE]|ram[0xE0FF]<<8);
    check(hook!=0,"sk_listener: hook installed");
    int l0, l1;

    /* Two bounded/deaf listeners leave no physical socket in LISTEN. */
    memset(ram+0xE0E0,0,14);
    ram[0xE0E5]=0x1F; ram[0xE0E6]=0x90;          /* 8080 */
    ram[0xE0ED]=1;                               /* TCP */
    ram[0xE0FA]=1;                               /* SK_MODE no-auto-arm */
    check(callx(hook,5,0),"sk_listener: create deaf listener 0");
    l0=vrEmu6502GetAcc(cpu);
    check(l0==7,"sk_listener: listener 0 handle is 7 (slot 3)");
    check(chip[0x403]==0,"sk_listener: deaf listener 0 leaves no LISTEN socket");
    ram[0xE0E5]=0x1F; ram[0xE0E6]=0x91;          /* 8081 */
    ram[0xE0FA]=1;
    check(callx(hook,5,0),"sk_listener: create deaf listener 1");
    l1=vrEmu6502GetAcc(cpu);
    check(l1==6,"sk_listener: listener 1 handle is 6 (slot 2)");
    check(chip[0x403]==0 && chip[0x503]==0,
          "sk_listener: deaf listeners leave both socket pages idle");

    /* Arm listener 1 (index 1) onto physical socket 0; X must return as sk_l. */
    ram[0xE0FA]=2;                               /* SK_MODE arm on STAT */
    check(callx(hook,0,(uint8_t)l1),"sk_listener: arm listener 1");
    check(chip[0x403]==0x14,"sk_listener: listener 1 arms physical socket 0");
    check(chip[0x503]==0,"sk_listener: socket 1 stays idle (X==sk_l)");
    check(callx(hook,0,(uint8_t)l1),"sk_listener: arm listener 1 idempotent");
    check(chip[0x403]==0x14 && chip[0x503]==0,
          "sk_listener: idempotent arm does not consume socket 1");
    ram[0xE0FA]=0;
    check(callx(hook,0,(uint8_t)l0),"sk_listener: deaf listener 0 STAT valid");
    check(chip[0x503]==0,"sk_listener: listener 0 STAT does not arm socket 1");

    /* Disarm closes the armed socket and leaves the listener deaf. */
    ram[0xE0FA]=3;                               /* SK_MODE disarm on STAT */
    check(callx(hook,0,(uint8_t)l1),"sk_listener: disarm listener 1");
    check(chip[0x403]==0,"sk_listener: disarm closes listener socket");
    ram[0xE0FA]=2;
    check(callx(hook,0,(uint8_t)l1),"sk_listener: re-arm after disarm");
    check(chip[0x403]==0x14,"sk_listener: re-armed listener listens on socket 0");

    /* ACCEPT with nonzero SK_MODE does not re-arm; a later ARM picks the
     * next free socket and preserves the accepted connection. */
    chip[0x403]=0x17; chip[0x402]=0x01;          /* ESTABLISHED + CONN IRQ */
    ram[0xE0FA]=1;
    check(callx(hook,6,(uint8_t)l1),"sk_listener: accept without re-arm");
    check(vrEmu6502GetAcc(cpu)==0,"sk_listener: accept returns socket 0");
    check(chip[0x403]==0x17,"sk_listener: accepted socket stays connected");
    ram[0xE0FA]=0;
    check(callx(hook,0,(uint8_t)l1),"sk_listener: listener 1 STAT after accept");
    check(chip[0x503]==0,"sk_listener: ACCEPT no-arm leaves listener deaf");
    ram[0xE0FA]=2;
    check(callx(hook,0,(uint8_t)l1),"sk_listener: arm after accept");
    check(chip[0x503]==0x14,"sk_listener: arm uses socket 1 once socket 0 is held");
    check(chip[0x403]==0x17,"sk_listener: accepted connection untouched by arm");
    check(callx(hook,4,0),"sk_listener: close accepted socket 0");
    check(chip[0x403]==0,"sk_listener: accepted socket closed");

    /* Closing listener 1 clears only listener 1's slot; listener 0 stays live. */
    ram[0xE0FA]=0;
    check(callx(hook,4,(uint8_t)l1),"sk_listener: close listener 1");
    check(chip[0x503]==0,"sk_listener: listener 1 close closes its socket");
    check(!callx(hook,0,(uint8_t)l1),"sk_listener: closed listener 1 invalid");
    check(callx(hook,0,(uint8_t)l0),"sk_listener: listener 0 survives listener 1 close");
    check(callx(hook,4,(uint8_t)l0),"sk_listener: close listener 0");

    /* Mode 0 auto-arm also with listener index 1 != socket index 0, and
     * ACCEPT auto re-arms onto the next free socket. */
    memset(ram+0xE0E0,0,14);
    ram[0xE0E5]=0x1F; ram[0xE0E6]=0x92; ram[0xE0ED]=1;
    ram[0xE0FA]=1;
    check(callx(hook,5,0),"sk_listener: auto test deaf listener 0");
    l0=vrEmu6502GetAcc(cpu);
    check(l0==7,"sk_listener: auto test listener 0 handle is 7");
    ram[0xE0FA]=0;
    check(callx(hook,5,0),"sk_listener: create auto-arm listener 1");
    l1=vrEmu6502GetAcc(cpu);
    check(l1==6,"sk_listener: auto test listener 1 handle is 6");
    check(chip[0x403]==0x14 && chip[0x503]==0,
          "sk_listener: auto-arm listener 1 listens on socket 0");
    ram[0xE0FA]=0;
    check(callx(hook,0,(uint8_t)l0),"sk_listener: listener 0 live after listener 1 auto-arm");
    check(callx(hook,0,(uint8_t)l1),"sk_listener: listener 1 live after auto-arm");
    chip[0x403]=0x17;
    ram[0xE0FA]=0;
    check(callx(hook,6,(uint8_t)l1),"sk_listener: mode-0 accept re-arms");
    check(vrEmu6502GetAcc(cpu)==0,"sk_listener: mode-0 accept returns socket 0");
    check(chip[0x503]==0x14,"sk_listener: mode-0 accept arms listener 1 on socket 1");
    check(callx(hook,4,0),"sk_listener: close mode-0 accepted socket 0");
    ram[0xE0FA]=0;
    check(callx(hook,4,(uint8_t)l1),"sk_listener: close auto-arm listener 1");
    check(callx(hook,4,(uint8_t)l0),"sk_listener: close auto-arm listener 0");

    /* A2-3580: mode-0 ACCEPT with every socket held leaves the listener at
     * ls_sock=$FF. Once a socket is free, STAT and ACCEPT must both re-arm it
     * (and until then must not treat $FF as a socket number). */
    for (int via_accept=0; via_accept<2; via_accept++) {
        int held[3];
        reset_chip();
        memset(ram+0xE0E0,0,14);
        check(call(g_init,0,false),"sk_rearm: init");
        /* $FF used as a socket number addresses register page $03, which is
         * reserved on the chip: nothing says it reads as a closed socket. */
        chip[0x303]=0x17;                             /* reads as ESTABLISHED */
        hook=(uint16_t)(ram[0xE0FE]|ram[0xE0FF]<<8);
        ram[0xE0E5]=0x1F; ram[0xE0E6]=0x93; ram[0xE0ED]=1;
        check(callx(hook,5,0),"sk_rearm: create mode-0 listener");
        l0=vrEmu6502GetAcc(cpu);
        check(chip[0x403]==0x14,"sk_rearm: listener armed on socket 0");
        ram[0xE0E5]=ram[0xE0E6]=0;                    /* clients: ephemeral port */
        memcpy(ram+0xE0E7,"\x0a\x2a\x00\x01\x00\x50",6); /* peer 10.42.0.1:80 */
        for (int i=0;i<3;i++) {
            check(callx(hook,1,0),"sk_rearm: hold another socket");
            held[i]=vrEmu6502GetAcc(cpu);
        }
        check(chip[0x503] && chip[0x603] && chip[0x703],"sk_rearm: all four sockets held");
        chip[0x403]=0x17; chip[0x402]=0x01;          /* ESTABLISHED + CONN IRQ */
        check(callx(hook,6,(uint8_t)l0),"sk_rearm: accept with no spare socket");
        check(vrEmu6502GetAcc(cpu)==0,"sk_rearm: accept returns socket 0");
        check(callx(hook,0,(uint8_t)l0) && vrEmu6502GetAcc(cpu)==0,
              "sk_rearm: STAT with no spare socket is idle");
        check(!callx(hook,6,(uint8_t)l0),"sk_rearm: ACCEPT with no spare socket waits");
        check(chip[0x403]==0x17,"sk_rearm: accepted connection untouched while deaf");
        check(callx(hook,4,(uint8_t)held[1]),"sk_rearm: free socket 2");
        check(chip[0x603]==0,"sk_rearm: socket 2 closed");
        if (via_accept) check(!callx(hook,6,(uint8_t)l0),"sk_rearm: ACCEPT re-arms, nothing pending");
        else check(callx(hook,0,(uint8_t)l0),"sk_rearm: STAT re-arms");
        checkf(chip[0x603]==0x14,"sk_rearm: %s puts the listener on the freed socket (SR=%02x)",
               via_accept ? "ACCEPT" : "STAT", chip[0x603]);
        check(chip[0x403]==0x17,"sk_rearm: accepted connection untouched by re-arm");
        check(callx(hook,4,0),"sk_rearm: close accepted socket 0");
        check(callx(hook,4,(uint8_t)held[0]),"sk_rearm: close held socket 1");
        check(callx(hook,4,(uint8_t)held[2]),"sk_rearm: close held socket 3");
        check(callx(hook,4,(uint8_t)l0),"sk_rearm: close listener");
    }
}

int main(int argc, char **argv) {
    FILE *f; size_t n; uint16_t init, entry, mb;
    static const uint8_t profile[]={10,42,0,1,255,255,255,0,2,0xA2,0x2E,0x19,0x83,1,10,42,0,2};
    if (argc!=2 || !(f=fopen(argv[1],"rb"))) return 2;
    n=fread(ram+0xE200,1,0x1D00,f); fclose(f);
    if(n<40 || memcmp(ram+0xE200,"A2DV",4)) return 2;
    init=ram[0xE20C]|ram[0xE20D]<<8; entry=ram[0xE20E]|ram[0xE20F]<<8;
    mb=ram[0xE218]|ram[0xE219]<<8;
    cpu=vrEmu6502New(CPU_W65C02,readmem,writemem);
    if(!cpu) return 2;
    g_init=init; g_entry=entry; g_mb=mb;
    for(int s=1;s<=7;s++) ram[0x31A+s]=1; /* recognized slots are skipped */
    card_slot=3; reset_chip();
    check(call(init,0,false),"slot 3 init");
    check(ram[mb]==3 && mode==3,"slot 3 detected and indirect mode enabled");
    check(memcmp(chip+1,profile,sizeof profile)==0,"default profile readback");
    check(chip[0x1A]==0x55 && chip[0x1B]==0x55,"2 KiB socket buffer allocation");
    check(c3_access==0 && bad_io==0,"no ROM or unrelated I/O");
    for(int protocol=1;protocol<=2;protocol++) {
        reset_chip(); card_slot=3;
        check(call(init,0,false),"repeat init");
        ram[mb+19]=protocol;
        ram[mb+20]=0x23; ram[mb+21]=0x45;
        memcpy(ram+mb+22,"\x0a\x2a\x00\x01\x12\x34",6);
        ram[mb+28]=0; ram[mb+29]=0x20; ram[mb+30]=5;
        memcpy(ram+0x2000,"hello",5);
        ram[0x48]=0x91; ram[0x49]=0x92;
        check(call(entry,1,true),"socket open");
        if(protocol==1) check(call(entry,2,true),"TCP connect command");
        check(call(entry,4,true),"socket send");
        decimal_enabled=true;
        check(call(entry,6,true) && ram[mb+41]&0x10,"socket status exposes SEND_OK");
        decimal_enabled=false;
        memset(ram+0x2000,0,5);
        if(protocol==2) {
            uint16_t before=word(0x428);
            ram[mb+30]=2;
            check(!call(entry,5,true) && word(0x428)==before,
                  "short UDP buffer leaves packet pending");
            ram[mb+30]=5;
        }
        check(call(entry,5,true),"socket receive");
        check(ram[mb+31]==5 && !memcmp(ram+0x2000,"hello",5),"wrapped loopback payload");
        if(protocol==2) check(!memcmp(ram+mb+32,"\x0a\x2a\x00\x01\x12\x34\x00\x05",8),"UDP peer header");
        check(ram[0x48]==0x91 && ram[0x49]==0x92,"zero page restored");
        putword(0x420,2);
        { uint16_t before=word(0x424);
          check(!call(entry,4,true) && word(0x424)==before,"full TX ring leaves pointer unchanged"); }
        hold_command=1;
        check(!call(entry,3,true),"stuck command times out");
        hold_command=0;
        check(call(entry,3,true) && chip[0x403]==0,"socket close");
    }
    /* Maximum-size TCP and UDP transfers cross both ring boundaries. The
     * synthetic IRQ clobbers then restores $48 while the driver is active. */
    for(int protocol=1;protocol<=2;protocol++) {
        reset_chip(); card_slot=3; inject_at=0;
        check(call(init,0,false),"maximum transfer init");
        ram[mb+19]=protocol; ram[mb+28]=0; ram[mb+29]=0x20; ram[mb+30]=255;
        for(int i=0;i<255;i++) ram[0x2000+i]=(uint8_t)(i*73+19);
        check(call(entry,1,true),"maximum transfer open");
        if(protocol==1) check(call(entry,2,true),"maximum transfer connect");
        inject_at=500;
        check(call(entry,4,true) && ram[0x70],"send survives injected IRQ");
        memset(ram+0x2000,0,255);
        check(call(entry,5,true) && ram[0x70],"receive survives injected IRQ");
        inject_at=0;
        for(int i=0;i<255;i++)
            check(ram[0x2000+i]==(uint8_t)(i*73+19),"255-byte wrapped payload");
        check(ram[mb+31]==255,"maximum receive length");
    }
    /* A2-949: a CoGS in slot 3 answers $A2 at +5; +4 there is its CONTROL register */
    card_slot=0; reset_chip(); cogs3=1;
    for(int s=1;s<=7;s++) ram[0x31A+s]=1;
    check(call(init,0,false) && ram[mb]==0,"a CoGS in slot 3 is not taken for a W5100");
    check(slot_writes[3]==0,"and nothing is written to it");
    cogs3=0;
    card_slot=0; reset_chip();
    check(call(init,0,false) && ram[mb]==0,"empty slot is absent");
    check(!call(entry,1,true),"absent driver rejects calls");
    for(int slot=1;slot<=7;slot++) {
        for(int s=1;s<=7;s++) ram[0x31A+s]=1;
        ram[0x31A+slot]=0;
        card_slot=slot; reset_chip(); mode=0x11;
        check(call(init,0,false) && ram[mb]==slot,"slot discovery");
        for(int s=1;s<=7;s++)
            if(s!=slot && s!=3) check(slot_writes[s]==0,"recognized slot left untouched");
    }
    streams();
    extra_tests();
    sk_udp_tests();
    sk_ipraw_tests();
    sk_listener_tests();
    check(c3_access==0 && bad_io==0,"slot 3 ROM never touched");
    check(max_masked<100,"no long interrupt-masked transfer");
    printf("w5100: %d checks, %d failed; max simulated masked cycles %u\n",checks,failures,max_masked);
    vrEmu6502Destroy(cpu);
    return failures?1:0;
}
