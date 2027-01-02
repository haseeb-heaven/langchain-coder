struct S { int a[4]; };

int main(void) {
  struct S s = {{1, 2, 3, 4}};
  int v = *(&s.a[4]);
  return v;
}
