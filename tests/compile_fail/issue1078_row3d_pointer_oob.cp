int main(void) {
  int m[2][3][4] = {{{0}}};
  int (*r)[3][4] = m;
  r[2][0][0] = 1;
  return 0;
}
