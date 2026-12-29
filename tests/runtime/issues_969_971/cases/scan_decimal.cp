/* #971: integer scan() must parse decimal, matching %d/read_int. */
#include <cplus/cplus.h>

int main(void) {
    int x = 0;
    int y = 0;
    int z = 0;
    unsigned int u = 0;
    long long ll = 0;
    scan(x, y, z, u, ll);
    println("x={} y={} z={} u={} ll={}", x, y, z, u, ll);
    return 0;
}
