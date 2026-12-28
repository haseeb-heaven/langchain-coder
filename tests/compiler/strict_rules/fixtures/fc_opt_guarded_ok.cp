int main(void) {
  int value = 7;
  int *_Opt p = &value;
  if (!p) return 1;
  *p = 9;
  return *p == 9 ? 0 : 1;
}
