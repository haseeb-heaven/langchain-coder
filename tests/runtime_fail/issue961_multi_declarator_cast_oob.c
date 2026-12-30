int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int *p = (int *)v, *q = (int *)v;
  int i = argc + 3;
  q[i] = 99;
  (void)p;
  return 0;
}
