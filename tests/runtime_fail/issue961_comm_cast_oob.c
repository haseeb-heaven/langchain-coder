int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int *p = 1 + (int *)v;
  int i = argc + 2;
  p[i] = 99;
  return 0;
}
