union U { _Atomic(int *) p; int *q; };
extern void evil_union(union U u);
int main(void) {
  int v = 0;
  union U u;
  u.p = &v;
  evil_union(u);
  return v;
}
