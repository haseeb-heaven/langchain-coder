#include <stdio.h>

struct S { int a[4]; };

int main(void) {
    auto s = "hi";
    s = "bye";
    struct S st = {{1, 2, 3, 4}};
    auto p = st.a;
    int arr[3] = {5, 6, 7};
    auto q = arr;
    printf("%zu %c %d %d\n", sizeof(s), s[0], p[3], q[2]);
    return 0;
}
