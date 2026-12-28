#include <stdio.h>

static int inc(int x) { return x + 1; }
static int call_cb(int (*cb)(int), int x) { return cb(x); }
int add3(int x) { return x + 3; }

int main(void) {
  auto local_cb = inc;
  auto global_cb = add3;
  auto f = 1.5f;
  printf("auto_fn %d %d %zu\n", call_cb(local_cb, 9), call_cb(global_cb, 9),
         sizeof(f));
  return 0;
}
