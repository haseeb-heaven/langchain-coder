static int m[] = { [1] = 5, [4] = 6 };
static volatile int idx = 5;

int main(void) {
  return m[idx];
}
