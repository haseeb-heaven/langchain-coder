/* Issue #904: default arguments on a class method must be applied instead of
   being emitted into the generated C parameter list. */
#include <stdio.h>
class Scale {
    int base;
public:
    Scale(int b) { this->base = b; }
    int apply(int x, int factor = 1) { return this->base * x * factor; }
};
int main(void) {
    struct Scale s = Scale(3);
    printf("%d\n", s.apply(4));
    return 0;
}
