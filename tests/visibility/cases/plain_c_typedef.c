/* spec: VIS-4: typedef names private/internal are not visibility specifiers. */
typedef int private;
typedef int internal;

private typedef_helper(void) { return 1; }
internal typedef_arg_helper(private x) { return x + 1; }

int main(void) {
  return typedef_helper() + typedef_arg_helper(1) == 3 ? 0 : 1;
}
