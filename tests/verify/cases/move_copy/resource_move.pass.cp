#include <stdio.h>
#include "cplus/cplus.h"

resource struct Token {
    int id;
};

static int drops = 0;

void Token_drop(Token *t) {
    if (t->id != 0) {
        drops++;
        t->id = 0;
    }
}

Token Token_make(int id) {
    Token t;
    t.id = id;
    return t;
}

int main(void) {
    Token a = Token_make(7);
    Token b = cplus_move(a);
    printf("a=%d b=%d drops=%d\n", a.id, b.id, drops);
    return 0;
}
