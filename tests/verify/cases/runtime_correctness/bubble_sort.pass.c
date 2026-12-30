#include <stdio.h>

int main(void) {
    int a[5] = {5, 3, 9, 1, 7};
    int n = 5;
    int i, j;
    for (i = 0; i < n - 1; i++) {
        for (j = 0; j < n - 1 - i; j++) {
            if (a[j] > a[j + 1]) {
                int tmp = a[j];
                a[j] = a[j + 1];
                a[j + 1] = tmp;
            }
        }
    }
    for (i = 0; i < n; i++)
        printf("%d%s", a[i], i + 1 == n ? "\n" : " ");
    return 0;
}
