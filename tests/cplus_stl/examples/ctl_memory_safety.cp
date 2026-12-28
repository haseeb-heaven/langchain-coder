/* Comprehensive CTL memory-safety, list lifecycle, alloc-failure, and policy test. */
#include "stdlib/ctl/ctl.hp"
#include <stdio.h>

typedef struct ResElem {
    int id;
    int owned;
} ResElem;

static int g_res_live = 0;

static void res_dtor(ResElem *e) {
    if (e != (ResElem*)0 && e->owned) {
        g_res_live--;
        e->owned = 0;
    }
}

static int res_copy(ResElem *dst, const ResElem *src) {
    dst->id = src->id;
    dst->owned = src->owned;
    if (dst->owned) g_res_live++;
    return 0;
}

static void res_move(ResElem *dst, ResElem *src) {
    dst->id = src->id;
    dst->owned = src->owned;
    src->owned = 0;
}

CPLUS_CTL_LIST_DEFINE(int, ms_list_ds, data_stack)
CPLUS_CTL_LIST_DEFINE(int, ms_list_ar, cplus_stl_policy_arena)
CPLUS_CTL_LIST_DEFINE(int, ms_list_st, stack)
CPLUS_CTL_LIST_DEFINE(int, ms_list_sc, scope)
CPLUS_CTL_LIST_DEFINE(int, ms_list_pl, pool)
CPLUS_CTL_LIST_DEFINE(ResElem, ms_res_list, data_stack)

CPLUS_CTL_DEQUE_DEFINE(int, ms_deq, data_stack)
CPLUS_CTL_SET_DEFINE(int, ms_set, data_stack)
CPLUS_CTL_STACK_DEFINE(int, ms_stk, data_stack)
CPLUS_CTL_QUEUE_DEFINE(int, ms_que, data_stack)
CPLUS_CTL_ARRAY_DEFINE(int, 4, ms_arr)

