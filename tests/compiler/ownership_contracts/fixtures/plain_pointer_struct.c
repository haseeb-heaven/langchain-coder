struct Box { int *p; };
extern void evil_plain(struct Box b);
int main(void) {
  int v = 0;
  struct Box b;
  b.p = &v;
  evil_plain(b);
  return v;
}
