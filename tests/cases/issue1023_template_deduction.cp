#include <stdio.h>

template <typename T> T twice(T x) { return x + x; }
template <typename T> T half(T x) { return x / (T)2; }

double use(void) {
    double v = 7.0;
    double r = half(v);
    return r;
}

int main(void) {
    double a = twice(1 + 2.5);
    int v = 7;
    printf("%.1f %.1f %.1f\n", a, use(), (double)half(v));
    return 0;
}
