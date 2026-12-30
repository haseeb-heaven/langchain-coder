/* Environment methods take the owning C+ string type, not a raw char*. */
#include "stdlib/process.hp"

int main(void) {
    Environment env = Environment();
    return env.contains("PATH");
}
