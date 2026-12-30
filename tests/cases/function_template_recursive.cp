/* A function template that calls itself must call the monomorphised
 * definition, not the removed template. */
#include <stdio.h>

template <typename T>
T sum_down(T n) {
    if (n <= 0) return 0;
    return n + sum_down(n - 1);
}

int main(void) {
    printf("int: %d\n", sum_down(5));
    printf("double: %.1f\n", sum_down(4.5));
    return 0;
}
