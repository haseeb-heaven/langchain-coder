/* Regex.hp test: POSIX ERE compile, matches, find, replace and limits. */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/regex.hp"
#include "stdlib/string.hp"

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", tag); }
}

int main(void) {
    error e = error();
    Regex bad = Regex("(", &e);
    ck(bad.valid() == 0, "invalid_pattern");
    ck(e.failed_now() == 1, "invalid_pattern_error");
    ck(e.category() == STDLIB_CATEGORY_INVALID, "invalid_pattern_category");
    bad.matches("x");
    {
        string out = string("sentinel");
        ck(bad.replace("x", "y", &out, &e) == STDLIB_FAIL, "invalid_replace_fails");
        ck(out.equals("sentinel"), "invalid_replace_atomic");
        out.drop();
    }
    bad.drop();

    Regex re = Regex("([a-z]+)-([0-9]+)", &e);
    ck(re.valid() == 1, "compile");
    ck(re.matches("xx abc-123 yy") == 1, "matches_unanchored");
    ck(re.matches("nope") == 0, "matches_absent");

    {
        size_t begin = 0;
        size_t end = 0;
        ck(re.find("xx abc-123 yy", 0, &begin, &end, &e) == 1, "find_ok");
        ck(begin == 3 && end == 10, "find_range");
        ck(re.find("xx abc-123 yy", 3, &begin, &end, &e) == 1, "find_offset_ok");
        ck(begin == 3 && end == 10, "find_offset_range");
        ck(re.find("xx abc-123 yy", 4, &begin, &end, &e) == 1, "find_offset_skip");
        ck(begin == 4 && end == 10, "find_offset_skip_range");
        ck(re.find("abc-123", 20, &begin, &end, &e) == -1, "find_start_past_end");
        ck(e.failed_now() == 1, "find_start_past_end_error");
        ck(re.find((const char *)0, 0, &begin, &end, &e) == -1, "find_null_input");
    }

    {
        string out = string("");
        ck(re.replace("a-1 b-22 c-333", "#$2/$1#", &out, &e) == STDLIB_OK, "replace_groups");
        ck(out.equals("#1/a# #22/b# #333/c#"), "replace_groups_value");
        out.drop();
    }

    {
        Regex zero = Regex("x*", &e);
        string out = string("");
        ck(zero.replace("ab", "-", &out, &e) == STDLIB_OK, "replace_zero_length");
        ck(out.equals("-a-b-"), "replace_zero_length_value");
        out.drop();
        zero.drop();
    }

    {
        Regex end_anchor = Regex("$", &e);
        string out = string("");
        ck(end_anchor.replace("ab", "-", &out, &e) == STDLIB_OK,
           "replace_dollar_anchor");
        ck(out.equals("ab-"), "replace_dollar_anchor_value");
        out.drop();
        end_anchor.drop();
    }

    {
        Regex alternation = Regex("a|$", &e);
        string out = string("");
        ck(alternation.replace("ab", "-", &out, &e) == STDLIB_OK,
           "replace_alternation_anchor");
        ck(out.equals("-b-"), "replace_alternation_anchor_value");
        out.drop();
        alternation.drop();
    }

    {
        Regex dollar = Regex("a", &e);
        string out = string("");
        ck(dollar.replace("a", "$$", &out, &e) == STDLIB_OK, "replace_literal_dollar");
        ck(out.equals("$"), "replace_literal_dollar_value");
        out.drop();
        dollar.drop();
    }

    {
        Regex alt = Regex("(a)|(b)", &e);
        string out = string("");
        ck(alt.replace("b", "[$1]", &out, &e) == STDLIB_OK, "replace_unmatched_group");
        ck(out.equals("[]"), "replace_unmatched_group_value");
        out.drop();
        alt.drop();
    }

    {
        char big[REGEX_MAX_PATTERN_LENGTH + 8u];
        size_t i;
        for (i = 0; i < REGEX_MAX_PATTERN_LENGTH + 4u; i++)
            big[i] = 'a';
        big[REGEX_MAX_PATTERN_LENGTH + 4u] = '\0';
        Regex too_long = Regex(big, &e);
        ck(too_long.valid() == 0, "pattern_limit");
        ck(e.category() == STDLIB_CATEGORY_RANGE, "pattern_limit_category");
        too_long.drop();
    }

    {
        char *big_input = (char *)malloc(REGEX_MAX_INPUT_LENGTH + 4u);
        Regex any = Regex("a", &e);
        if (big_input != NULL) {
            memset(big_input, 'b', REGEX_MAX_INPUT_LENGTH + 2u);
            big_input[REGEX_MAX_INPUT_LENGTH + 2u] = '\0';
            ck(any.matches(big_input) == 0, "input_limit_matches");
            {
                string out = string("keep");
                ck(any.replace(big_input, "z", &out, &e) == STDLIB_FAIL,
                   "input_limit_replace");
                ck(out.equals("keep"), "input_limit_replace_atomic");
                out.drop();
            }
            free(big_input);
        }
        any.drop();
    }

    re.drop();
    ck(re.valid() == 0, "dropped_invalid");
    printf("REGEX_API %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
