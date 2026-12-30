int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  char *p = (char *)v;
  int i = argc + 15;
  p[i] = 1;
  return 0;
}
