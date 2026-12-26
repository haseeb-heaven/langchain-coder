#include "shared.hp"
#include "c_bridge.h"
int accumulate_with(Accum *a, int n) {
    int i;
    int sum = 0;
    for (i = 0; i < n; i++) {
        a->add(i);
        sum += c_add(i, 1);
    }
    return sum;
}
