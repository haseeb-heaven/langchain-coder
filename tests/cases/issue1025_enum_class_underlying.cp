#include <stdio.h>

enum class Small : unsigned char { A = 1, B = 200 };
enum class Word : short { X = -2 };
enum class Plain { P = 1 };

int main(void) {
    Small s = Small::B;
    printf("%zu %zu %zu %d %d\n", sizeof(Small), sizeof(Word), sizeof(Plain),
           (int)s, (int)Word::X);
    return 0;
}
