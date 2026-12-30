int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int *p = (int *)v + (argc + 0);
  *(p + argc + 2) = 99;
  return 0;
}
