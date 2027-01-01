/* Issue #904: a method default argument that names a field through `this`
   must bind to the method receiver in the generated wrapper. */
#include <stdio.h>
class Scale {
    int base;
public:
    Scale(int b) { this->base = b; }
    int add(int x = this->base) { return x + 1; }
    int mul(int factor = this->base) { return this->base * factor; }
};
int main(void) {
    struct Scale s = Scale(3);
    printf("%d %d\n", s.add(), s.mul());
    return 0;
}
