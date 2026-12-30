int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int i = argc + 2;
  *(1 + i + v) = 99;
  return 0;
}
