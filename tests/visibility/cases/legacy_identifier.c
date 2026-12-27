/* spec: VIS-4: plain C compatibility; these are ordinary identifiers. */
int private = 3;
int internal = 4;
int private_name(int x) { return x; }

int main(void) {
  int other = private_name(private) + internal;
  return other == 7 ? 0 : 1;
}
