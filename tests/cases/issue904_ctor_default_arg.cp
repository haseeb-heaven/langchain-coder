/* Issue #904: a constructor with a default argument must accept a call with
   the default omitted. */
#include <stdio.h>
class Scale {
    int base;
public:
    Scale(int b = 2) { this->base = b; }
    int get(void) { return this->base; }
};
int main(void) {
    struct Scale s = Scale();
    printf("%d\n", s.get());
    return 0;
}
