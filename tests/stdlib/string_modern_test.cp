/* std::string-parity coverage for stdlib/string.hp: the dynamic read_line,
 * the modern API surface (assign/insert/erase/replace_at/resize/shrink/swap,
 * the find family, owning substr, view helpers) and the safety contracts
 * (out-of-range offsets and aliasing are refused without touching the
 * string).  Self-verifying: exits non-zero on any failed check.
 *
 * stdin (string_modern_test.stdin): a 600-byte line, a CRLF line, a final
 * line without a newline, then EOF.
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/string.hp"

static int checks = 0;
static int failures = 0;

static void ck(int cond, const char *tag) {
    ++checks;
    if (!cond) {
        ++failures;
        println("FAIL", tag);
    }
}

static void test_read_line(void) {
    string line = string("");
    char expect[601];
    int i;
    for (i = 0; i < 600; i++)
        expect[i] = (char)('a' + (i % 26));
    expect[600] = '\0';
    ck(line.read_line() == STDLIB_OK, "rl_status");
    ck(line.size() == 600u, "rl_long_len");
    ck(line.equals(expect) == 1, "rl_long_content");
    ck(line.read_line() == STDLIB_OK, "rl2_status");
    ck(line.equals("second line") == 1, "rl2_crlf");
    ck(line.read_line() == STDLIB_OK, "rl3_status");
    ck(line.equals("tail") == 1, "rl3_eof_line");
    ck(line.read_line() == STDLIB_EOF, "rl4_eof");
    ck(line.equals("tail") == 1, "rl4_keeps_contents");
}

static void test_assign_append(void) {
    string s = string("hello");
    string t = string(" world");
    ck(s.assign("abc") == 0 && s.equals("abc") && s.size() == 3u, "assign");
    ck(s.assign_n("wxyz", 2) == 0 && s.equals("wx"), "assign_n");
    ck(s.assign("") == 0 && s.size() == 0u && s.empty() == 1, "assign_empty");
    s.assign("ab");
    ck(s.append_n("cdef", 2) == 0 && s.equals("abcd"), "append_n");
    ck(s.append_str(&t) == 0 && s.equals("abcd world"), "append_str");
    ck(s.append_str(&s) == 0 && s.size() == 20u &&
           s.equals("abcd worldabcd world") == 1,
       "append_str_self");
}

static void test_insert_erase_replace(void) {
    string s = string("heo");
    ck(s.insert(2, "ll") == 0 && s.equals("hello"), "insert_mid");
    ck(s.insert(0, ">") == 0 && s.equals(">hello"), "insert_front");
    ck(s.insert(s.size(), "!") == 0 && s.equals(">hello!"), "insert_end");
    ck(s.insert(99, "x") == -1 && s.equals(">hello!"), "insert_oob");
    ck(s.insert(1, s.c_str()) == -1 && s.equals(">hello!"), "insert_alias");

    s.assign("abcdef");
    ck(s.erase(1, 2) == 0 && s.equals("adef"), "erase");
    ck(s.erase(99, 1) == -1 && s.equals("adef"), "erase_oob");
    ck(s.erase(2, 99) == 0 && s.equals("ad"), "erase_clamped");
    ck(s.erase(2, 1) == 0 && s.equals("ad"), "erase_at_end_noop");

    s.assign("hello world");
    ck(s.replace_at(6, 5, "there") == 0 && s.equals("hello there"),
       "replace_at");
    ck(s.replace_at(0, 0, ">> ") == 0 && s.equals(">> hello there"),
       "replace_at_grow");
    ck(s.replace_at(0, 3, "") == 0 && s.equals("hello there"),
       "replace_at_shrink");
    ck(s.replace_at(99, 1, "x") == -1 && s.equals("hello there"),
       "replace_at_oob");
    ck(s.replace_at(0, 5, s.c_str()) == 0 &&
           s.equals("hello there there") && s.size() == 17u,
       "replace_at_alias");
}

static void test_resize_capacity_swap(void) {
    string s = string("abc");
    ck(s.resize(5, 'z') == 0 && s.equals("abczz"), "resize_grow");
    ck(s.resize(2, 'q') == 0 && s.equals("ab"), "resize_shrink");
    ck(s.resize(2, 'q') == 0 && s.equals("ab"), "resize_same");
    s.assign("abcdef");
    ck(s.reserve(256) == 0 && s.capacity() >= 256u, "reserve");
    ck(s.shrink_to_fit() == 0 && s.capacity() == 7u && s.equals("abcdef"),
       "shrink_to_fit");
    {
        string x = string("left");
        string y = string("right");
        ck(x.swap(&y) == 0 && x.equals("right") && y.equals("left"), "swap");
    }
}

static void test_access(void) {
    string s = string("hi");
    string v = string("xyz");
    string sub;
    char out = '?';
    ck(s.data() != 0 && s.data()[0] == 'h' && s.data()[1] == 'i', "data");
    ck(s.front() == 'h' && s.back() == 'i' && s.first() == 'h' &&
           s.last() == 'i',
       "ends");
    ck(s.pop_back() == 'i' && s.equals("h"), "pop_back");
    ck(s.pop_back() == 'h' && s.equals(""), "pop_back_last");
    ck(s.pop_back() == '\0', "pop_back_empty");
    ck(v.at_checked(1, &out) == 0 && out == 'y', "at_checked");
    out = '?';
    ck(v.at_checked(3, &out) == -1 && out == '?', "at_checked_oob");
    ck(v.at(3) == '\0' && v.at(0) == 'x', "at_compat");
    sub = v.substr_new(1, 10);
    ck(sub.equals("yz") && sub.size() == 2u, "substr_new");
    {
        string empty_sub = v.substr_new(9, 1);
        ck(empty_sub.size() == 0u && empty_sub.empty() == 1, "substr_new_oob");
    }
}

static void test_find_family(void) {
    string f = string("abracadabra");
    ck(f.find("bra") == 1, "find");
    ck(f.find_from("bra", 2) == 8, "find_from");
    ck(f.find_from("bra", 11) == -1, "find_from_at_end");
    ck(f.find_from("bra", 12) == -1, "find_from_oob");
    ck(f.rfind("bra") == 8, "rfind");
    ck(f.rfind("zz") == -1, "rfind_missing");
    ck(f.find_first_of("xyzc") == 4, "find_first_of");
    ck(f.find_first_of("zz") == -1, "find_first_of_missing");
    ck(f.find_last_of("ab") == 10, "find_last_of");
    ck(f.find_last_of("") == -1, "find_last_of_empty_set");
    ck(f.find_first_not_of("ab") == 2, "find_first_not_of");
    ck(f.find_first_not_of("") == 0, "find_first_not_of_empty_set");
    ck(f.find_last_not_of("a") == 9, "find_last_not_of");
    ck(f.find_first_not_of("abracd") == -1, "find_first_not_of_missing");
    {
        string embedded = string("a");
        char raw[3];
        raw[0] = 'b';
        raw[1] = '\0';
        raw[2] = 'c';
        ck(embedded.append_n(raw, 3) == 0 && embedded.size() == 4u, "nul_append");
        ck(embedded.find("c") == 3, "nul_find_window");
    }
}

static void test_view_helpers(void) {
    string owner = string("view me");
    string_view view = owner.to_view();
    string other_text = string("view me");
    string_view other_view = other_text.to_view();
    ck(view.size() == 7u && view.at(0) == 'v' && view.at(7) == '\0',
       "view_at");
    ck(view.find("me") == 5, "view_find");
    ck(view.find_from("e", 4) == 6, "view_find_from");
    ck(view.find_from("e", 8) == -1, "view_find_from_oob");
    ck(view.equals_view(&other_view) == 1, "view_equals");
    other_text.clear();
    ck(view.equals_view(&other_view) == 0, "view_equals_stale");
}

int main(void) {
    test_read_line();
    test_assign_append();
    test_insert_erase_replace();
    test_resize_capacity_swap();
    test_access();
    test_find_family();
    test_view_helpers();
    println("STRING_MODERN", failures == 0 ? 1 : 0);
    printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
