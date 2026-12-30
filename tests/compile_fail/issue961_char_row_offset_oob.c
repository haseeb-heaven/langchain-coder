int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  char *c = (char *)arr + 33;
  (void)c;
  return 0;
}
