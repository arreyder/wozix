#include <stdint.h>
#include <stdio.h>
extern uint16_t ppp_fcs16(uint16_t,const unsigned char *,int);
extern uint16_t ip_checksum(const unsigned char *,int);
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
    ip_checksum(p,n)!=ip_checksum_ref(p,n)) {printf("FAIL %d %d %d\n",mode,n,off);return 1;}
 }}
 /* one byte from every 16-bit state, the byte stepping through all 256 */
 uint16_t f=0; do { a[0]=(unsigned char)((f>>8)*7+f);
  if(ppp_fcs16(f,a,1)!=cref(f,a,1)) {printf("FAIL state %u\n",f);return 1;}
 } while(++f);
 puts("112 cases + 65536 states PASS");return 0;
}
