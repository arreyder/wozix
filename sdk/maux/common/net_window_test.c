#include <assert.h>
#include "net_window.h"
int main(void) {
 assert(net_window_parse(0)==0);
 assert(net_window_parse("")==0);
 assert(net_window_parse("0")==0);
 assert(net_window_parse("9")==0);
 assert(net_window_parse("10")==0);
 for(int i=1;i<=8;i++) {char s[2]={(char)('0'+i),0};assert(net_window_parse(s)==i);}
 return 0;
}
