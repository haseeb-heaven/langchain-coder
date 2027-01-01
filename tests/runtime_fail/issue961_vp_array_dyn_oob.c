int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  typedef Vec *VP;
  Vec v;
  VP ps[2];
  ps[0] = &v;
  int i = argc + 3;
  ps[0][0][i] = 99;
  return 0;
}
