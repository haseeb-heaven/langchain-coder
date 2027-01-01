int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  *(4 + v) = 99;
  return 0;
}
