int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[4];
  int i = argc + 2;
  Vec *pv = arr;
  pv += i;
  pv[1][0] = 99;
  return 0;
}
