int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int i = argc + 3;
  *(v + (i)) = 99;
  return 0;
}
