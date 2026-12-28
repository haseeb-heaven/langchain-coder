#include <stdio.h>
int main(void){ char b[4]={0}; FILE *f=0; size_t n=fwrite(b,1,4,f); return n==4?0:1; }
