#include <stdio.h>
#include "stdlib/ctl/ctl.hp"

int main(void) {
    vector<vector<int, stack>, arena> grid;
    vector<int, stack> row1;
    vector<int, stack> row2;
    row1.push(1);
    row1.push(2);
    row2.push(3);
    row2.push(4);
    row2.push(5);
    if (grid.push(row1) != 0) return 1;
    if (grid.push(row2) != 0) return 2;
    if (grid.length() != 2u) return 3;
    {
        vector<int, stack> first = grid.at(0u);
        vector<int, stack> second = grid.at(1u);
        printf("rows=%zu first0=%d second2=%d\n", grid.length(), first.at(0u), second.at(2u));
    }
    return 0;
}
