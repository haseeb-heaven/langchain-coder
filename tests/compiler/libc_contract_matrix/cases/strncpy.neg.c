#include <stdio.h>
#include <string.h>
int main(void){ char a[2]; strncpy(a,"overflow",9); return a[0]; }
