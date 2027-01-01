int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  char *c = (char *)(v + 1);
  int i = argc + 11;
  c[i] = 1;
  return 0;
}
