struct Node { int value; int *ptr; };
int main(void) { struct Node n = { 1, nullptr }; return n.value; }
