int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  Vec *pv = (Vec *)arr;
  pv[2][0] = 1;
  return 0;
}
