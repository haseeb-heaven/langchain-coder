#include "cplus/cplus.h"

resource struct Token {
    int id;
};

void Token_drop(Token *t) {
    (void)t->id;
}

int main(void) {
    Token a = {1};
    Token b = a;
    (void)b;
    return 0;
}