#define TEST_POLICY_LIST(TAG)                                                  \
  do {                                                                         \
    TAG##_list *l = TAG##_create();                                            \
    TAG##_list *other = TAG##_create();                                        \
    TAG##_iter it;                                                             \
    int sum = 0;                                                               \
    int cyc;                                                                   \
    if (!l || !other || !TAG##_empty(l) || !TAG##_validate(l)) return 10;      \
    TAG##_clear(l);                                                            \
    TAG##_reverse(l);                                                          \
    if (TAG##_erase(l, 0u) != -1 || !TAG##_validate(l)) return 11;             \
    for (cyc = 0; cyc < 50; ++cyc) {                                           \
      if (TAG##_push_back(l, cyc) != 0) return 12;                             \
      if (TAG##_push_front(l, cyc + 100) != 0) return 13;                      \
      if (TAG##_insert(l, 1u, cyc + 200) != 0) return 14;                      \
      if (!TAG##_validate(l) || TAG##_length(l) != 3u) return 15;              \
      TAG##_clear(l);                                                          \
      if (!TAG##_empty(l) || !TAG##_validate(l)) return 16;                    \
    }                                                                          \
    if (TAG##_push_back(l, 1) != 0 || TAG##_push_back(l, 2) != 0 ||            \
        TAG##_push_back(l, 3) != 0) return 17;                                 \
    TAG##_reverse(l);                                                          \
    if (TAG##_front(l) != 3 || TAG##_back(l) != 1) return 18;                  \
    for (it = TAG##_begin(l); !TAG##_it_done(it); TAG##_it_next(&it))          \
      sum += TAG##_it_value(it);                                               \
    if (sum != 6) return 19;                                                   \
    if (TAG##_erase(l, 1u) != 0 || TAG##_length(l) != 2u || !TAG##_validate(l))\
      return 20;                                                               \
    if (TAG##_push_back(other, 99) != 0) return 21;                            \
    if (TAG##_swap(l, other) != 0 || TAG##_length(l) != 1u ||                  \
        TAG##_front(l) != 99) return 22;                                       \
    TAG##_destroy_ptr(&other);                                                 \
    TAG##_destroy_ptr(&other);                                                 \
    TAG##_destroy_ptr(&l);                                                     \
    TAG##_destroy_ptr(&l);                                                     \
  } while (0)

static int test_list_policies_and_ops(void) {
    TEST_POLICY_LIST(ms_list_ds);
    TEST_POLICY_LIST(ms_list_ar);
    TEST_POLICY_LIST(ms_list_st);
    TEST_POLICY_LIST(ms_list_sc);
    TEST_POLICY_LIST(ms_list_pl);
    return 0;
}

static int test_list_resources_and_scopes(void) {
    ms_res_list_list *outer = ms_res_list_create();
    ms_res_list_list *inner;
    ResElem a = {1, 1}, b = {2, 1}, c = {3, 1}, d = {4, 1}, popped;
    if (!outer) return 30;
    ms_res_list_set_elem_hooks(outer, res_dtor, res_copy, res_move);
    if (ms_res_list_push_back(outer, a) != 0) return 31;
    if (ms_res_list_push_front(outer, b) != 0) return 32;
    if (ms_res_list_insert(outer, 1u, c) != 0) return 33;
    if (g_res_live != 3 || !ms_res_list_validate(outer)) return 34;

    inner = ms_res_list_create();
    if (!inner) return 35;
    ms_res_list_set_elem_hooks(inner, res_dtor, res_copy, res_move);
    if (ms_res_list_push_back(inner, d) != 0 || g_res_live != 4) return 36;

    /* Extend outer across inner scope, then inject alloc failure and check rollback. */
    cplus_ctl_inject_alloc_failure(1);
    if (ms_res_list_push_back(outer, d) != -1) return 37;
    cplus_ctl_inject_alloc_failure(0);
    if (!ms_res_list_validate(outer) || g_res_live != 4) return 38;

    if (ms_res_list_erase(outer, 1u) != 0 || g_res_live != 3) return 39;
    popped = ms_res_list_pop_front(outer);
    if (popped.id != 2 || g_res_live != 3) return 40;
    res_dtor(&popped);
    if (g_res_live != 2) return 41;

    ms_res_list_destroy_ptr(&inner);
    if (g_res_live != 1) return 42;
    ms_res_list_clear(outer);
    if (g_res_live != 0 || !ms_res_list_empty(outer) || !ms_res_list_validate(outer))
      return 43;
    ms_res_list_destroy_ptr(&outer);
    if (g_res_live != 0) return 44;

    /* Null & alloc-failure create checks (via destroy_ptr nulling). */
    {
      ms_res_list_list *null_list = ms_res_list_create();
      ms_res_list_destroy_ptr(&null_list);
      if (ms_res_list_push_back(null_list, a) != -1) return 45;
      if (ms_res_list_validate(null_list) != 0) return 46;
    }
    cplus_ctl_inject_alloc_failure(1);
    if (ms_res_list_create() != (ms_res_list_list*)0) return 47;
    cplus_ctl_inject_alloc_failure(0);
    return 0;
}

static unsigned int fuzz_next(unsigned int *state) {
    *state = (*state * 1664525u) + 1013904223u;
    return *state;
}

static int test_ctl_deterministic_fuzz(void) {
    unsigned int seed = 0xC0DEF00Du;
    ms_list_ds_list *l = ms_list_ds_create();
    ms_deq_deque *d = ms_deq_create();
    ms_set_set *s = ms_set_create();
    ms_stk_stack *st = ms_stk_create();
    ms_que_queue *q = ms_que_create();
    size_t expected_len = 0u;
    int step;
    if (!l || !d || !s || !st || !q) return 70;
    for (step = 0; step < 500; ++step) {
      unsigned int r = fuzz_next(&seed);
      unsigned int op = r % 8u;
      int val = (int)(r % 1000u);
      if (op == 0u || expected_len == 0u) {
        if (ms_list_ds_push_back(l, val) != 0) return 71;
        expected_len++;
      } else if (op == 1u) {
        if (ms_list_ds_push_front(l, val) != 0) return 72;
        expected_len++;
      } else if (op == 2u) {
        size_t pos = (size_t)(fuzz_next(&seed) & 7u);
        if (pos > expected_len) pos = expected_len;
        if (ms_list_ds_insert(l, pos, val) != 0) return 73;
        expected_len++;
      } else if (op == 3u) {
        size_t pos = (size_t)(fuzz_next(&seed) & 7u);
        if (pos >= expected_len) pos = expected_len - 1u;
        if (ms_list_ds_erase(l, pos) != 0) return 74;
        expected_len--;
      } else if (op == 4u) {
        (void)ms_list_ds_pop_back(l);
        expected_len--;
      } else if (op == 5u) {
        (void)ms_list_ds_pop_front(l);
        expected_len--;
      } else if (op == 6u) {
        ms_list_ds_reverse(l);
      } else {
        ms_list_ds_clear(l);
        expected_len = 0u;
      }
      if (ms_list_ds_length(l) != expected_len || !ms_list_ds_validate(l))
        return 75;

      /* Exercise deque/set/stack/queue under deterministic ops. */
      if ((step & 3) == 0) {
        if (ms_deq_push_back(d, val) != 0 || ms_stk_push(st, val) != 0 ||
            ms_que_push(q, val) != 0 || ms_set_insert(s, val % 32) < 0)
          return 76;
      } else if ((step & 3) == 3) {
        if (ms_deq_length(d) > 0u) (void)ms_deq_pop_front(d);
        if (ms_stk_length(st) > 0u) (void)ms_stk_pop(st);
        if (ms_que_length(q) > 0u) (void)ms_que_pop(q);
        (void)ms_set_erase(s, val % 32);
      }
    }
    ms_list_ds_destroy_ptr(&l);
    ms_deq_destroy_ptr(&d);
    ms_set_destroy_ptr(&s);
    ms_stk_destroy_ptr(&st);
    ms_que_destroy_ptr(&q);
    return 0;
}

static int test_other_containers_and_print(void) {
    ms_deq_deque *d = ms_deq_create();
    ms_set_set *s = ms_set_create();
    ms_stk_stack *st = ms_stk_create();
    ms_que_queue *q = ms_que_create();
    ms_arr_array arr;
    string name = "Haseeb";
    name.append(" HM");
    print("Name is {}\n", name);

    if (!d || !s || !st || !q) return 50;
    ms_arr_init(&arr);
    ms_arr_fill(&arr, 7);
    if (ms_arr_at(&arr, 3u) != 7) return 51;

    cplus_ctl_inject_alloc_failure(1);
    if (ms_deq_push_back(d, 1) != -1) return 52;
    cplus_ctl_inject_alloc_failure(1);
    if (ms_set_insert(s, 1) != -1) return 53;
    cplus_ctl_inject_alloc_failure(1);
    if (ms_stk_push(st, 1) != -1) return 54;
    cplus_ctl_inject_alloc_failure(1);
    if (ms_que_push(q, 1) != -1) return 55;
    cplus_ctl_inject_alloc_failure(0);

    if (ms_deq_push_back(d, 11) != 0 || ms_deq_pop_front(d) != 11) return 56;
    if (ms_set_insert(s, 22) != 1 || !ms_set_contains(s, 22)) return 57;
    if (ms_stk_push(st, 33) != 0 || ms_stk_pop(st) != 33) return 58;
    if (ms_que_push(q, 44) != 0 || ms_que_pop(q) != 44) return 59;

    ms_deq_destroy_ptr(&d); ms_deq_destroy_ptr(&d);
    ms_set_destroy_ptr(&s); ms_set_destroy_ptr(&s);
    ms_stk_destroy_ptr(&st); ms_stk_destroy_ptr(&st);
    ms_que_destroy_ptr(&q); ms_que_destroy_ptr(&q);
    return 0;
}

int main(void) {
    int rc = test_list_policies_and_ops();
    if (rc != 0) return rc;
    rc = test_list_resources_and_scopes();
    if (rc != 0) return rc;
    rc = test_other_containers_and_print();
    if (rc != 0) return rc;
    rc = test_ctl_deterministic_fuzz();
    if (rc != 0) return rc;
    printf("CTL_MEMORY_SAFETY_OK\n");
    return 0;
}
