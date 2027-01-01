int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int j = argc + 3;
  int *p = (int *)v + argc;
  *(p + j) = 99;
  return 0;
}
