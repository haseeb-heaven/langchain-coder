int main(void) {
  int a[5] = {0};
  int *p = a + 1;
  p += 2;
  return p[2];
}
