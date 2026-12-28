struct Box { _Atomic(int) n; };
extern void evil_scalar(struct Box b);
int main(void) {
  struct Box b;
  b.n = 1;
  evil_scalar(b);
  return 0;
}
