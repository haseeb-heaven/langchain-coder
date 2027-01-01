/* Generic utility types from the C+ class/function template lowering:
 * Optional<T>, Result<T, E>, Pair<T1, T2>, Reference<T>,
 * FunctionReference<R, A> and swap_values<T>.
 *
 * Every call is a real invocation; the process exits 0 only when each one
 * behaves as documented, including owning payload destruction (telemetry
 * balance and no error-callback note for a double free). */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/optional.hp"
#include "stdlib/advanced_result.hp"
#include "stdlib/utility.hp"

static int checks = 0;
static int failures = 0;

static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) {
        failures++;
        printf("FAIL %s\n", tag);
    }
}

typedef struct Point {
    int x;
    int y;
} Point;

static int error_notes = 0;

static void count_error_notes(int category, cplus_exit_code code,
                              const char *message) {
    (void)category;
    (void)code;
    (void)message;
    error_notes++;
}

static long long live_blocks(void) {
    stdlib_telemetry_stats stats;
    stdlib_telemetry_snapshot(&stats);
    return (long long)stats.alloc_count - (long long)stats.free_count;
}

static int double_number(int value) { return value * 2; }
static int add_ten(int value) { return value + 10; }

static Result<int, int> checked_div(int left, int right) {
    if (right == 0) return result_error<int, int>(-1);
    return result_ok<int, int>(left / right);
}

static int optional_checks(void) {
    Optional<int> none = Optional<int>();
    Optional<int> found = Optional<int>(42);
    Optional<int> deduced = optional_some(7);
    Optional<int> explicit_none = optional_none<int>();
    int out = 0;
    ck(none.is_empty() == 1 && none.has_value() == 0, "optional_empty");
    ck(found.has_value() == 1 && found.is_empty() == 0, "optional_present");
    ck(deduced.has_value() == 1 && *deduced.value_pointer() == 7,
       "optional_some_deduced");
    ck(explicit_none.is_empty() == 1, "optional_none_explicit");
    ck(none.get(&out) == 0 && out == 0, "optional_get_empty_checked");
    ck(found.get(&out) == 1 && out == 42, "optional_get_present");
    ck(found.get((int *)0) == 0, "optional_get_null_refused");
    ck(none.value_pointer() == (int *)0, "optional_empty_pointer_null");
    ck(found.value_or(9) == 42 && none.value_or(9) == 9,
       "optional_value_or");
    found.reset();
    ck(found.is_empty() == 1 && found.get(&out) == 0, "optional_reset");
    return 0;
}

static int optional_record_and_nested(void) {
    Point point;
    Point got;
    point.x = 3;
    point.y = 4;
    got.x = 0;
    got.y = 0;
    Optional<Point> record = optional_some(point);
    ck(record.has_value() == 1 && record.get(&got) == 1 &&
           got.x == 3 && got.y == 4,
       "optional_record");

    Optional<int> inner = Optional<int>(5);
    Optional<Optional<int>> nested = Optional<Optional<int>>(inner);
    ck(nested.has_value() == 1, "optional_nested_outer");
    Optional<int> *borrowed = nested.value_pointer();
    ck(borrowed != (Optional<int> *)0 && borrowed->has_value() == 1 &&
           *borrowed->value_pointer() == 5,
       "optional_nested_inner");
    return 0;
}

static int result_checks(void) {
    Result<int, int> ok = result_ok<int, int>(42);
    Result<int, int> bad = result_error<int, int>(7);
    Result<int, int> unset = Result<int, int>();
    Result<int, int> direct = Result<int, int>(11);
    int value = 0;
    int code = 0;
    ck(ok.is_ok() == 1 && ok.is_error() == 0 && ok.is_valid() == 1,
       "result_ok_state");
    ck(bad.is_error() == 1 && bad.is_ok() == 0 && bad.is_valid() == 1,
       "result_error_state");
    ck(unset.is_ok() == 0 && unset.is_error() == 0 && unset.is_valid() == 0,
       "result_unset_detectable");
    ck(direct.is_ok() == 1 && direct.value_or(0) == 11,
       "result_direct_constructor");
    ck(ok.get(&value) == 1 && value == 42, "result_get");
    ck(bad.get(&value) == 0, "result_get_from_error_refused");
    ck(bad.get_error(&code) == 1 && code == 7, "result_get_error");
    ck(ok.get_error(&code) == 0, "result_get_error_from_value_refused");
    ck(ok.get((int *)0) == 0 &&
           bad.get_error((int *)0) == 0,
       "result_null_out_refused");
    ck(ok.value_or(5) == 42 && bad.value_or(5) == 5 && unset.value_or(5) == 5,
       "result_value_or");
    ck(ok.value_pointer() != (int *)0 && *ok.value_pointer() == 42,
       "result_value_pointer");
    ck(ok.error_pointer() == (int *)0 && bad.error_pointer() != (int *)0,
       "result_error_pointer");
    ck(bad.value_pointer() == (int *)0, "result_value_pointer_inactive");

    Result<int, int> computed_ok = checked_div(18, 3);
    Result<int, int> computed_err = checked_div(1, 0);
    ck(computed_ok.is_ok() == 1 && computed_ok.get(&value) == 1 &&
           value == 6,
       "result_returned_success");
    ck(computed_err.is_error() == 1 && computed_err.get_error(&code) == 1 &&
           code == -1,
       "result_returned_error");

    Result<int, int> mutated = Result<int, int>();
    mutated.set_error(13);
    ck(mutated.is_error() == 1 && mutated.get_error(&code) == 1 && code == 13,
       "result_set_error");
    return 0;
}

