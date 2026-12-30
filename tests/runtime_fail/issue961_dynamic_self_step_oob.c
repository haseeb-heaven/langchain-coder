int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int i = argc + 2;
  int *p = (int *)v;
  p = p + i;
  p[1] = 99;
  return 0;
}
