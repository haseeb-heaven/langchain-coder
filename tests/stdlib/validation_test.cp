/* Validation.hp test: strings, ranges, email, paths, config, structured. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/validation.hp"

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", tag); }
}

int main(void) {
    error e = error();
    int flag = 7;
    int number = 0;
    double real = 0.0;
    const char * CPLUS_NULLABLE chosen = (const char * CPLUS_NULLABLE)0;
    static const char *const modes[] = { "fast", "safe" };

    ck(validate_required("name", "haseeb", &e) == STDLIB_OK, "required_ok");
    ck(validate_required("name", "", &e) == STDLIB_FAIL, "required_empty");
    ck(validate_required("name", (const char *)0, &e) == STDLIB_FAIL, "required_null");
    ck(e.failed_now() == 1, "required_error");
    ck(validate_string("name", "hello", 1, 8, &e) == STDLIB_OK, "string_ok");
    ck(validate_string("name", "hello", 6, 8, &e) == STDLIB_FAIL, "string_too_short");
    ck(validate_string("name", "hello", 1, 3, &e) == STDLIB_FAIL, "string_too_long");
    ck(validate_string("name", (const char *)0, 1, 3, &e) == STDLIB_FAIL, "string_null");
    ck(validate_utf8("name", "h\xC3\xA9llo", &e) == STDLIB_OK, "utf8_ok");
    ck(validate_utf8("name", "\xFF", &e) == STDLIB_FAIL, "utf8_bad");
    ck(e.category() == STDLIB_CATEGORY_UTF8, "utf8_category");

    ck(validate_int_range("age", 30, 18, 99, &e) == STDLIB_OK, "int_range_ok");
    ck(validate_int_range("age", 17, 18, 99, &e) == STDLIB_FAIL, "int_range_low");
    ck(validate_int_range("age", 100, 18, 99, &e) == STDLIB_FAIL, "int_range_high");
    ck(validate_int_range("age", 1, 9, 2, &e) == STDLIB_FAIL, "int_range_bad_bounds");
    ck(validate_double_range("ratio", 1.5, 0.0, 2.0, &e) == STDLIB_OK, "double_range_ok");
    ck(validate_double_range("ratio", 2.5, 0.0, 2.0, &e) == STDLIB_FAIL, "double_range_high");
    ck(validate_double_range("ratio", (double)NAN, 0.0, 2.0, &e) == STDLIB_FAIL,
       "double_range_nan");

    ck(validate_email("mail", "user.name+tag@example.com", &e) == STDLIB_OK,
       "email_ok");
    ck(validate_email("mail", "plainaddress", &e) == STDLIB_FAIL, "email_no_at");
    ck(validate_email("mail", "a@b@c.com", &e) == STDLIB_FAIL, "email_two_at");
    ck(validate_email("mail", ".user@example.com", &e) == STDLIB_FAIL,
       "email_leading_dot");
    ck(validate_email("mail", "user..name@example.com", &e) == STDLIB_FAIL,
       "email_double_dot");
    ck(validate_email("mail", "user@-example.com", &e) == STDLIB_FAIL,
       "email_bad_label");
    ck(validate_email("mail", "user@localhost", &e) == STDLIB_FAIL,
       "email_no_tld");
    ck(validate_email("mail", "user name@example.com", &e) == STDLIB_FAIL,
       "email_space");
    ck(validate_email("mail", (const char *)0, &e) == STDLIB_FAIL, "email_null");

    ck(validate_path("file", "/usr/local/bin/tool", &e) == STDLIB_OK, "path_abs");
    ck(validate_path("file", "relative/file.txt", &e) == STDLIB_OK, "path_rel");
    ck(validate_path("file", "", &e) == STDLIB_FAIL, "path_empty");
    ck(validate_path("file", "/", &e) == STDLIB_FAIL, "path_root_only");
    ck(validate_path("file", "a//b", &e) == STDLIB_FAIL, "path_empty_segment");
    ck(validate_path("file", "a/../b", &e) == STDLIB_FAIL, "path_dotdot");
    ck(validate_path("file", "./x", &e) == STDLIB_FAIL, "path_dot");
    ck(validate_path("file", "dir/", &e) == STDLIB_FAIL, "path_trailing_slash");
    ck(validate_path("file", "bad\x01name", &e) == STDLIB_FAIL, "path_control");
    {
        char long_segment[VALIDATION_MAX_SEGMENT_LENGTH + 4u];
        size_t i;
        for (i = 0; i < VALIDATION_MAX_SEGMENT_LENGTH + 2u; i++)
            long_segment[i] = 'x';
        long_segment[VALIDATION_MAX_SEGMENT_LENGTH + 2u] = '\0';
        ck(validate_path("file", long_segment, &e) == STDLIB_FAIL,
           "path_segment_limit");
    }

    flag = 7;
    ck(validate_config_bool("debug", "true", &flag, &e) == STDLIB_OK && flag == 1,
       "config_bool_true");
    ck(validate_config_bool("debug", "OFF", &flag, &e) == STDLIB_OK && flag == 0,
       "config_bool_off");
    flag = 7;
    ck(validate_config_bool("debug", "maybe", &flag, &e) == STDLIB_FAIL,
       "config_bool_bad");
    ck(flag == 7, "config_bool_atomic");

    number = 0;
    ck(validate_config_int("port", " 8080 ", 1, 65535, &number, &e) == STDLIB_OK &&
           number == 8080, "config_int_ok");
    ck(validate_config_int("port", "-0", -5, 5, &number, &e) == STDLIB_OK &&
           number == 0, "config_int_negative_zero");
    ck(validate_config_int("port", "-2147483648", INT_MIN, INT_MAX, &number, &e) ==
           STDLIB_OK && number == INT_MIN, "config_int_min");
    ck(validate_config_int("port", "2147483648", 0, INT_MAX, &number, &e) ==
           STDLIB_FAIL, "config_int_overflow");
    number = 123;
    ck(validate_config_int("port", "12x", 0, 100, &number, &e) == STDLIB_FAIL,
       "config_int_junk");
    ck(number == 123, "config_int_atomic");
    ck(validate_config_int("port", "99999", 1, 65535, &number, &e) == STDLIB_FAIL,
       "config_int_range");

    real = 0.0;
    ck(validate_config_double("ratio", " 2.5 ", 0.0, 10.0, &real, &e) == STDLIB_OK &&
           real == 2.5, "config_double_ok");
    ck(validate_config_double("ratio", "nan", 0.0, 10.0, &real, &e) == STDLIB_FAIL,
       "config_double_nan");
    ck(validate_config_double("ratio", "1e999", 0.0, 10.0, &real, &e) == STDLIB_FAIL,
       "config_double_inf");
    ck(validate_config_double("ratio", "abc", 0.0, 10.0, &real, &e) == STDLIB_FAIL,
       "config_double_text");
    ck(validate_config_double("ratio", "11.0", 0.0, 10.0, &real, &e) == STDLIB_FAIL,
       "config_double_range");

    chosen = (const char * CPLUS_NULLABLE)0;
    ck(validate_config_choice("mode", "safe", modes, 2, &chosen, &e) == STDLIB_OK &&
           chosen != NULL && strcmp(chosen, "safe") == 0, "config_choice_ok");
    chosen = (const char * CPLUS_NULLABLE)0;
    ck(validate_config_choice("mode", "fastest", modes, 2, &chosen, &e) ==
           STDLIB_FAIL && chosen == (const char * CPLUS_NULLABLE)0, "config_choice_bad");

    {
        validator record = validator(&e);
        int count = 0;
        ck(record.valid() == 1, "validator_empty_valid");
        ck(record.required("name", "cplus") == STDLIB_OK, "validator_required");
        ck(record.string_range("name", "cplus", 1, 20) == STDLIB_OK,
           "validator_string_range");
        ck(record.integer_range("count", "3", 0, 10, &count) == STDLIB_OK &&
               count == 3, "validator_integer_range");
        ck(record.number_range("ratio", "0.5", 0.0, 1.0, &real) == STDLIB_OK,
           "validator_number_range");
        ck(record.email("mail", "dev@example.com") == STDLIB_OK, "validator_email");
        ck(record.path("file", "docs/readme.md") == STDLIB_OK, "validator_path");
        ck(record.choice("mode", "fast", modes, 2, &chosen) == STDLIB_OK,
           "validator_choice");
        ck(record.valid() == 1, "validator_ok");

        validator broken = validator(&e);
        ck(broken.required("name", "ok") == STDLIB_OK, "validator_broken_first_ok");
        ck(broken.email("mail", "not-an-email") == STDLIB_FAIL,
           "validator_broken_fails");
        ck(broken.valid() == 0, "validator_broken_invalid");
        ck(broken.first_field_name() != NULL &&
               strcmp(broken.first_field_name(), "mail") == 0,
           "validator_first_field");
        ck(broken.required("later", "") == STDLIB_FAIL, "validator_sticky_fail");
        ck(broken.first_field_name() != NULL &&
               strcmp(broken.first_field_name(), "mail") == 0,
           "validator_first_field_sticky");
    }

    printf("VALIDATION_API %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
