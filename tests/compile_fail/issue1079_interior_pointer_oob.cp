int main(void) {
  int m[2][3] = {{0}};
  int *p = &m[1][0];
  p[4] = 7;
  return 0;
}
