int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[4];
  int i = argc;
  Vec *pv = (Vec *)arr + i;
  int j = argc + 3;
  (*(pv + j))[0] = 99;
  return 0;
}
