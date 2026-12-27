#include "provider.hp"

int provider_secret(int x) { return x * 7; }
int provider_internal(int x) { return x + 7; }
int provider_public(int x) { return provider_internal(x); }
