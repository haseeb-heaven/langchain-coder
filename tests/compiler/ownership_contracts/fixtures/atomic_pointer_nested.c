struct Inner { _Atomic(void *) p; };
struct Outer { struct Inner in; };
extern void evil_nested(struct Outer o);
int main(void) {
  int v = 0;
  struct Outer o;
  o.in.p = &v;
  evil_nested(o);
  return v;
}
