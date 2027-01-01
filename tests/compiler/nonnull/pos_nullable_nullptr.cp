#include <cplus/cplus.h>
CPLUS_NULLABLE int *g = nullptr;
static CPLUS_NULLABLE int *maybe(void) { return nullptr; }
static void takes(CPLUS_NULLABLE int *p) { (void)p; }
int main(void) { takes(nullptr); return maybe() == nullptr && g == nullptr; }
