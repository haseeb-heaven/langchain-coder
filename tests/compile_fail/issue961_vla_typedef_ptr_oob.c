int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  Vec *pv = &v;
  pv[0][4] = 2;
  return 0;
}
