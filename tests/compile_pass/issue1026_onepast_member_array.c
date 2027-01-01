/* Issue #1026: legal one-past pointer formation on a struct member array. */
struct Inner { int a[4]; };
struct Outer { struct Inner in; };
int main(void) {
  struct Inner s = {0};
  struct Outer o = {{0}};
  struct Outer *po = &o;
  int *e1 = &s.a[4];
  int *e2 = &o.in.a[4];
  int *e3 = &po->in.a[4];
  return (e1 == s.a + 4 && e2 == o.in.a + 4 && e3 == po->in.a + 4) ? 0 : 1;
}
