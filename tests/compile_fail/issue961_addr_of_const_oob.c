int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  (&v)[0][4] = 1;
  return 0;
}
