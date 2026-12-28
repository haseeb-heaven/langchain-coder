/* C+ STL 061: arena-policy owning string.
 *
 * Public template API: string<arena> name = "Haseeb"; every owned byte comes
 * from the arena memory policy (no process heap), and the compiler-provided
 * drop()/scope cleanup releases it. The C++-style append/push_back/size/
 * clear/empty/c_str APIs all stay intact.
 *
 * Build: build-alpha/c+ examples/cplus_stl/string_arena.cp --default
 *        --no-werror --sanitize=none -DCPLUS_NO_HEAP -I. -o <bin>
 *        -- build/libc/libcplus_hardened.a
 * Expected stdout (exact):
 *   ARENA Haseeb SIZE 6 EMPTY 0
 *   APPEND Haseeb!! LEN 8 CSTR Haseeb!!
 *   CLEARED 0 1 0
 *   DROPPED 1 FAILURES 0
 */
#include "cplus/cplus.h"
#include "stdlib/io.hp"
#include "stdlib/ctl/string.hp"
#include "stdlib/no_heap.hp" /* policy macros AFTER the stdlib headers */

int main(void) {
    int failures = 0;
    string<arena> name = "Haseeb";
    println("ARENA", name.c_str(), "SIZE", name.size(), "EMPTY", (int)name.empty());
    if (name.append("!") != 0 || name.push_back('!') != 0)
        ++failures;
    println("APPEND", name.c_str(), "LEN", name.len(), "CSTR", name.c_str());
    name.clear();
    println("CLEARED", name.size(), (int)name.empty(), (int)name.c_str()[0]);
    name.drop();
    println("DROPPED", name.size() == 0u ? 1 : 0, "FAILURES", failures);
    return failures == 0 ? 0 : 1;
}
