#include "internal_same_dir.hp"

int same_dir_internal(int x) { return x + 1; }
int same_dir_entry(int x) { return provider_same_dir_call(x); }
