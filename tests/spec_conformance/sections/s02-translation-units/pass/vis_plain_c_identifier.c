/* spec: VIS-4: plain C identifiers named private/internal are untouched. */
int private = 1;
int internal = 2;
int private_function(int x) { return x; }

int main(void) { return private_function(private) + internal == 3 ? 0 : 1; }
