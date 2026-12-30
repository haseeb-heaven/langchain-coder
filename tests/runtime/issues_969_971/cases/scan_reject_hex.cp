/* #971: base-10 scanning rejects a 0x prefix instead of silently accepting
 * it as hexadecimal. */
#include <cplus/cplus.h>

int main(void) {
    int x = 0;
    scan(x);
    println("x={}", x);
    return 0;
}
