int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  Vec *pv = arr - 1;
  pv[0][0] = 99;
  return 0;
}
