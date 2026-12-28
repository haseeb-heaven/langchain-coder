/* Issue #837: _Atomic pointer field must count as a pointer effect. */
struct Box { _Atomic(int *) p; };
extern void evil_atomic(struct Box b);
int main(void) {
  int v = 0;
  struct Box b;
  b.p = &v;
  evil_atomic(b);
  return v;
}
