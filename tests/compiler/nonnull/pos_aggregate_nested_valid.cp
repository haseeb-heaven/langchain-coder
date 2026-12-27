struct Inner { int *p; };
struct Outer { struct Inner in; int x; };
static int x = 5;
int main(void) { struct Outer o = { { &x }, 2 }; return *o.in.p - 5; }
