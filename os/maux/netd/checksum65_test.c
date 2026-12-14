#include <stdint.h>
#include <stdio.h>
extern uint16_t ppp_fcs16(uint16_t,const unsigned char *,int);
extern uint16_t ip_checksum(const unsigned char *,int);
extern uint16_t slip_crc16(const unsigned char *,int);
extern unsigned maux__crc16(const unsigned char *,unsigned char);
static uint16_t mref(const unsigned char *p,int n) {
 uint16_t f=0xffff; while(n-->0) { f^=(uint16_t)*p++<<8; for(int j=0;j<8;j++) f=(f&0x8000)?(f<<1)^0x1021:f<<1; } return f;
}
static unsigned char a[1504];
static uint16_t cref(uint16_t f,const unsigned char *p,int n) {
 while(n-->0) { f^=*p++; for(int j=0;j<8;j++) f=(f&1)?(f>>1)^0x8408:f>>1; } return f;
}
uint16_t ip_checksum_ref(const unsigned char *p,int n) {
 uint32_t s=0; int i=0; while(i+1<n){s+=((uint16_t)p[i]<<8)|p[i+1];i+=2;}
 if(i<n)s+=(uint16_t)p[i]<<8; while(s>>16)s=(s&65535)+(s>>16);return ~s;
}
int main(void) {
 const int ns[]={0,1,2,3,7,16,20,64,255,256,257,512,576,1500};
 for(int mode=0;mode<4;mode++) {
 for(int i=0;i<1504;i++)a[i]=mode==0?0:mode==1?255:(i*73+mode*37);
 for(int k=0;k<14;k++)for(int off=0;off<2;off++){
 int n=ns[k]; unsigned char *p=a+off;
 if(ppp_fcs16(0xffff,p,n)!=cref(0xffff,p,n)||
    ppp_fcs16(0x1234,p,n)!=cref(0x1234,p,n)||
    ip_checksum(p,n)!=ip_checksum_ref(p,n)||
    slip_crc16(p,n)!=mref(p,n)||
    (n<256&&maux__crc16(p,n)!=mref(p,n))) {printf("FAIL %d %d %d\n",mode,n,off);return 1;}
 }}
 /* one byte from every 16-bit state, the byte stepping through all 256 */
 uint16_t f=0; do { a[0]=(unsigned char)((f>>8)*7+f);
  if(ppp_fcs16(f,a,1)!=cref(f,a,1)) {printf("FAIL state %u\n",f);return 1;}
 } while(++f);
 /* two bytes reach every CCITT state; a third steps out of each */
 do { a[0]=f>>8; a[1]=f; a[2]=(unsigned char)((f>>8)*7+f); uint16_t want=mref(a,3);
  if(slip_crc16(a,3)!=want||maux__crc16(a,3)!=want) {printf("FAIL ccitt %u\n",f);return 1;}
 } while(++f);
 if(slip_crc16(a,-1)!=0xffff) {puts("FAIL negative len");return 1;}
 puts("112 cases + 65536 states PASS");return 0;
}
