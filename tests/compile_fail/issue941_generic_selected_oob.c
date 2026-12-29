int main(void) {
  int a[3] = { 1, 2, 3 };
  return _Generic(1, int: a[10], double: a[0]);
}
