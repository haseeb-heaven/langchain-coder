struct node { int v; struct node *next; };
int main(void) { struct node a = { 1, 0 }; return a.v - 1; }
