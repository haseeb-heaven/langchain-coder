#include <stdio.h>
#include <string.h>
int main(void){ char a[2]; strcpy(a,"overflow"); return a[0]; }
