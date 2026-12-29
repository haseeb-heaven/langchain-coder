#include <stdio.h>
#include <stdlib.h>
void boom(void);
class Res {
  int *p;
public:
  Res(void) { this->p = (int *)malloc(sizeof(int)); }
  void drop(void) { free(this->p); }
};
int main(void) {
    try {
        Res r = Res();
        boom();
    } catch (Exception e) { printf("caught %d\n", e.code); }
    return 0;
}
