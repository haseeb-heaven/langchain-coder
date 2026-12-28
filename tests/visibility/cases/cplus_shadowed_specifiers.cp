/* spec: VIS-4: macro/typedef names shadow specifiers in C+ sources too. */
#define internal static
typedef int private;

internal int cp_macro_helper(void) { return 2; }
private cp_typedef_helper(void) { return 3; }

int main(void) {
  return cp_macro_helper() + cp_typedef_helper() == 5 ? 0 : 1;
}
