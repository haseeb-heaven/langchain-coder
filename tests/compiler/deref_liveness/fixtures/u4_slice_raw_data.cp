/* slice::raw_data() is the documented unchecked escape hatch: the pointer it
 * returns past the view registry must still trap when the vector storage has
 * been dropped. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/vector.hp"

int main(void) {
    vector v = vector();
    if (v.push_back(7) != 0) {
        return 1;
    }
    if (v.push_back(9) != 0) {
        return 1;
    }
    slice s = v.view();
    v.drop();
    int *raw = s.raw_data();
    printf("raw read=%d\n", raw[0]);
    return 0;
}
