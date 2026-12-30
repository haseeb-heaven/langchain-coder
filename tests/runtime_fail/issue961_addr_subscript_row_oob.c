int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  int i = argc + 3;
  (&arr[1])[0][i] = 99;
  return 0;
}
