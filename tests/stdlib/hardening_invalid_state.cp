/* Invalid-state and bounds regression coverage for the stdlib containers.
 *
 * Positive + negative checks for:
 *   - out-of-range access on vector/slice/deque/list/string
 *   - empty-container pop/top/front/get/remove operations
 *   - reuse after clear() and views that outlive their owner
 *   - self copy_from() and string self-append
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/vector.hp"
#include "stdlib/string.hp"
#include "stdlib/collections.hp"

static int his_checks = 0;
static int his_failures = 0;

static void his_ck(const char *tag, int cond) {
    his_checks++;
    if (!cond)
        his_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static slice his_dangling_view(void) {
    vector v = vector();
    v.push_back(11);
    v.push_back(22);
    return v.view();
}

static void his_vector(void) {
    vector v = vector();
    vector *self = &v;
    int out = -1;
    slice sl;
    slice sub;

    his_ck("vec_empty_ops", v.size() == 0u && v.pop_back(&out) == -1 &&
                                v.at_checked(0u, &out) == -1 &&
                                v.erase(0u, &out) == -1 &&
                                v.insert(1u, 5) == -1);
    his_ck("vec_insert_ok", v.insert(0u, 5) == 0 && v.size() == 1u);
    his_ck("vec_push", v.push_back(6) == 0 && v.push_back(7) == 0);
    his_ck("vec_at_valid", v.at_checked(2u, &out) == 0 && out == 7);
    his_ck("vec_at_past_end", v.at_checked(3u, &out) == -1 && out == 7);
    his_ck("vec_erase_oob", v.erase(3u, &out) == -1 && v.size() == 3u);
    his_ck("vec_copy_self", v.copy_from(self) == 0 &&
                               v.size() == 3u && v.at(0u) == 5);
    sl = v.view();
    his_ck("vec_slice_live", sl.valid() == 1 && sl.size() == 3u);
    his_ck("vec_slice_oob", sl.at_checked(3u, &out) == -1 &&
                               sl.set_checked(3u, 9) == -1);
    sub = sl.sub(3u, 2u);
    his_ck("vec_slice_sub_oob_empty", sub.size() == 0u && sub.valid() == 0);
    v.clear();
    his_ck("vec_after_clear", v.size() == 0u &&
                                 v.at_checked(0u, &out) == -1 &&
                                 sl.stale() == 1 && sl.valid() == 0 &&
                                 sl.data() == (int *)0);
    his_ck("vec_reuse_after_clear", v.push_back(42) == 0 &&
                                       v.size() == 1u && v.at(0u) == 42);
}

static void his_slice_lifetime(void) {
    slice sl = his_dangling_view();
    int out = -1;
    his_ck("drop_view_stale", sl.stale() == 1 && sl.valid() == 0);
    his_ck("drop_view_data_null", sl.data() == (int *)0);
    his_ck("drop_view_refused", sl.at_checked(0u, &out) == -1 &&
                                   sl.set_checked(0u, 1) == -1);
}

static void his_collections(void) {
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
    his_ck("deq_empty", dq.size() == 0u && dq.pop_front(&out) == -1 &&
                           dq.pop_back(&out) == -1 &&
                           dq.at_checked(0u, &out) == -1);
    his_ck("deq_oob", dq.push_back(1) == 0 && dq.push_front(0) == 0 &&
                          dq.size() == 2u && dq.at_checked(2u, &out) == -1);
    dq.clear();
    his_ck("deq_after_clear", dq.size() == 0u &&
                                 dq.at_checked(0u, &out) == -1 &&
                                 dq.push_back(9) == 0);

    his_ck("list_empty", ls.size() == 0u && ls.pop_front(&out) == -1 &&
                            ls.pop_back(&out) == -1 &&
                            ls.at_checked(0u, &out) == -1);
    his_ck("list_oob", ls.push_back(1) == 0 && ls.push_front(0) == 0 &&
                           ls.at_checked(2u, &out) == -1);
    ls.clear();
    his_ck("list_after_clear", ls.size() == 0u &&
                                  ls.at_checked(0u, &out) == -1 &&
                                  ls.push_back(4) == 0);

    his_ck("stack_empty", st.size() == 0u && st.pop(&out) == -1 &&
                             st.top_checked(&out) == -1);
    his_ck("stack_push", st.push(3) == 0 && st.top_checked(&out) == 0 &&
                            out == 3);
    st.clear();
    his_ck("stack_after_clear", st.size() == 0u && st.pop(&out) == -1);

    his_ck("queue_empty", qu.size() == 0u && qu.pop(&out) == -1 &&
                             qu.front_checked(&out) == -1);
    his_ck("queue_push", qu.push(5) == 0 && qu.front_checked(&out) == 0 &&
                            out == 5);
    qu.clear();
    his_ck("queue_after_clear", qu.size() == 0u && qu.pop(&out) == -1);

    his_ck("intmap_empty", im.size() == 0u && im.get(1, &out) == -1 &&
                              im.remove(1) == -1 && im.contains(1) == 0);
    his_ck("intmap_put", im.put(1, 10) == 0 && im.get(1, &out) == 0 &&
                            out == 10);
    im.clear();
    his_ck("intmap_after_clear", im.size() == 0u && im.get(1, &out) == -1 &&
                                    im.put(2, 20) == 0);

    his_ck("strmap_empty", sm.size() == 0u && sm.get(key, &out) == -1 &&
                              sm.remove(key) == -1 && sm.contains(key) == 0);
    his_ck("strmap_put", sm.put(key, 7) == 0 && sm.get(key, &out) == 0 &&
                            out == 7);
    sm.clear();
    his_ck("strmap_after_clear", sm.size() == 0u && sm.get(key, &out) == -1 &&
                                    sm.put(key, 8) == 0);

    his_ck("intset_empty", is.size() == 0u && is.remove(1) == -1 &&
                              is.contains(1) == 0);
    his_ck("intset_ops", is.insert(4) == 0 && is.contains(4) == 1 &&
                             is.insert(4) == 0 && is.size() == 1u &&
                             is.remove(4) == 0 && is.contains(4) == 0);
    is.clear();
    his_ck("intset_after_clear", is.size() == 0u && is.insert(9) == 0);
}

static void his_string(void) {
    string s = string("hello");
    string *self = &s;
    char buf[4];

    his_ck("str_at_oob", s.at(5u) == '\0' && s.at(99u) == '\0');
    his_ck("str_substr_start_oob", s.substr(6u, 1u, buf, sizeof(buf)) == -1);
    his_ck("str_field_oob", s.field(',', 1u, buf, sizeof(buf)) == -1);
    his_ck("str_split_zero_fields",
           s.split(',', buf, 0u, sizeof(buf)) == 0u);
    his_ck("str_copy_self", s.copy_from(self) == 0 && s.equals("hello"));
    his_ck("str_append_self", s.append(s.c_str()) == 0 &&
                                  s.equals("hellohello"));
    s.clear();
    his_ck("str_after_clear", s.size() == 0u && s.valid() == 1 &&
                                 s.equals("") == 1 && s.at(0u) == '\0');
    his_ck("str_append_after_clear", s.append("new") == 0 &&
                                        s.equals("new"));
}

int main(void) {
    his_vector();
    his_slice_lifetime();
    his_collections();
    his_string();

    printf("HARDENING_INVALID_STATE %d %d\n", his_checks, his_failures);
    return his_failures == 0 ? 0 : 1;
}
