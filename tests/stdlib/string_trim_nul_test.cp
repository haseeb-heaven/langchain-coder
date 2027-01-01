/* string::trim() returns a copy that carries the trimmed byte count, so bytes
 * after an embedded NUL inside the kept window survive (issue #1029).  The
 * in-place trim was already correct; only the returned copy stopped at the
 * first NUL because it was rebuilt with strlen.  Self-verifying: exits non-zero
 * on any failed check. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/string.hp"

static int checks = 0;
static int failures = 0;

static void ck(int cond, const char *tag) {
    ++checks;
    if (!cond) {
        ++failures;
        println("FAIL {}", tag);
    }
}

static void trim_embedded_nul(void) {
    string body = string("");
    string copy = string("");

    ck(body.assign_n("  a\0b  ", 7) == 0, "assign_n_rc");
    copy = body.trim();
    ck(body.size() == 3u, "trim_window_size");
    ck(copy.size() == 3u, "trim_copy_size");
    ck(body.at(0) == 'a' && body.at(1) == '\0' && body.at(2) == 'b',
       "trim_window_bytes");
    ck(copy.at(0) == 'a' && copy.at(1) == '\0' && copy.at(2) == 'b',
       "trim_copy_bytes");
}

static void trim_noop_keeps_window(void) {
    string body = string("");
    string copy = string("");

    ck(body.assign_n("a\0b", 3) == 0, "noop_assign_n_rc");
    copy = body.trim();
    ck(body.size() == 3u && copy.size() == 3u, "noop_sizes");
    ck(copy.at(0) == 'a' && copy.at(1) == '\0' && copy.at(2) == 'b',
       "noop_copy_bytes");
}

static void trim_blank_empties(void) {
    string body = string("");
    string copy = string("");

    ck(body.assign_n("   ", 3) == 0, "blank_assign_n_rc");
    copy = body.trim();
    ck(body.size() == 0u && copy.size() == 0u, "blank_sizes");
}

int main(void) {
    trim_embedded_nul();
    trim_noop_keeps_window();
    trim_blank_empties();

    println("STRING_TRIM_NUL {} {}", checks, failures);
    return failures == 0 ? 0 : 1;
}
