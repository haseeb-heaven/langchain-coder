#include <stdio.h>

/* issue #1082: a bodyless prototype's parameter scope ends with the
 * declaration, so the global `v` is what `twice(v)` deduces from. */
template <typename T> T twice(T x) { return x + x; }
double v = 1.5;
int helper(char v);
double use(void) { return twice(v); }
int main(void) {
    printf("%.1f\n", use());
    return 0;
}
