struct S { int value; };
static struct S obj;
static struct S *g = &obj;
void bump_xtu(void) { g->value++; }
