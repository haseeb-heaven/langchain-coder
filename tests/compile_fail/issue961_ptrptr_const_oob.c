int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  Vec *pv = &v;
  Vec **ppv = &pv;
  ppv[0][0][4] = 1;
  return 0;
}
