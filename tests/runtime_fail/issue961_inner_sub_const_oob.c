int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec arr[4];
  Vec *pv = (Vec *)arr + 1;
  (*(pv + 0))[4] = 99;
  return 0;
}
