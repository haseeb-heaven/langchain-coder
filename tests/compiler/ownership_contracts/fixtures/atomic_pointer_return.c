struct Box { _Atomic(int *) p; };
extern struct Box evil_ret(void);
int main(void) {
  struct Box b = evil_ret();
  return b.p != 0;
}
