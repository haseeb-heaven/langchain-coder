#define KEEP_PTR (&value)
static int value = 1;
int main(void) { int *p = KEEP_PTR; return *p - 1; }
