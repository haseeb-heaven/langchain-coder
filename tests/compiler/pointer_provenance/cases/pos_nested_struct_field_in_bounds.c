#include <stdio.h>
#include "cplus/cplus.h"
struct I{int *p;}; struct O{struct I i;};
int main(void){ struct O o; o.i.p=cplus_new_array(int,4); o.i.p[3]=7; printf("%d\n",o.i.p[3]); cplus_release(o.i.p); return 0; }
