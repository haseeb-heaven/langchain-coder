#include <stdio.h>
static int *pick(int **s, int i) { return s[i]; }
static int *pick2(int **s, int i) { return pick(s, i); }
static void leak(int **out, int i) {
    int local = 5;
    int *slot[1];
    slot[0] = &local;
    *out = pick2(slot, i);
}
int main(void) { int d = 0; int *p = &d; leak(&p, 0); printf("%d\n", *p); return 0; }
