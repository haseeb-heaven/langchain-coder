int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  short *s = (short *)v;
  s[8] = 1;
  return 0;
}
