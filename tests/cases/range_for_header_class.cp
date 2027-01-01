/* Range-based iteration over a class declared in an included .hp header.
 * The rewriter used to resolve the class only among declarations in the
 * including unit, so `for (int x : v)` over a header class (here the native
 * stdlib vector) was rejected.  The header class summary now carries method
 * arities, so len()/size() + a one-argument at(i) enable the loop. */
#include <stdio.h>
#include "stdlib/vector.hp"
int main(void) {
    vector v = vector();
    v.push_back(3);
    v.push_back(1);
    v.push_back(2);
    int sum = 0;
    int count = 0;
    for (int x : v) {
        sum += x;
        count++;
    }
    printf("range_header %d %d\n", sum, count);
    v.drop();
    return 0;
}
