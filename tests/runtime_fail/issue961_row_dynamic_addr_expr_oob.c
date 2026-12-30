int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[4];
  int i = argc + 1;
  Vec *pv = &arr[1 + 1];
  pv[i][0] = 99;
  return 0;
}
