/* spec: EXC-2 -- a try statement must have exactly one catch clause. */
#include <stdio.h>
#include "cplus/cplus.h"

int main(void) {
    try {
        throw 5;
    }
    return 0;
}
