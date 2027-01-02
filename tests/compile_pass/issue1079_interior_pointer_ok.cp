int main(void) {
  int m[2][3] = {{0}};
  int *p = &m[1][0];
  p[2] = 7;
  return p[0];
}
