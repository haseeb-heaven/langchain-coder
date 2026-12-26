/* Regression coverage for string buffer aliasing and lifetime boundaries.
 *
 * Positive + negative checks for:
 *   - remove() refuses a needle that points into the string's own buffer
 *   - replace() refuses a pattern that points into the string's own buffer
 *   - replace() still accepts a replacement that aliases its own buffer
 *   - in-place append/substr/copy_from self-aliasing stay correct
 *   - a view of a dropped string fails closed (data() == NULL, reads are 0)
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/string.hp"

static int hs_checks = 0;
static int hs_failures = 0;

static void hs_ck(const char *tag, int cond) {
    hs_checks++;
    if (!cond)
        hs_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static void hs_remove_alias(void) {
    string s = string("abcabc");
    const char *own;
    int rc;
    own = s.c_str();
    rc = s.remove(own + 1u);
    hs_ck("remove_alias_mid_refused", rc == -1);
    hs_ck("remove_alias_mid_unchanged",
          s.size() == 6u && s.equals("abcabc"));
    rc = s.remove(own);
    hs_ck("remove_alias_base_refused", rc == -1);
    hs_ck("remove_alias_base_unchanged", s.equals("abcabc"));
    hs_ck("remove_alias_category",
          stdlib_last_error_category() == STDLIB_CATEGORY_INVALID);
}

static void hs_remove_plain(void) {
    string s = string("abcabc");
    int rc;
    rc = s.remove("bc");
    hs_ck("remove_plain_rc", rc == 2);
    hs_ck("remove_plain_value", s.equals("aa"));
    rc = s.remove("zz");
    hs_ck("remove_absent_rc", rc == 0 && s.equals("aa"));
}

static void hs_replace_alias(void) {
    string t = string("xyxy");
    const char *own;
    int rc;
    own = t.c_str();
    rc = t.replace(own + 2u, "z");
    hs_ck("replace_from_alias_refused", rc == -1);
    hs_ck("replace_from_alias_unchanged", t.equals("xyxy"));
    hs_ck("replace_from_alias_category",
          stdlib_last_error_category() == STDLIB_CATEGORY_INVALID);
    /* `to` aliasing the string is supported: the fresh buffer is filled
     * before the old one is released. */
    rc = t.replace("x", own + 2u);
    hs_ck("replace_to_alias_rc", rc == 2);
    hs_ck("replace_to_alias_value", t.equals("xyyxyy"));
}

static void hs_inplace_alias(void) {
    string s = string("ab");
    string *self = &s;
    int rc;
    rc = s.append(s.c_str());
    hs_ck("append_self_inplace", rc == 0 && s.equals("abab"));
    rc = s.append(s.c_str());
    hs_ck("append_self_grow", rc == 0 && s.equals("abababab"));
    rc = s.copy_from(self);
    hs_ck("copy_from_self", rc == 0 && s.equals("abababab"));
    {
        char buf[8];
        memset(buf, 0, sizeof(buf));
        rc = s.substr(4u, 4u, buf, sizeof(buf));
        hs_ck("substr_ok", rc == 0 && strcmp(buf, "abab") == 0);
    }
}

static void hs_view_lifetime(void) {
    string s = string("hello");
    string_view v = s.to_view();
    hs_ck("view_live_data", v.data() != (const char *)0);
    hs_ck("view_live_value", v.equals("hello") == 1 && v.size() == 5u);
    s.clear();
    hs_ck("view_stale_after_clear",
          v.data() == (const char *)0 && v.first() == '\0' &&
              v.contains("hello") == 0);
    hs_ck("view_stale_not_equal", v.equals("hello") == 0);
}

int main(void) {
    hs_remove_alias();
    hs_remove_plain();
    hs_replace_alias();
    hs_inplace_alias();
    hs_view_lifetime();

    printf("HARDENING_STRING_ALIAS %d %d\n", hs_checks, hs_failures);
    return hs_failures == 0 ? 0 : 1;
}
