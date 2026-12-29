#include <stdio.h>
int main(void) {
    char word[] = "hi";
    printf("len=%d\n", (int)word.len);
    for (char c : word) printf("%d\n", (int)(unsigned char)c);
    return 0;
}
