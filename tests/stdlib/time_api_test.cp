/* Duration, DateTime and Stopwatch (stdlib/time.hp).
 *
 * Every public entry of stdlib/time.hp is called here, so the native coverage
 * tool sees a real call site.  Exits non-zero if any documented behaviour is
 * violated; stdout prints the summary line only.
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/string.hp"
#include "stdlib/time.hp"

static int checks = 0;
static int failures = 0;

static void check(int condition, const char *label) {
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL %s\n", label);
    }
}

static void test_duration(void) {
    Duration d_ns = Duration_nanoseconds(1234ULL);
    check(d_ns.to_nanoseconds() == 1234ULL, "duration ns exact");
    check(d_ns.to_milliseconds() == 0ULL, "duration ns truncates to ms");
    check(d_ns.to_seconds() > 0.0000012 && d_ns.to_seconds() < 0.0000013,
          "duration ns to seconds");
    check(d_ns.is_valid() == 1, "duration ns valid");

    Duration d_ms = Duration_milliseconds(1500ULL);
    check(d_ms.to_nanoseconds() == 1500000000ULL, "duration ms to ns");
    check(d_ms.to_milliseconds() == 1500ULL, "duration ms roundtrip");
    check(d_ms.to_seconds() > 1.49 && d_ms.to_seconds() < 1.51,
          "duration ms to seconds");

    Duration d_s = Duration_seconds(2ULL);
    check(d_s.to_nanoseconds() == 2000000000ULL, "duration sec to ns");
    check(d_s.to_milliseconds() == 2000ULL, "duration sec to ms");
    check(d_s.to_seconds() == 2.0, "duration sec to seconds");

    Duration direct = Duration(7ULL, 1);
    check(direct.to_nanoseconds() == 7ULL, "duration constructor");

    Duration one_second = Duration_seconds(1ULL);
    Duration thousand_ms = Duration_milliseconds(1000ULL);
    Duration half_second = Duration_milliseconds(500ULL);
    check(one_second.equals(thousand_ms) == 1, "duration equals");
    check(half_second.less_than(one_second) == 1, "duration less_than");
    check(one_second.less_than(half_second) == 0, "duration not less_than");

    Duration sum = one_second.add(d_s);
    check(sum.to_nanoseconds() == 3000000000ULL && sum.is_valid() == 1,
          "duration add exact");
    Duration difference = d_s.subtract(one_second);
    check(difference.to_nanoseconds() == 1000000000ULL &&
              difference.is_valid() == 1,
          "duration subtract exact");
    Duration underflow = one_second.subtract(d_s);
    check(underflow.to_nanoseconds() == 0ULL && underflow.is_valid() == 0,
          "duration subtract saturates at zero");
    Duration scaled = one_second.multiply(3ULL);
    check(scaled.to_nanoseconds() == 3000000000ULL && scaled.is_valid() == 1,
          "duration multiply exact");
    Duration zero_scaled = one_second.multiply(0ULL);
    check(zero_scaled.to_nanoseconds() == 0ULL, "duration multiply zero");

    Duration max_seconds = Duration_seconds(18446744073ULL);
    check(max_seconds.is_valid() == 1 &&
              max_seconds.to_nanoseconds() == 18446744073000000000ULL,
          "duration max whole seconds valid");
    Duration over_seconds = Duration_seconds(18446744074ULL);
    check(over_seconds.is_valid() == 0 &&
              over_seconds.to_nanoseconds() == DURATION_MAX_NANOSECONDS,
          "duration seconds overflow saturates");
    Duration max_ms = Duration_milliseconds(18446744073709ULL);
    check(max_ms.is_valid() == 1, "duration max milliseconds valid");
    Duration over_ms = Duration_milliseconds(18446744073710ULL);
    check(over_ms.is_valid() == 0 &&
              over_ms.to_nanoseconds() == DURATION_MAX_NANOSECONDS,
          "duration milliseconds overflow saturates");
    Duration near_max = Duration_nanoseconds(DURATION_MAX_NANOSECONDS - 5ULL);
    Duration overflow_add = near_max.add(Duration_nanoseconds(10ULL));
    check(overflow_add.is_valid() == 0 &&
              overflow_add.to_nanoseconds() == DURATION_MAX_NANOSECONDS,
          "duration add overflow saturates");
    Duration overflow_mul = max_seconds.multiply(2ULL);
    check(overflow_mul.is_valid() == 0 &&
              overflow_mul.to_nanoseconds() == DURATION_MAX_NANOSECONDS,
          "duration multiply overflow saturates");
}

static void test_datetime(void) {
    Error err = Error();
    DateTime epoch = DateTime_from_unix_seconds(0);
    check(epoch.is_valid() == 1, "datetime epoch valid");
    check(epoch.to_unix_seconds() == 0, "datetime epoch seconds");
    check(epoch.utc_offset_seconds() == 0, "datetime epoch offset");
    check(epoch.year() == 1970 && epoch.month() == 1 && epoch.day() == 1,
          "datetime epoch date");
    check(epoch.hour() == 0 && epoch.minute() == 0 && epoch.second() == 0,
          "datetime epoch time");

    string stamp = epoch.format("%Y-%m-%d %H:%M:%S", &err);
    check(err.ok() == 1 && stamp.equals("1970-01-01 00:00:00") == 1,
          "datetime format epoch");

    DateTime manual = DateTime(0, 0, 1);
    check(manual.year() == 1970 && manual.month() == 1, "datetime ctor");

    DateTime before_epoch = DateTime_from_unix_seconds(-1);
    check(before_epoch.is_valid() == 1 && before_epoch.year() == 1969 &&
              before_epoch.month() == 12 && before_epoch.day() == 31 &&
              before_epoch.hour() == 23 && before_epoch.minute() == 59 &&
              before_epoch.second() == 59,
          "datetime negative epoch");

    DateTime leap_2000 = DateTime_from_unix_seconds(951782400);
    check(leap_2000.year() == 2000 && leap_2000.month() == 2 &&
              leap_2000.day() == 29,
          "datetime leap day 2000");
    DateTime leap_2024 = DateTime_from_unix_seconds(1709210096);
    check(leap_2024.year() == 2024 && leap_2024.month() == 2 &&
              leap_2024.day() == 29 && leap_2024.hour() == 12 &&
              leap_2024.minute() == 34 && leap_2024.second() == 56,
          "datetime leap day 2024");

    DateTime fixed = DateTime_from_unix_seconds(1700000000);
    check(fixed.year() == 2023 && fixed.month() == 11 && fixed.day() == 14 &&
              fixed.hour() == 22 && fixed.minute() == 13 &&
              fixed.second() == 20,
          "datetime fixed instant");

    DateTime zoned = DateTime_from_unix_seconds_in_zone(0, 3600);
    check(zoned.is_valid() == 1 && zoned.hour() == 1 &&
              zoned.utc_offset_seconds() == 3600 &&
              zoned.to_unix_seconds() == 0,
          "datetime explicit positive offset");
    string zoned_hour = zoned.format("%H", &err);
    check(err.ok() == 1 && zoned_hour.equals("01") == 1,
          "datetime format applies offset");
    DateTime zoned_utc = zoned.to_utc();
    check(zoned_utc.hour() == 0 && zoned_utc.utc_offset_seconds() == 0,
          "datetime to_utc");
    DateTime west = DateTime_from_unix_seconds_in_zone(0, -18000);
    check(west.year() == 1969 && west.month() == 12 && west.day() == 31 &&
              west.hour() == 19,
          "datetime explicit negative offset");

    DateTime local_view = fixed.to_local();
    check(local_view.to_unix_seconds() == 1700000000, "datetime to_local instant");
    DateTime back_to_utc = local_view.to_utc();
    check(back_to_utc.year() == 2023 && back_to_utc.month() == 11 &&
              back_to_utc.day() == 14 && back_to_utc.hour() == 22 &&
              back_to_utc.minute() == 13 && back_to_utc.second() == 20,
          "datetime local to utc roundtrip");

    DateTime bad_zone = DateTime_from_unix_seconds_in_zone(0, 100000);
    check(bad_zone.is_valid() == 0 && bad_zone.year() == 0,
          "datetime invalid offset rejected");
    string bad_stamp = bad_zone.format("%Y", &err);
    check(bad_stamp.len() == 0 && err.failed_now() == 1 &&
              err.category() == STDLIB_CATEGORY_RANGE,
          "datetime invalid format reports range");

    string null_pattern = epoch.format(NULL, &err);
    check(null_pattern.len() == 0 && err.failed_now() == 1 &&
              err.category() == STDLIB_CATEGORY_INVALID,
          "datetime null pattern reports invalid");
    string empty_pattern = epoch.format("", &err);
    check(empty_pattern.len() == 0 && err.failed_now() == 1 &&
              err.category() == STDLIB_CATEGORY_BOUNDS,
          "datetime empty pattern reports bounds");

    DateTime utc_now = DateTime_utc_now();
    check(utc_now.is_valid() == 1 && utc_now.utc_offset_seconds() == 0 &&
              utc_now.year() >= 2024,
          "datetime utc_now wall clock");
    DateTime local_now = DateTime_now();
    check(local_now.is_valid() == 1 && local_now.year() >= 2024 &&
              local_now.utc_offset_seconds() >= -86400 &&
              local_now.utc_offset_seconds() <= 86400,
          "datetime now local wall clock");
}

static void test_stopwatch(void) {
    Stopwatch watch = Stopwatch();
    check(watch.is_running() == 0, "stopwatch initial state");
    Duration idle = watch.elapsed();
    check(idle.to_nanoseconds() == 0ULL && idle.is_valid() == 1,
          "stopwatch initial elapsed");

    watch.start();
    check(watch.is_running() == 1, "stopwatch running after start");
    Duration first = watch.elapsed();
    time_sleep_ms(5u);
    Duration second = watch.elapsed();
    check(second.to_nanoseconds() >= first.to_nanoseconds(),
          "stopwatch elapsed monotonic");

    watch.stop();
    check(watch.is_running() == 0, "stopwatch stopped");
    Duration stopped = watch.elapsed();
    unsigned long long stopped_ns = stopped.to_nanoseconds();
    time_sleep_ms(5u);
    Duration stopped_again = watch.elapsed();
    check(stopped_again.to_nanoseconds() == stopped_ns,
          "stopwatch elapsed frozen after stop");

    watch.start();
    time_sleep_ms(5u);
    watch.stop();
    Duration resumed = watch.elapsed();
    check(resumed.to_nanoseconds() > stopped_ns,
          "stopwatch accumulates across start stop");

    watch.reset();
    check(watch.is_running() == 0, "stopwatch reset stops");
    Duration cleared = watch.elapsed();
    check(cleared.to_nanoseconds() == 0ULL, "stopwatch reset clears elapsed");
}

int main(void) {
    test_duration();
    test_datetime();
    test_stopwatch();
    println("time-api", checks - failures, "of", checks, "checks passed");
    if (failures != 0)
        return 1;
    return 0;
}
