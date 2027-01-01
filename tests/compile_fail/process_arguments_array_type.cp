/* Process arguments are an array of C strings, never one concatenated string. */
#include "stdlib/process.hp"

int main(void) {
    Error err = Error();
    Process child = Process("/bin/echo");
    return child.set_arguments(1, "not-an-array", &err);
}
