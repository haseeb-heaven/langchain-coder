int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  typedef Vec Arr[2];
  typedef Arr *AP;
  Arr a;
  AP p = &a;
  int i = argc + 3;
  (*p)[1][i] = 99;
  return 0;
}
