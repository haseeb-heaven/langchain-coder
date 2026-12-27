/* spec: VIS-4: a macro named internal is not a visibility specifier. */
#define internal static

internal int macro_helper(void) { return 7; }

int main(void) { return macro_helper() == 7 ? 0 : 1; }
