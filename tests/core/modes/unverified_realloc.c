#include <stdlib.h>
int main(void){ int *slots[1]; slots[0]=malloc(sizeof(int)); void *t=realloc(slots[0],sizeof(int)*2); (void)t; free(slots[0]); return 0; }  // NOSONAR intentional safe-mode safety fixture