static int result_owning_error(void) {
    Result<int, string> failure = Result<int, string>();
    failure.set_error(string("boom"));
    ck(failure.is_error() == 1, "result_string_error_state");
    string *problem = failure.error_pointer();
    ck(problem != (string *)0 && problem->equals("boom"),
       "result_string_error_value");
    return 0;
}

static int optional_owning_payload(void) {
    long long before = live_blocks();
    int notes_before = error_notes;
    {
        Optional<string> held = Optional<string>(string("hello"));
        ck(held.has_value() == 1, "optional_string_present");
        string *borrowed = held.value_pointer();
        ck(borrowed != (string *)0 && borrowed->equals("hello"),
           "optional_string_value");
        held.reset();
        ck(held.is_empty() == 1, "optional_string_reset");
    }
    ck(live_blocks() == before, "optional_string_balanced_allocations");
    ck(error_notes == notes_before, "optional_string_no_double_free");
    return 0;
}

static int pair_checks(void) {
    Pair<int, double> numbers = Pair<int, double>(4, 2.5);
    ck(numbers.first == 4 && numbers.second == 2.5, "pair_two_arg");
    Pair<int, string> named = Pair<int, string>();
    ck(named.first == 0 && named.second.valid() == 0, "pair_default_zeroed");
    named.first = 9;
    named.second = string("named");
    ck(named.first == 9 && named.second.equals("named"), "pair_field_write");
    return 0;
}

static int reference_checks(void) {
    int target = 5;
    int other = 0;
    int got = 0;
    Reference<int> bound = make_reference<int>(&target);
    Reference<int> unbound = Reference<int>();
    ck(bound.is_valid() == 1 && unbound.is_valid() == 0, "reference_valid");
    ck(bound.get(&got) == 1 && got == 5, "reference_get");
    ck(bound.set(9) == 1 && target == 9, "reference_set");
    ck(unbound.get(&got) == 0 && unbound.set(1) == 0,
       "reference_unbound_checked");
    ck(bound.pointer() == &target, "reference_pointer");
    bound.rebind(&other);
    bound.set(4);
    ck(other == 4 && target == 9, "reference_rebind");
    return 0;
}

static int function_reference_checks(void) {
    int out = 0;
    FunctionReference<int, int> doubled =
        FunctionReference<int, int>(&double_number);
    FunctionReference<int, int> unset = FunctionReference<int, int>();
    ck(doubled.is_valid() == 1, "function_ref_valid");
    ck(doubled.invoke(21, &out) == 1 && out == 42, "function_ref_invoke");
    ck(doubled.invoke(21, (int *)0) == 0,
       "function_ref_null_out_refused");
    ck(unset.is_valid() == 0, "function_ref_unset");
    ck(unset.invoke(21, &out) == 0 && out == 42,
       "function_ref_unset_does_not_clobber_out");
    ck(unset.invoke_or(21, 99, &out) == 1 && out == 99,
       "function_ref_invoke_or_fallback");
    doubled.rebind(&add_ten);
    ck(doubled.invoke(5, &out) == 1 && out == 15, "function_ref_rebind");
    return 0;
}

static int swap_checks(void) {
    int left = 1;
    int right = 2;
    swap_values<int>(&left, &right);
    ck(left == 2 && right == 1, "swap_values_int");
    swap_values<int>((int *)0, &right);
    ck(right == 1, "swap_values_null_ignored");
    return 0;
}

static int swap_owning_strings(void) {
    long long before = live_blocks();
    int notes_before = error_notes;
    {
        string left = string("one");
        string right = string("two");
        swap_values<string>(&left, &right);
        ck(left.equals("two") && right.equals("one"),
           "swap_values_string_exchanged");
    }
    ck(live_blocks() == before, "swap_values_string_balanced_allocations");
    ck(error_notes == notes_before, "swap_values_string_no_double_free");
    return 0;
}

int main(void) {
    stdlib_set_error_callback(count_error_notes);
    stdlib_telemetry_reset();
    optional_checks();
    optional_record_and_nested();
    result_checks();
    result_owning_error();
    optional_owning_payload();
    pair_checks();
    reference_checks();
    function_reference_checks();
    swap_checks();
    swap_owning_strings();
    stdlib_set_error_callback((stdlib_error_callback)0);
    printf("UTILITY_TYPES %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
