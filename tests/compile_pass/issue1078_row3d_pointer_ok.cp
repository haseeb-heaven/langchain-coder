int main(void) {
  int m[2][3][4] = {{{0}}};
  int (*r)[3][4] = m;
  r[1][2][3] = 1;
  return r[0][0][0];
}
