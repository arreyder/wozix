/* Run the linked LC driver on a W65C02 with a bounded W5100 socket model. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vrEmu6502.h"

static uint8_t ram[65536], chip[32768], mode, arhi, arlo;
static int card_slot, bad_io, c3_access, checks, failures, hold_command;
static unsigned slot_writes[8];
static unsigned inject_at, max_masked;
static bool decimal_enabled;
static uint16_t txread, rxwrite, rxread;
static VrEmu6502 *cpu;
static uint16_t word(unsigned a) { return (uint16_t)(chip[a] << 8 | chip[a+1]); }
static void putword(unsigned a, uint16_t v) { chip[a]=v>>8; chip[a+1]=v; }
static void rxbyte(uint8_t b) { chip[0x6000+(rxwrite++ & 2047)]=b; }

static void command(uint8_t cmd) {
    uint16_t w = word(0x424), n = (uint16_t)(w-txread);
    unsigned i;
    if (hold_command) { chip[0x401]=cmd; return; }
    if (cmd == 0x10) chip[0x403]=0;
    if (cmd == 1) chip[0x403]=chip[0x400]==1 ? 0x13 : 0x22;
    if (cmd == 4) chip[0x403]=0x17;
    if (cmd == 0x20) {
        if (chip[0x400] == 2) {
            const uint8_t hdr[] = {10,42,0,1,0x12,0x34,(uint8_t)(n>>8),(uint8_t)n};
            for (i=0;i<8;i++) rxbyte(hdr[i]);
        }
        while (txread != w) rxbyte(chip[0x4000+(txread++ & 2047)]);
        putword(0x426, (uint16_t)(rxwrite-rxread));
        chip[0x402] |= 0x10;
    }
    if (cmd == 0x40) {
        rxread=word(0x428);
        putword(0x426, (uint16_t)(rxwrite-rxread));
    }
    chip[0x401]=0;
}
static uint8_t readmem(uint16_t a, bool dbg) {
    unsigned slot, reg, at;
    if (!dbg && a >= 0xC300 && a < 0xC400) c3_access++;
    if (a < 0xC090 || a >= 0xC100 || dbg) return ram[a];
    slot=(a-0xC080)>>4; reg=a&15;
    if (reg<4 || reg>7) { bad_io++; return 0; }
    if ((int)slot != card_slot) return 0;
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
    if (reg==5) { arhi=v; return; }
    if (reg==6) { arlo=v; return; }
    at=((unsigned)arhi<<8|arlo)&0x7fff;
    if (at==0x401) command(v);
    else if (at==0x402) chip[at]&=(uint8_t)~v;
    else chip[at]=v;
    if (mode&2) { unsigned next=(at+1)&0x7fff; arhi=next>>8; arlo=next; }
}
static void check(bool ok, const char *s) {
    checks++;
    if (!ok) { fprintf(stderr,"FAIL %s\n",s); failures++; }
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
int main(int argc, char **argv) {
    FILE *f; size_t n; uint16_t init, entry, mb;
    static const uint8_t profile[]={10,42,0,1,255,255,255,0,2,0xA2,0x2E,0x19,0x83,1,10,42,0,2};
    if (argc!=2 || !(f=fopen(argv[1],"rb"))) return 2;
    n=fread(ram+0xE100,1,0x1E00,f); fclose(f);
    if(n<40 || memcmp(ram+0xE100,"A2DV",4)) return 2;
    init=ram[0xE10C]|ram[0xE10D]<<8; entry=ram[0xE10E]|ram[0xE10F]<<8;
    mb=ram[0xE118]|ram[0xE119]<<8;
    cpu=vrEmu6502New(CPU_W65C02,readmem,writemem);
    if(!cpu) return 2;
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
    check(c3_access==0 && bad_io==0,"slot 3 ROM never touched");
    check(max_masked<100,"no long interrupt-masked transfer");
    printf("w5100: %d checks, %d failed; max simulated masked cycles %u\n",checks,failures,max_masked);
    vrEmu6502Destroy(cpu);
    return failures?1:0;
}
