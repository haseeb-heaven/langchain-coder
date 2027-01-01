/* Regression for #1046: shrinking a vector of owning elements with resize()
 * must release the removed elements without consuming a scope mark per pop,
 * so the shrink loop always terminates and the scope table is not exhausted. */
#include <cplus/stl.h>

int main(void) {
    vector<string<arena>, data_stack> v;
    string<arena> s = "x";
    int i;

    for (i = 0; i < 4; i++) v.push_back(s);
    for (i = 1; i <= 200; i++) {
        v.resize(3, s);
        if (v.size() != 3u) {
            printf("STUCK at shrink %d size=%zu\n", i, v.size());
            return 1;
        }
        v.push_back(s);
    }
    string<arena> head = v.first();
    printf("cycles=200 size=%zu first=%s\n", v.size(), head.c_str());

    vector<string<arena>, data_stack> big;
    for (i = 0; i < 140; i++) big.push_back(s);
    big.resize(0, s);
    printf("resize0 size=%zu empty=%d\n", big.size(), big.empty());
    return 0;
}
