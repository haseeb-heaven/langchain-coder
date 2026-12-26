static int *f(int n) { int a[n]; a[0] = 1; return a; }
int main(void) { int *p = f(4); return p ? *p : 0; }
