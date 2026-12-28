#include <stdio.h>
#include <string.h>
int main(void){ char a[2]="x"; strcat(a,"overflow"); return a[0]; }
