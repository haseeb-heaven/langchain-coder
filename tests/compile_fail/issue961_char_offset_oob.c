int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  char *c = (char *)v + 16;
  c[0] = 1;
  return 0;
}
