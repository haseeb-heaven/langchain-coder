int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int i = argc + 2;
  char *c = (char *)v + i;
  c[argc + 12] = 1;
  return 0;
}
