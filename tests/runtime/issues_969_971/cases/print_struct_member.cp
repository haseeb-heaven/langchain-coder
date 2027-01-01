/* #1044: printing a char-array struct member (or a subobject array row) must
 * stop at that subobject's own byte extent, never read into the adjacent
 * fields of the enclosing struct. */
#include <cplus/cplus.h>

struct Record {
    char tiny[2];
    char tail[6];
};

static char grid[2][4] = {{'w', 'x', 'y', 'z'}, {'A', 'B', 'C', 'D'}};

int main(void) {
    struct Record r = {{'H', 'i'}, {'S', 'E', 'C', 'R', 'E', 'T'}};
    print(r.tiny);
    println();
    print_fmt("{}", r.tiny);
    println();
    print(grid[0]);
    println();
    return 0;
}
