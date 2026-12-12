#include <assert.h>
#include <string.h>
#include "xsysmon_pad.h"
int main(void) {
 char s[64]="syscalls 384/s", small[4]="a";
 xsysmon_pad_rate(s,sizeof s); assert(strlen(s)==48 && s[47]==' ');
 strcpy(s,"syscalls 1/s"); xsysmon_pad_rate(s,sizeof s); assert(strlen(s)==48 && s[12]==' ');
 xsysmon_pad_rate(small,sizeof small); assert(!strcmp(small,"a  "));
 return 0;
}
