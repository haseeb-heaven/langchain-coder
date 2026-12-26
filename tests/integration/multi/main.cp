#include "shared.hp"
#include "c_bridge.h"
int main(void) {
    Accum acc = Accum(10);
    int sum = accumulate_with(&acc, 5);
    println("multi", acc.get(), sum, c_add(20, 22));
    return acc.get() == 20 && sum == 15 && c_add(20, 22) == 42 ? 0 : 1;
}
