static int *bad(void) { return nullptr; }
int main(void) { return bad() != 0; }
