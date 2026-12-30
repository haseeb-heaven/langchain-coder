int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  Vec *p;
  p = &v;
  int i = argc;
  p[i][0] = 99;
  return 0;
}
