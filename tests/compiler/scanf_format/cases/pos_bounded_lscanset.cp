#include <stdio.h>
#include <wchar.h>
int main(void) {
  wchar_t wbuf[8];
  return scanf("%7l[a-z]", wbuf);
}
