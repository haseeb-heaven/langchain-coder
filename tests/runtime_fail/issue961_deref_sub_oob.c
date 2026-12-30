int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int *p = (int *)v + 1;
  *(p - 2) = 99;
  return 0;
}
