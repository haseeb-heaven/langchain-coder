int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[4];
  Vec *pv = (Vec *)arr + 1;
  int j = argc + 3;
  (*(pv + 0))[j] = 99;
  return 0;
}
