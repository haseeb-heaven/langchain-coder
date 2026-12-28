int main(void) {
  int value = 7;
  int *_Opt p = &value;
  *p = 9;
  return *p;
}
