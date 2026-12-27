static void fill(int *dst, int *src) { *dst = *src + 1; }
int main(void) { int x = 1; fill(&x, &x); return x; }
