/* Regression coverage for container bounds and invalid-state handling.
 *
 * Proves (with positive and negative checks):
 *   - out-of-range index on vector/slice/deque/list/string is refused
 *   - empty container pop/top/front/at operations fail without touching out
 *   - use after clear() and a view outliving its owner fail closed
 *   - self copy_from() is a no-op and containers are reusable after clear()
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/vector.hp"
#include "stdlib/string.hp"
#include "stdlib/collections.hp"

static int hb_checks = 0;
static int hb_failures = 0;

static void hb_ck(const char *tag, int cond) {
    hb_checks++;
    if (!cond)
        hb_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static slice hb_dangling_view(void) {
    vector v = vector();
    v.push_back(11);
    v.push_back(22);
    return v.view();
}

static void hb_vector_bounds(void) {
    vector v = vector();
    vector *self = &v;
    int out = -1;
    slice sl;
    slice sub;

    hb_ck("vec_empty_size", v.size() == 0u);
    hb_ck("vec_empty_pop", v.pop_back(&out) == -1);
    hb_ck("vec_empty_at_checked", v.at_checked(0u, &out) == -1);
    hb_ck("vec_empty_at", v.at(0u) == 0);
    hb_ck("vec_empty_erase", v.erase(0u, &out) == -1);
    hb_ck("vec_empty_insert_far", v.insert(1u, 5) == -1);
    hb_ck("vec_empty_insert_ok", v.insert(0u, 5) == 0 && v.size() == 1u);
    hb_ck("vec_push", v.push_back(6) == 0 && v.push_back(7) == 0);
    hb_ck("vec_at_valid", v.at_checked(2u, &out) == 0 && out == 7);
    hb_ck("vec_at_past_end", v.at_checked(3u, &out) == -1 && out == 7);
    hb_ck("vec_at_compat_oob", v.at(3u) == 0);
    hb_ck("vec_erase_oob", v.erase(3u, &out) == -1 && v.size() == 3u);
    hb_ck("vec_insert_past_end", v.insert(4u, 1) == -1 && v.size() == 3u);
    hb_ck("vec_copy_self", v.copy_from(self) == 0 &&
                               v.size() == 3u && v.at(0u) == 5);
    sl = v.view();
    hb_ck("vec_slice_live", sl.valid() == 1 && sl.size() == 3u);
    hb_ck("vec_slice_oob", sl.at_checked(3u, &out) == -1 &&
                               sl.set_checked(3u, 9) == -1);
    sub = sl.sub(3u, 2u);
    hb_ck("vec_slice_sub_oob_empty", sub.size() == 0u && sub.valid() == 0);
    v.clear();
    hb_ck("vec_after_clear_size", v.size() == 0u);
    hb_ck("vec_after_clear_at", v.at_checked(0u, &out) == -1);
    hb_ck("vec_slice_stale_after_clear",
          sl.stale() == 1 && sl.valid() == 0 && sl.data() == (int *)0 &&
              sl.at_checked(0u, &out) == -1);
    hb_ck("vec_reuse_after_clear", v.push_back(42) == 0 &&
                                       v.size() == 1u && v.at(0u) == 42);
}

static void hb_slice_after_drop(void) {
    slice sl = hb_dangling_view();
    int out = -1;
    hb_ck("drop_view_stale", sl.stale() == 1 && sl.valid() == 0);
    hb_ck("drop_view_data_null", sl.data() == (int *)0);
    hb_ck("drop_view_read_refused", sl.at_checked(0u, &out) == -1);
    hb_ck("drop_view_write_refused", sl.set_checked(0u, 1) == -1);
}

static void hb_collections_bounds(void) {
    deque dq = deque();
    list ls = list();
    stack st = stack();
    queue qu = queue();
    intmap im = intmap();
    strmap sm = strmap();
    intset is = intset();
    char key[2];
    int out = -1;

    key[0] = 'k';
    key[1] = '\0';

    hb_ck("deq_empty", dq.size() == 0u && dq.pop_front(&out) == -1 &&
                           dq.pop_back(&out) == -1 &&
                           dq.at_checked(0u, &out) == -1);
    hb_ck("deq_push", dq.push_back(1) == 0 && dq.push_front(0) == 0 &&
                          dq.size() == 2u);
    hb_ck("deq_oob", dq.at_checked(2u, &out) == -1);
    hb_ck("deq_at", dq.at_checked(1u, &out) == 0 && out == 1);
    dq.clear();
    hb_ck("deq_after_clear", dq.size() == 0u && dq.at_checked(0u, &out) == -1 &&
                                 dq.push_back(9) == 0 && dq.size() == 1u);

    hb_ck("list_empty", ls.size() == 0u && ls.pop_front(&out) == -1 &&
                            ls.pop_back(&out) == -1 &&
                            ls.at_checked(0u, &out) == -1);
    hb_ck("list_push", ls.push_back(1) == 0 && ls.push_front(0) == 0 &&
                           ls.size() == 2u);
    hb_ck("list_oob", ls.at_checked(2u, &out) == -1);
    hb_ck("list_at", ls.at_checked(1u, &out) == 0 && out == 1);
    ls.clear();
    hb_ck("list_after_clear", ls.size() == 0u &&
                                  ls.at_checked(0u, &out) == -1 &&
                                  ls.push_back(4) == 0 && ls.size() == 1u);

    hb_ck("stack_empty", st.size() == 0u && st.pop(&out) == -1 &&
                             st.top_checked(&out) == -1);
    hb_ck("stack_push", st.push(3) == 0 && st.top_checked(&out) == 0 &&
                            out == 3);
    st.clear();
    hb_ck("stack_after_clear", st.size() == 0u && st.pop(&out) == -1);

    hb_ck("queue_empty", qu.size() == 0u && qu.pop(&out) == -1 &&
                             qu.front_checked(&out) == -1);
    hb_ck("queue_push", qu.push(5) == 0 && qu.front_checked(&out) == 0 &&
                            out == 5);
    qu.clear();
    hb_ck("queue_after_clear", qu.size() == 0u && qu.pop(&out) == -1);

    hb_ck("intmap_empty", im.size() == 0u && im.get(1, &out) == -1 &&
                              im.remove(1) == -1 && im.contains(1) == 0);
    hb_ck("intmap_put", im.put(1, 10) == 0 && im.get(1, &out) == 0 &&
                            out == 10 && im.size() == 1u);
    hb_ck("intmap_null_out", im.get(1, (int *)0) == -1);
    im.clear();
    hb_ck("intmap_after_clear", im.size() == 0u && im.get(1, &out) == -1 &&
                                    im.put(2, 20) == 0 && im.size() == 1u);

    hb_ck("strmap_empty", sm.size() == 0u && sm.get(key, &out) == -1 &&
                              sm.remove(key) == -1 && sm.contains(key) == 0);
    hb_ck("strmap_put", sm.put(key, 7) == 0 && sm.get(key, &out) == 0 &&
                            out == 7);
    sm.clear();
    hb_ck("strmap_after_clear", sm.size() == 0u && sm.get(key, &out) == -1 &&
                                    sm.put(key, 8) == 0 && sm.size() == 1u);

    hb_ck("intset_empty", is.size() == 0u && is.remove(1) == -1 &&
                              is.contains(1) == 0);
    hb_ck("intset_insert", is.insert(4) == 0 && is.contains(4) == 1 &&
                               is.insert(4) == 0 && is.size() == 1u);
    hb_ck("intset_remove", is.remove(4) == 0 && is.contains(4) == 0);
    is.clear();
    hb_ck("intset_after_clear", is.size() == 0u && is.insert(9) == 0 &&
                                    is.size() == 1u);
}

static void hb_string_invalid(void) {
    string s = string("hello");
    string *self = &s;
    char buf[4];

    hb_ck("str_at_oob", s.at(5u) == '\0' && s.at(99u) == '\0');
    hb_ck("str_substr_start_oob",
          s.substr(6u, 1u, buf, sizeof(buf)) == -1);
    hb_ck("str_substr_clamped",
          s.substr(3u, 99u, buf, sizeof(buf)) == 0 &&
              strcmp(buf, "lo") == 0);
    hb_ck("str_field_oob", s.field(',', 1u, buf, sizeof(buf)) == -1);
    hb_ck("str_split_zero_fields",
          s.split(',', buf, 0u, sizeof(buf)) == 0u);
    hb_ck("str_copy_self", s.copy_from(self) == 0 && s.equals("hello"));
    s.clear();
    hb_ck("str_after_clear", s.size() == 0u && s.valid() == 1 &&
                                 s.equals("") == 1 && s.at(0u) == '\0');
    hb_ck("str_append_after_clear", s.append("new") == 0 &&
                                        s.equals("new"));
}

int main(void) {
    hb_vector_bounds();
    hb_slice_after_drop();
    hb_collections_bounds();
    hb_string_invalid();

    printf("HARDENING_BOUNDS_INVALID %d %d\n", hb_checks, hb_failures);
    return hb_failures == 0 ? 0 : 1;
}
