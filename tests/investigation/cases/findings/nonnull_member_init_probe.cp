#include <stdio.h>
#include <stddef.h>
#include <cplus/cplus.h>

typedef struct Node Node;
struct Node {
  int value;
  cplus_nonnull Node *next;
};

int main(void) {
  Node tail = { 2, NULL };
  Node head = { 1, &tail };
  printf("%d\n", head.value + head.next->value);
  return 0;
}
