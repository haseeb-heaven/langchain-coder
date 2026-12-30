int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  Vec *pv = arr;
  pv++;
  int i = argc;
  pv[i][0] = 99;
  return 0;
}
