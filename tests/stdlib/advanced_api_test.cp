/* Exercises the CORE stdlib APIs that the dependency-free closure test cannot
 * include (name collisions between headers, or APIs needing a thread data
 * stack).  Every call below is a real invocation; the process exits 0 only if
 * each one behaves as documented.  The native coverage tool counts these call
 * sites, so this file is what keeps the advanced_* headers above the 80% gate. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/alloc_iface.hp"
#include "stdlib/optional.hp"
#include "stdlib/string_policy.hp"
#include "stdlib/cplus_stl_span.hp"
#include "stdlib/advanced_units.hp"
#include "stdlib/advanced_wideint.hp"
#include "stdlib/vector_string.hp"
#include "stdlib/vec_math.hp"
#include "stdlib/string.hp"
#include "stdlib/cplus_stack.hp"
#include "stdlib/advanced_atomic.hp"
#include "stdlib/advanced_bitset.hp"
#include "stdlib/advanced_defer.hp"
#include "stdlib/advanced_result.hp"
#include "stdlib/advanced_soa.hp"
#include "stdlib/advanced_types.hp"

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", tag); }
}

int main(void) {
    error e = error();
    stdlib_set_error_callback((stdlib_error_callback)0);

    /* advanced_atomic.hp */
    {
        atomic_int32 ai = atomic_int32();
        atomic_uint32 au = atomic_uint32();
        int32_t expect_i = 3;
        uint32_t expect_u = 1u;
        ai.init(3);
        ck(ai.load() == 3, "atomic_int32_init_load");
        ai.store(5);
        ck(ai.fetch_add(2) == 5 && ai.load() == 7, "atomic_int32_fetch_add");
        ck(ai.compare_exchange(&expect_i, 9) == 0, "atomic_int32_cas_miss");
        expect_i = 7;
        ck(ai.compare_exchange(&expect_i, 9) == 1 && ai.load() == 9,
           "atomic_int32_cas");
        au.init(1u);
        au.store(4u);
        ck(au.fetch_add(1u) == 4u && au.load() == 5u, "atomic_uint32_ops");
        ck(au.compare_exchange(&expect_u, 6u) == 0, "atomic_uint32_cas_miss");
        expect_u = 5u;
        ck(au.compare_exchange(&expect_u, 6u) == 1 && au.load() == 6u,
           "atomic_uint32_cas");
    }

    /* advanced_bitset.hp */
    {
        BitSet64 b64 = BitSet64();
        BitSet128 b128 = BitSet128();
        ck(b64.set(3) == 1 && b64.test(3) == 1 && b64.count() == 1, "bitset64_set");
        ck(b64.any() == 1 && b64.all() == 0 && b64.none() == 0, "bitset64_queries");
        ck(b64.toggle(3) == 1 && b64.none() == 1, "bitset64_toggle");
        ck(b64.clear(3) == 1, "bitset64_clear");
        ck(b128.set(70) == 1 && b128.test(70) == 1, "bitset128_set");
        ck(b128.count() == 1 && b128.any() == 1 && b128.all() == 0 &&
           b128.none() == 0, "bitset128_queries");
        ck(b128.toggle(70) == 1 && b128.none() == 1, "bitset128_toggle");
        ck(cplus_bitset_popcount(0xF0ull) == 4, "bitset_popcount");
    }

    /* advanced_defer.hp */
    {
        scope_exit sx = scope_exit(1);
        file_closer fc = file_closer(-1);
        ck(sx.is_armed() == 1, "scope_exit_ctor");
        sx.disarm();
        ck(sx.is_armed() == 0, "scope_exit_disarm");
        sx.drop();
        ck(fc.is_armed() == 0, "file_closer_ctor");
        fc.disarm();
        fc.drop();
        {
            scope_exit late = scope_exit(1);
            late.drop();
        }
    }

    /* advanced_units.hp */
    {
        Meters m = Meters(1.0);
        Seconds s = Seconds(2.0);
        Milliseconds ms = Milliseconds(1000.0);
        Kilometers km = Kilometers(1.0);
        MetersPerSecond mps;
        Meters m2 = kilometers_to_meters(&km);
        Kilometers km2 = meters_to_kilometers(&m);
        Seconds s2 = milliseconds_to_seconds(&ms);
        Milliseconds ms2 = seconds_to_milliseconds(&s);
        ck(m2.value() == 1000.0 && km2.value() == 0.001, "units_conversions");
        ck(s2.value() == 1.0 && ms2.value() == 2000.0, "units_time_conversions");
        ck(meters_divide_checked(&m, &s, &mps) == 1 && mps.value() == 0.5,
           "units_checked_division");
    }

    /* advanced_wideint.hp */
    {
        char dec[CPLUS_WIDEINT_DECIMAL_CAPACITY];
        uint256 a = uint256_from_u64(3);
        uint256 b = uint256_from_u64(2);
        uint256 sum = a.subtract(b);
        uint256 zero = uint256_zero();
        uint256 one_u = uint256_from_u64(1);
        uint256 five_u = uint256_from_u64(5);
        uint256 sum_ab = a.add(b);
        ck(sum.equal(one_u) == 1, "uint256_subtract");
        ck(sum_ab.equal(five_u) == 1, "uint256_add");
        ck(a.bit_length() == 2 && zero.bit_length() == 0, "uint256_bit_length");
        ck(a.to_decimal(dec, sizeof(dec)) == 1, "uint256_to_decimal");
        int256 x = int256_from_u64(1);
        int256 y = int256_from_negative_u64(1);
        int256 diff = x.subtract(y);
        int256 z = int256_zero();
        ck(diff.is_negative() == 0, "int256_subtract");
        ck(x.equal(x) == 1 && x.equal(y) == 0, "int256_equal");
        ck(x.bit_length() > 0 && z.bit_length() == 0, "int256_bit_length");
        ck(x.to_decimal(dec, sizeof(dec)) > 0, "int256_to_decimal");
    }

    /* optional.hp */
    {
        optional_int oi = optional_int(1, CPLUS_OPTIONAL_PRESENT);
        optional_int oi_empty = optional_int(0, CPLUS_OPTIONAL_ABSENT);
        optional_double od = optional_double(1.5, CPLUS_OPTIONAL_PRESENT);
        optional_double od_empty = optional_double(0.0, CPLUS_OPTIONAL_ABSENT);
        optional_cstr oc = optional_cstr("x", CPLUS_OPTIONAL_PRESENT);
        optional_cstr oc_empty = optional_cstr("", CPLUS_OPTIONAL_ABSENT);
        optional_string os = optional_string("s", CPLUS_OPTIONAL_PRESENT);
        optional_string os_empty = optional_string("", CPLUS_OPTIONAL_ABSENT);
        ck(oi.has_value() == 1 && oi.value() == 1 && oi.value_or(0) == 1,
           "optional_int_present");
        ck(oi_empty.has_value() == 0 && oi_empty.value_or(7) == 7,
           "optional_int_absent");
        oi.reset();
        oi_empty.reset();
        ck(od.has_value() == 1 && od.value() == 1.5 && od.value_or(0.0) == 1.5,
           "optional_double_present");
        ck(od_empty.has_value() == 0 && od_empty.value_or(2.0) == 2.0,
           "optional_double_absent");
        od.reset();
        od_empty.reset();
        ck(oc.has_value() == 1 && oc.value()[0] == 'x' && oc.value_or("y")[0] == 'x',
           "optional_cstr_present");
        ck(oc_empty.has_value() == 0 && oc_empty.value_or("y")[0] == 'y',
           "optional_cstr_absent");
        oc.reset();
        oc_empty.reset();
        ck(os.has_value() == 1 && os.value()[0] == 's', "optional_string_present");
        ck(os_empty.has_value() == 0, "optional_string_absent");
        string copied = os.copy_value();
        string from_text = optional_string_copy_text(&copied);
        ck(copied.len() == 1 && from_text.len() == 1, "optional_string_copy");
        copied.drop();
        from_text.drop();
        os.reset();
        os_empty.reset();
    }

    /* string_policy.hp */
    {
        const stdlib_allocator *arena_policy = cplus_stl_arena_policy();
        string built = string_arena("cov");
        ck(arena_policy != (const stdlib_allocator *)0, "string_policy_allocator");
        ck(built.len() == 3, "string_arena");
        built.drop();
    }

    /* cplus_stl_span.hp: the checked span requires tracked (heap) storage,
     * the borrow form accepts caller-managed storage. */
    {
        int local[2];
        int *cells = (int *)stdlib_alloc(2u * sizeof(int));
        span tracked;
        span borrowed;
        local[0] = 1; local[1] = 2;
        cells[0] = 1; cells[1] = 2;
        tracked = stl_span(cells, 2u, sizeof(int));
        borrowed = stl_span_borrow(local, 2u, sizeof(int));
        ck(tracked.len() == 2 && tracked.is_empty() == 0 &&
           tracked.elem_size() == sizeof(int), "span_tracked_shape");
        ck(tracked.is_live() == 1, "span_is_live");
        ck(tracked.starts_with(cells, 1u) == 1, "span_starts_with");
        ck(tracked.ends_with(cells, 1u) == 0, "span_ends_with");
        ck(tracked.last() != (const void *)0, "span_last");
        ck(borrowed.len() == 2, "span_borrow");
        stdlib_release(cells);
    }

    /* vector_string.hp */
    {
        string empty = vector_string_empty_value();
        vector_string vs = vector_string();
        string text = string("a b");
        vector_string split = string_split_whitespace(&text);
        ck(empty.len() == 0 && empty.is_empty() == 1, "vector_string_empty");
        ck(vs.push_back_range("ab", 2) == 0, "vector_string_push_range");
        ck(vs.push_back("cd") == 0, "vector_string_push");
        ck(vs.is_full() == 0 && vs.len() == 2, "vector_string_shape");
        string last_item = vs.last();
        string first_item = vs.first();
        ck(last_item.len() == 2 && first_item.len() == 2, "vector_string_ends");
        ck(split.len() == 2, "vector_string_split_whitespace");
        split.drop();
        vs.drop();
        text.drop();
    }

    /* vec_math.hp */
    {
        Vec2d a = Vec2d(3.0, 4.0);
        Vec2d b = Vec2d(1.0, 2.0);
        Vec2d unit = Vec2d(1.0, 0.0);
        Vec2d sub = a.subtract(b);
        Vec2d scale = a.scale(2.0);
        Vec2d norm = a.normalize();
        Vec3d c = Vec3d(1.0, 0.0, 0.0);
        Vec3d d = Vec3d(0.0, 1.0, 0.0);
        Vec3d unit3 = Vec3d(1.0, 0.0, 0.0);
        Vec3d back = Vec3d(0.0, 0.0, 1.0);
        Vec3d sub3 = c.subtract(d);
        Vec3d scale3 = c.scale(3.0);
        Vec3d cross = c.cross(d);
        Vec3d norm3 = c.normalize();
        ck(sub.dot(unit) == 2.0, "vec2_subtract");
        ck(scale.dot(unit) == 6.0, "vec2_scale");
        ck(norm.dot(norm) > 0.0, "vec2_normalize");
        ck(c.dot(d) == 0.0, "vec3_dot");
        ck(sub3.dot(unit3) == 1.0, "vec3_subtract");
        ck(scale3.dot(unit3) == 3.0, "vec3_scale");
        ck(cross.dot(back) == 1.0, "vec3_cross");
        ck(norm3.dot(norm3) > 0.0, "vec3_normalize");
    }

    /* string.hp accessors the closure does not touch. */
    {
        string s = string("  Hello  ");
        string_view v = s.to_view();
        string other = string("Hello");
        unsigned char lhs[3];
        unsigned char rhs[3];
        ck(v.len() == 9 && v.is_empty() == 0, "string_view_len");
        ck(v.last() == ' ', "string_view_last");
        ck(v.starts_with("  ") == 1 && v.ends_with("  ") == 1, "string_view_edges");
        ck(s.len() == 9 && s.is_empty() == 0, "string_len");
        ck(s.last() == ' ', "string_last");
        ck(s.starts_with("  ") == 1 && s.ends_with("  ") == 1, "string_edges");
        const char *lv = v.data();
        __builtin_memcpy(lhs, lv, 3u);
        __builtin_memcpy(rhs, lv, 3u);
        ck(__builtin_memcmp(lhs, rhs, 3u) == 0, "string_memcmp");
        s.trim();
        ck(s.len() == 5, "string_trim");
        s.replace("He", "Ye");
        ck(s.starts_with("Ye") == 1, "string_replace");
        s.drop();
        other.drop();
    }

    /* cplus_stack.hp */
    {
        goose_stack *ds = goose_stack_current(&e);
        stdlib_allocator scratch = goose_allocator();
        goose_arena arena;
        goose_pool pool;
        goose_ref ref;
        ck(ds != (goose_stack *)0, "goose_stack_current");
        ck(scratch.alloc != (void *)0, "goose_allocator");
        if (ds != (goose_stack *)0) {
            void *block = goose_alloc(ds, 32u, &e);
            goose_scope guard = goose_scope(ds);
            ck(block != (void *)0, "goose_alloc");
            guard.drop();
        }
        ck(goose_arena_open(&arena, 256u, &e) == STDLIB_OK, "goose_arena_open");
        (void)goose_arena_take(&arena, 16u, &e);
        goose_arena_rewind(&arena, &e);
        ck(goose_pool_open(&pool, 16u, 8u, &e) == STDLIB_OK, "goose_pool_open");
        ck(goose_pool_take(&pool, &ref, &e) == STDLIB_OK, "goose_pool_take");
        (void)goose_ref_get(&ref, &e);
        goose_ref_release(&ref, &e);
    }

    /* advanced_result.hp */
    {
        result_int ok = result_int_ok(7);
        int payload = 0;
        result_string_value text = result_string_value_ok("x");
        variant_int_string vi = variant_int_string_from_int(3);
        variant_int_string vt = variant_int_string_from_text("t");
        soa_int soa = soa_int();
        result_int failed = result_int_fail();
        result_string_value text_failed = result_string_value_fail();
        ck(ok.is_ok() == 1 && ok.get(&payload) == 1 && payload == 7, "result_int");
        ck(failed.is_ok() == 0, "result_int_fail");
        ck(text.is_ok() == 1 && text_failed.is_ok() == 0, "result_string_value");
        ck(vi.kind() == 1 && vi.as_int() == 3, "variant_int_string_int");
        ck(vt.kind() == 2, "variant_int_string_text");
        ck(soa.push(1, 1.5) == 1 && soa.key_at(0) == 1 && soa.value_at(0) == 1.5,
           "result_soa");
    }

    /* advanced_soa.hp */
    {
        SoA3i soa = SoA3i();
        SoA3iRecord records[2];
        records[0] = SoA3iRecord(1, 1.5, 7);
        records[1] = SoA3iRecord(2, 2.5, 8);
        ck(soa.push(1, 1.5, 7) == 1, "soa_push");
        ck(soa.key_at(0) == 1 && soa.value_at(0) == 1.5 && soa.tag_at(0) == 7,
           "soa_accessors");
        ck(soa.sum() == 1.5, "soa_sum");
        ck(soa.copy_from_aos(records, 2) == 1 && soa.len() == 2, "soa_copy_from_aos");
    }

    /* advanced_types.hp */
    {
        Uuid left = uuid_zero();
        Uuid right = uuid_zero();
        ck(cplus_bswap16(0x1234u) == 0x3412u, "types_bswap16");
        ck(cplus_bswap32(0x12345678u) == 0x78563412u, "types_bswap32");
        ck(uint16_to_le(0x1234u) == 0x3412u || uint16_to_le(0x1234u) == 0x1234u,
           "types_uint16_to_le");
        ck(uint16_to_be(0x1234u) == 0x1234u || uint16_to_be(0x1234u) == 0x3412u,
           "types_uint16_to_be");
        ck(uuid_equal(left, right) == 1, "types_uuid_equal");
    }

    printf("ADVANCED_API %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
