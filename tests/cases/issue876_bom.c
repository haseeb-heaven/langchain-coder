/* Issue #876: a leading UTF-8 BOM must be accepted. */
#include <stdio.h>
int main(void) { printf("bom\n"); return 0; }
