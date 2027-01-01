/* An index known only at run time, one past the end, must trap. */
#include <stdio.h>

static volatile int bad_index = 4;

int main(void) {
    int values[4];
    int i;
    for (i = 0; i < 4; i++)
        values[i] = i;
    printf("in range %d\n", values[3]);
    printf("out of range %d\n", values[bad_index]);
    return 0;
}
