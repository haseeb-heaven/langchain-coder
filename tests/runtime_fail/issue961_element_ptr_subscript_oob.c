int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  Vec *pv = &v;
  int *p = (int *)pv[0];
  int i = argc + 3;
  p[i] = 99;
  return 0;
}
