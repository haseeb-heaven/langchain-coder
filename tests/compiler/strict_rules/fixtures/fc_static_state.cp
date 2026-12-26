#include <string.h>
int main(void) {
    char s[] = "a,b";
    strtok(s, ",");
    strtok(0, ",");
    return 0;
}
