/* Generic Variant<T1, T2> (stdlib/advanced_variant.hp).
 *
 * advanced_variant.hp also carries the concrete result_double /
 * optional_double / variant_string_int wrappers, which collide with
 * optional.hp in one translation unit, so this test is its own TU. */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/string.hp"
#include "stdlib/error.hp"
#include "stdlib/advanced_variant.hp"

static int checks = 0;
static int failures = 0;

static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) {
        failures++;
        printf("FAIL %s\n", tag);
    }
}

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

static int scalar_variant(void) {
    Variant<int, double> empty = Variant<int, double>();
    Variant<int, double> as_int = variant_first<int, double>(3);
    Variant<int, double> as_double = variant_second<int, double>(2.5);
    int integer = 0;
    double real = 0.0;

    ck(empty.is_empty() == 1 && empty.is_valid() == 0 && empty.kind() == 0,
       "variant_empty");
    ck(as_int.is_valid() == 1 && as_int.has_first() == 1 &&
           as_int.has_second() == 0 && as_int.kind() == 1,
       "variant_first_state");
    ck(as_double.is_valid() == 1 && as_double.has_second() == 1 &&
           as_double.kind() == 2,
       "variant_second_state");
    ck(as_int.get_first(&integer) == 1 && integer == 3, "variant_get_first");
    ck(as_int.get_second(&real) == 0, "variant_inactive_second_refused");
    ck(as_double.get_first(&integer) == 0, "variant_inactive_first_refused");
    ck(as_double.get_second(&real) == 1 && real == 2.5,
       "variant_get_second");
    ck(as_int.get_first((int *)0) == 0, "variant_null_out_refused");
    ck(empty.first_pointer() == (int *)0 &&
           empty.second_pointer() == (double *)0,
       "variant_empty_pointers_null");
    ck(as_int.first_pointer() != (int *)0 && *as_int.first_pointer() == 3,
       "variant_first_pointer");
    ck(as_int.second_pointer() == (double *)0,
       "variant_second_pointer_inactive");

    Variant<int, double> switched = Variant<int, double>();
    ck(switched.set_second(7.5) == 1 && switched.has_second() == 1,
       "variant_set_second");
    ck(switched.set_first(4) == 1 && switched.has_first() == 1 &&
           switched.has_second() == 0,
       "variant_set_first_switches");
    switched.reset();
    ck(switched.is_empty() == 1 && switched.is_valid() == 0,
       "variant_reset");
    return 0;
}

static int owning_variant(void) {
    long long before = live_blocks();
    int notes_before = error_notes;
    {
        Variant<string, int> text = Variant<string, int>();
        text.set_first(string("alpha"));
        ck(text.has_first() == 1, "variant_string_first");
        string *borrowed = text.first_pointer();
        ck(borrowed != (string *)0 && borrowed->equals("alpha"),
           "variant_string_value");
        int number = 0;
        ck(text.get_second(&number) == 0, "variant_string_second_refused");
        text.set_second(12);
        ck(text.has_second() == 1 && text.get_second(&number) == 1 &&
               number == 12,
           "variant_string_switch_to_int");
    }
    ck(live_blocks() == before, "variant_string_balanced_allocations");
    ck(error_notes == notes_before, "variant_string_no_double_free");
    return 0;
}

static int nested_variant(void) {
    Variant<int, double> inner = variant_first<int, double>(9);
    Variant<Variant<int, double>, int> outer =
        Variant<Variant<int, double>, int>();
    outer.set_first(inner);
    ck(outer.has_first() == 1, "variant_nested_outer");
    Variant<int, double> *held = outer.first_pointer();
    ck(held != (Variant<int, double> *)0 && held->has_first() == 1 &&
           *held->first_pointer() == 9,
       "variant_nested_inner");
    return 0;
}

int main(void) {
    stdlib_set_error_callback(count_error_notes);
    stdlib_telemetry_reset();
    scalar_variant();
    owning_variant();
    nested_variant();
    stdlib_set_error_callback((stdlib_error_callback)0);
    printf("VARIANT_TYPES %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
