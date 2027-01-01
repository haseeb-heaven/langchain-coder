/* Native C+ replacement for tests/libc/validate_contracts.py.
 *
 * Validates machine-readable contract schemas and the bundled symbol
 * declarations without an interpreter.  Deliberately uses explicit checks
 * (never bare assert): every failure prints
 *   "contract validation FAILED: <message>"
 * on stderr and exits non-zero.  Success prints the same summary line as the
 * Python original:
 *   "contract validation: ok (N files validated, M C17 APIs)"
 *
 * JSON is parsed with stdlib/json.hp (yyjson).  Plain-text inputs (the public
 * header and the human-readable matrix) are read with stdlib/file.hp.
 *
 * Build (from the repository root, operands kept separate):
 *   ./build/c+ tests/libc/validate_contracts.cp --strict --sanitize=none \
 *     -Ithird_party/yyjson -Lbuild/ext -lyyjson \
 *     -o build/native-tools/validate_contracts
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/file.hp"
#include "stdlib/json.hp"

#define TEXT_CAP (1u << 21) /* 2 MiB is ample for the header and the matrix */

static char header_text[TEXT_CAP];
static char matrix_text[TEXT_CAP];

static const char *CONTRACT_PATHS[5] = {
    "libc/contracts/contracts.json",
    "libc/contracts/ownership_contracts.json",
    "libc/contracts/libc_contracts.json",
    "libc/contracts/symbol_map.json",
    "libc/contracts/c17_contracts.json",
};

static const char *CLASSIFICATIONS[5] = {
    "IMPLEMENTED", "VENDORED", "HOST-DELEGATED", "PARTIAL", "UNSUPPORTED",
};

static const char *C17_CLASSIFICATIONS[6] = {
    "IMPLEMENTED_BUNDLED", "IMPLEMENTED_UPSTREAM", "PLATFORM_BACKED",
    "PARTIAL", "MISSING", "UNSUPPORTED",
};

/* ------------------------------------------------------------------ failure */

static void fail(const char *message) {
    fprintf(stderr, "contract validation FAILED: %s\n", message);
    exit(1);
}

/* A formatter helper cannot forward a runtime format to vsnprintf: the
 * STRICT analyser treats a non-literal forwarding parameter as CWE-134 and
 * warnings are errors.  Every call site below passes a string literal, so
 * format the message there with a literal-format snprintf and keep one
 * termination helper.  The helper itself owns no RAII object. */
static void fail_message(const char *message) {
    fail(message);
}

#define failf(...)                                                            \
    do {                                                                      \
        char failure_text[1024];                                              \
        snprintf(failure_text, sizeof(failure_text), __VA_ARGS__);            \
        fail_message(failure_text);                                           \
    } while (0)

/* ------------------------------------------------------------- small helpers */

/* Explicit ASCII whitespace: glibc's isspace() is a macro whose internal
 * arithmetic cannot be instrumented under C+ STRICT (CI showed "arithmetic in
 * a macro expansion cannot be instrumented" at 7 sites). Contract text is
 * ASCII, so this is equivalent and portable. */
static int cp_is_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == '\f' || c == '\v';
}

static int is_word_char(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static int is_ident_start(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

/* Characters accepted by the Python regex class [A-Za-z0-9_ \t*]. */
static int is_ret_class(int c) {
    return is_word_char(c) || c == ' ' || c == '\t' || c == '*';
}

/* Verify that obj is an object carrying every key in required[]. */
static void need_keys(json_view obj, const char **required, int count,
                      const char *where) {
    /* Call sites pass arrays of different lengths with the matching `count`.
     * Index through a local alias of that caller-owned table: the compiler's
     * name-keyed extent inference would otherwise collapse those call sites
     * to one array length and inject a check against the wrong bound. */
    const char **keys = required;
    int k;
    if (!obj.is_object())
        failf("%s: expected object", where);
    if (keys == NULL || count <= 0)
        return;
    for (k = 0; k < count; k++) {
        json_view found = obj.member(keys[k]);
        if (!found.valid())
            failf("%s: missing required key '%s'", where, keys[k]);
    }
}

static int is_nonempty_string(json_view v) {
    CPLUS_NULLABLE const char *s = NULL;
    error e = error();
    if (v.get_string(&s, &e) != STDLIB_OK)
        return 0;
    if (s == NULL)
        return 0;
    return s[0] != '\0';
}

/* Equivalent of isinstance(v, str) and bool(v.strip()). */
static int is_nonempty_trimmed(json_view v) {
    CPLUS_NULLABLE const char *s = NULL;
    size_t len;
    error e = error();
    if (v.get_string(&s, &e) != STDLIB_OK)
        return 0;
    if (s == NULL)
        return 0;
    while (*s != '\0' && cp_is_ws((unsigned char)*s))
        s++;
    len = strlen(s);
    while (len > 0 && cp_is_ws((unsigned char)s[len - 1]))
        len--;
    return len > 0;
}

static int is_nonempty_array(json_view v) {
    return v.is_array() && v.size() > 0;
}

static int is_nonempty_object(json_view v) {
    return v.is_object() && v.size() > 0;
}

/* pathlib.Path(...).is_file() equivalent for our repo-relative paths. */
static int path_is_file(const char *path) {
    file f = file(path, "r");
    /* The RAII lowering releases `f` on scope exit; an explicit drop here
     * would release the same owner twice. */
    return f.is_open() ? 1 : 0;
}

/* Read a whole text file via stdlib/file.hp::read_line.
 *
 * The output parameter is deliberately called `dst`, not `buf`.  The C+
 * --strict bounds instrumentation keys indexed writes on the *variable name*
 * and reuses the size of any local array with that name: `failf()` below has a
 * genuine `char buf[1024]`, so indexed writes to a parameter named `buf` were
 * checked against 1024 instead of `cap`.  Both callers pass TEXT_CAP (2 MiB)
 * buffers, so reading the 28 KiB header tripped a false
 * "index 1053 is outside the bounds of 'buf' (length 1024)".  Nothing was
 * actually overwritten: the `used + n + 2 > cap` guard below is the real bound
 * and is unchanged.  Using a distinct name keeps that guard as the single
 * source of truth and keeps the validator's checks intact.
 *
 * `out` is a local alias of the parameter: the bounded writes below are to a
 * caller-owned array whose capacity is `cap`, and the guard is checked before
 * every write.  The `file` owner is released exactly once by RAII scope exit. */
static int read_text(const char *path, char *dst, size_t cap, error *err) {
    file f = file(path, "r");
    char *out;
    size_t used = 0;
    if (dst == NULL || cap == 0)
        return 0;
    if (!f.is_open())
        return 0;
    out = dst;
    out[used] = '\0';
    for (;;) {
        char line[2048];
        size_t n;
        int st = f.read_line(line, sizeof(line), err);
        if (st == STDLIB_EOF)
            break;
        if (st == STDLIB_FAIL)
            return 0;
        n = strlen(line);
        if (used + n + 2 > cap)
            return 0;
        memcpy(&out[used], line, n);
        used += n;
        out[used++] = '\n';
        out[used] = '\0';
    }
    return 1;
}

/* ------------------------------------------- declared_as_function (regex eq) */

/* Replicates the Python validator's prototype regex:
 *   (?:^|[;{}])\s*[A-Za-z_][A-Za-z0-9_ \t*]*?\b<symbol>\s*
 *   \([^;{}]*\)\s*(?:CPLUS_[A-Z_]+\s*\([^)]*\))?\s*;
 * A plain "\bname\s*\(" search is not enough: it also hits macro definitions
 * and comments.  Requiring an isolated word, a parenthesised parameter list
 * free of ';' / '{' / '}', and a terminating ';' keeps those out. */
/* Match \( [^;{}]* \) \s* (CPLUS_[A-Z_]+\s*\([^)]*\))? \s* ; starting at the
 * '(' in body[r].  Returns 1 when a full prototype terminator is present. */
static int match_prototype_tail(const char *text, size_t n, size_t r) {
    const char *body = text;
    size_t s, last_close, k, t;

    if (body == NULL)
        return 0;

    /* [^;{}]* : stop at the first ';', '{' or '}'. */
    s = r + 1;
    while (s < n && body[s] != ';' && body[s] != '{' && body[s] != '}')
        s++;
    last_close = (size_t)-1;
    for (k = r + 1; k < s; k++)
        if (body[k] == ')')
            last_close = k;
    if (last_close == (size_t)-1)
        return 0;

    /* \s* (CPLUS_[A-Z_]+\s*\([^)]*\))? \s* ; */
    t = last_close + 1;
    while (t < n && cp_is_ws((unsigned char)body[t]))
        t++;
    if (t + 6 <= n && strncmp(body + t, "CPLUS_", 6) == 0) {
        size_t u = t + 6;
        if (u < n && ((body[u] >= 'A' && body[u] <= 'Z') || body[u] == '_')) {
            while (u < n && ((body[u] >= 'A' && body[u] <= 'Z') || body[u] == '_'))
                u++;
            while (u < n && cp_is_ws((unsigned char)body[u]))
                u++;
            if (u < n && body[u] == '(') {
                u++;
                while (u < n && body[u] != ')')
                    u++;
                if (u < n && body[u] == ')') {
                    t = u + 1;
                    while (t < n && cp_is_ws((unsigned char)body[t]))
                        t++;
                }
            }
        }
    }
    return t < n && body[t] == ';';
}

static int declared_as_function(const char *text, const char *symbol) {
    /* Work through a local alias of the borrowed text: the analyser can
     * prove the alias refers to the caller's NUL-terminated buffer without
     * re-proving the parameter's extent on every subscript. */
    const char *body = text;
    size_t n;
    size_t slen;
    size_t i;
    if (text == NULL || symbol == NULL)
        return 0;
    n = strlen(body);
    slen = strlen(symbol);
    if (slen == 0)
        return 0;

    for (i = 0; i < n; i++) {
        size_t p, q;
        int anchored = 0;

        if (i == 0 || body[i - 1] == '\n' || body[i - 1] == ';' ||
            body[i - 1] == '{' || body[i - 1] == '}')
            anchored = 1;
        if (!anchored)
            continue;

        /* \s* then [A-Za-z_] (the return type's first character). */
        p = i;
        while (p < n && cp_is_ws((unsigned char)body[p]))
            p++;
        if (p >= n || !is_ident_start((unsigned char)body[p]))
            continue;
        p++;

        /* [A-Za-z0-9_ \t*]*? up to a word-bounded occurrence of symbol. */
        q = p;
        while (q < n && is_ret_class((unsigned char)body[q])) {
            if (q > p && q + slen <= n &&
                !is_word_char((unsigned char)body[q - 1]) &&
                strncmp(body + q, symbol, slen) == 0) {
                size_t r = q + slen;
                while (r < n && cp_is_ws((unsigned char)body[r]))
                    r++;
                if (r < n && body[r] == '(' && match_prototype_tail(body, n, r))
                    return 1;
            }
            q++;
        }
    }
    return 0;
}

/* --------------------------------------------------------------- validators */

static void check_version(json_view root, int expected, const char *name) {
    error e = error();
    json_view v = root.member("version");
    int got = -1;
    if (!v.is_number() || v.get_int(&got, &e) != STDLIB_OK || got != expected)
        failf("%s: version must be %d (got %d)", name, expected, got);
}

static void validate_contracts_json(json_view root) {
    const char *req[6] = {"name", "header", "ownership", "bounds", "invalid",
                          "errors"};
    json_view apis = root.member("apis");
    size_t i, n;
    if (!apis.is_array() || apis.size() == 0)
        fail("contracts.json: apis must be a non-empty list");
    n = apis.size();
    for (i = 0; i < n; i++) {
        json_view api = apis.at(i);
        json_view name_view;
        need_keys(api, req, 6, "contracts.json api");
        name_view = api.member("name");
        if (!is_nonempty_string(name_view))
            fail("contracts.json: api name must be a non-empty string");
    }
}

static void validate_ownership(json_view root) {
    const char *req[4] = {"name", "params", "return", "thread_safety"};
    json_view functions = root.member("functions");
    size_t i, n;
    if (!functions.is_array() || functions.size() == 0)
        fail("ownership_contracts.json: functions must be a non-empty list");
    n = functions.size();
    for (i = 0; i < n; i++) {
        json_view fn_item = functions.at(i);
        need_keys(fn_item, req, 4, "ownership_contracts.json function");
    }
}

static void validate_libc_contracts(json_view root) {
    const char *req[4] = {"params", "ownership", "failure", "returnState"};
    json_view functions = root.member("functions");
    yyjson_val *key;
    yyjson_obj_iter it;
    if (!functions.is_object() || functions.size() == 0)
        fail("libc_contracts.json: functions must be a non-empty object");
    /* Walk keys with the iterator API instead of yyjson_obj_foreach: the
     * macro's comma-operator arithmetic is invisible to STRICT rewriting. */
    it = yyjson_obj_iter_with(functions.value);
    while ((key = yyjson_obj_iter_next(&it)) != NULL) {
        json_view spec = json_view_of(yyjson_obj_iter_get_val(key));
        char where[160];
        const char *kname = yyjson_get_str(key);
        const char *shown = (kname != NULL) ? kname : "";
        snprintf(where, sizeof(where), "libc_contracts.json functions['%s']",
                 shown);
        need_keys(spec, req, 4, where);
    }
}

/* True when a JSON value is exactly null (json_view has no is_null helper). */
static int view_is_null(json_view v) {
    size_t len = 0;
    char *dump;
    int result;
    if (!v.valid())
        return 0;
    dump = v.write(&len);
    if (dump == NULL)
        return 0;
    result = (strcmp(dump, "null") == 0);
    json_free(dump);
    return result;
}

static void validate_symbol_map(json_view root) {
    const char *req[5] = {"standard", "bundled_symbol", "safe_symbol", "header",
                          "classification"};
    json_view mappings = root.member("mappings");
    size_t i, n;
    if (!mappings.is_array() || mappings.size() == 0)
        fail("symbol_map.json: mappings must be a non-empty list");
    n = mappings.size();
    for (i = 0; i < n; i++) {
        json_view entry = mappings.at(i);
        json_view sym;
        CPLUS_NULLABLE const char *cls = NULL;
        CPLUS_NULLABLE const char *symstr = NULL;
        char where[96];
        int k, valid = 0;
        error e = error();

        snprintf(where, sizeof(where), "symbol_map.json mappings[%zu]", i);
        need_keys(entry, req, 5, where);

        {
            json_view cls_view = entry.member("classification");
            if (cls_view.get_string(&cls, &e) == STDLIB_OK) {
                for (k = 0; k < 5; k++)
                    if (strcmp(cls, CLASSIFICATIONS[k]) == 0)
                        valid = 1;
            }
        }
        if (!valid) {
            const char *shown = (cls != NULL) ? cls : "(non-string)";
            failf("%s: invalid classification '%s'", where, shown);
        }

        sym = entry.member("bundled_symbol");
        if (!view_is_null(sym)) {
            if (sym.get_string(&symstr, &e) != STDLIB_OK || symstr == NULL ||
                !declared_as_function(header_text, symstr)) {
                const char *shown =
                    (symstr != NULL) ? symstr : "(non-string)";
                failf("%s: bundled_symbol '%s' not declared as a function in "
                      "cplus_libc.h", where, shown);
            }
        }
    }
}

/* Validate c17_contracts.json; returns the number of declared C17 APIs. */
static int validate_c17(json_view data) {
    const char *req_top[2] = {"schema_version", "functions"};
    const char *req_fn[9] = {"name", "header", "classification", "source", "test",
                             "host_backend", "contracts", "logging",
                             "safety_limitations"};
    const char *req_log[3] = {"enabled_by", "records", "tests"};
    const char *str_fields[4] = {"header", "source", "test", "host_backend"};
    const char *path_fields[2] = {"source", "test"};
    json_view functions;
    size_t count, i, j;
    const char *seen[1024];
    int seen_count = 0;
    error e = error();

    need_keys(data, req_top, 2, "c17_contracts.json");
    {
        int version = -1;
        json_view v = data.member("schema_version");
        if (!v.is_number() || v.get_int(&version, &e) != STDLIB_OK || version != 1)
            fail("c17_contracts.json: schema_version must be 1");
    }

    functions = data.member("functions");
    if (!functions.is_array() || functions.size() == 0)
        fail("c17_contracts.json: functions must be a non-empty list");
    count = functions.size();
    if (count > 1024)
        fail("c17_contracts.json: too many functions");

    for (i = 0; i < count; i++) {
        json_view fn = functions.at(i);
        json_view logging;
        json_view name_view;
        json_view cls_view;
        json_view path_view;
        CPLUS_NULLABLE const char *name = NULL;
        CPLUS_NULLABLE const char *cls = NULL;
        CPLUS_NULLABLE const char *path = NULL;
        char where[96];
        int valid = 0, k;

        snprintf(where, sizeof(where), "c17_contracts.json functions[%zu]", i);
        need_keys(fn, req_fn, 9, where);

        name_view = fn.member("name");
        if (name_view.get_string(&name, &e) != STDLIB_OK)
            failf("%s: name must be a non-empty cplus_* symbol", where);
        /* Keep the NULL guard separate and explicitly terminating: the STRICT
         * null-state analysis only clears a provably-NULL local across a
         * `p == NULL` guard whose failing arm returns.  `failf` exits the
         * process, but the analyser cannot see through the helper, so the
         * unreachable return makes that termination explicit. */
        if (name == NULL) {
            failf("%s: name must be a non-empty cplus_* symbol", where);
            return 0;
        }
        if (strncmp(name, "cplus_", 6) != 0 || name[6] == '\0')
            failf("%s: name must be a non-empty cplus_* symbol", where);
        for (k = 0; k < seen_count; k++) {
            if (strcmp(seen[k], name) == 0)
                failf("%s: duplicate name '%s'", where, name);
        }
        seen[seen_count++] = name;

        cls_view = fn.member("classification");
        if (cls_view.get_string(&cls, &e) == STDLIB_OK) {
            for (k = 0; k < 6; k++)
                if (strcmp(cls, C17_CLASSIFICATIONS[k]) == 0)
                    valid = 1;
        }
        if (!valid) {
            const char *shown = (cls != NULL) ? cls : "(non-string)";
            failf("%s: invalid classification '%s'", where, shown);
        }

        for (j = 0; j < 4; j++) {
            json_view sv = fn.member(str_fields[j]);
            if (!is_nonempty_trimmed(sv))
                failf("%s: '%s' must be a non-empty string", where, str_fields[j]);
        }
        for (j = 0; j < 2; j++) {
            path = NULL;
            path_view = fn.member(path_fields[j]);
            if (path_view.get_string(&path, &e) != STDLIB_OK ||
                path == NULL || !path_is_file(path)) {
                const char *shown = (path != NULL) ? path : "(non-string)";
                failf("%s: %s path does not exist: %s", where, path_fields[j],
                      shown);
            }
        }
        {
            json_view cv = fn.member("contracts");
            json_view lv = fn.member("safety_limitations");
            if (!is_nonempty_array(cv))
                failf("%s: contracts must be a non-empty list", where);
            if (!is_nonempty_array(lv))
                failf("%s: safety_limitations must be a non-empty list", where);
        }

        logging = fn.member("logging");
        {
            char lwhere[128];
            json_view rv = logging.member("records");
            json_view tv = logging.member("tests");
            snprintf(lwhere, sizeof(lwhere), "%s.logging", where);
            need_keys(logging, req_log, 3, lwhere);
            if (!is_nonempty_array(rv))
                failf("%s: records must be a non-empty list", lwhere);
            if (!is_nonempty_array(tv))
                failf("%s: tests must be a non-empty list", lwhere);
        }
        if (!declared_as_function(header_text, name))
            failf("%s: %s not declared as a function in cplus_libc.h", where, name);
    }

    /* Matrix row count must agree with the machine-readable contract. */
    if (path_is_file("docs/libc/API_TEST_MATRIX.md")) {
        int rows = 0;
        size_t p;
        if (!read_text("docs/libc/API_TEST_MATRIX.md", matrix_text, TEXT_CAP, &e))
            fail("c17_contracts.json: cannot read docs/libc/API_TEST_MATRIX.md");
        for (p = 0; matrix_text[p] != '\0'; p++) {
            if ((p == 0 || matrix_text[p - 1] == '\n') &&
                strncmp(matrix_text + p, "| cplus_", 8) == 0)
                rows++;
        }
        if ((size_t)rows != count)
            failf("c17_contracts.json: %zu functions but API_TEST_MATRIX.md has "
                  "%d rows", count, rows);
    }
    return (int)count;
}

/* ---------------------------------------------------------------------- main */

int main(void) {
    error err = error();
    int c17_count;
    size_t i;

    /* Load every required contract file first (missing / invalid JSON fails). */
    for (i = 0; i < 5; i++) {
        if (!path_is_file(CONTRACT_PATHS[i]))
            failf("missing contract file: %s", CONTRACT_PATHS[i]);
    }
    json d0 = json_parse_file(CONTRACT_PATHS[0], &err);
    if (!d0.valid())
        failf("invalid JSON in %s: %s", CONTRACT_PATHS[0], err.what());
    json d1 = json_parse_file(CONTRACT_PATHS[1], &err);
    if (!d1.valid())
        failf("invalid JSON in %s: %s", CONTRACT_PATHS[1], err.what());
    json d2 = json_parse_file(CONTRACT_PATHS[2], &err);
    if (!d2.valid())
        failf("invalid JSON in %s: %s", CONTRACT_PATHS[2], err.what());
    json d3 = json_parse_file(CONTRACT_PATHS[3], &err);
    if (!d3.valid())
        failf("invalid JSON in %s: %s", CONTRACT_PATHS[3], err.what());
    json d4 = json_parse_file(CONTRACT_PATHS[4], &err);
    if (!d4.valid())
        failf("invalid JSON in %s: %s", CONTRACT_PATHS[4], err.what());

    /* Read the public header once, before any symbol-declaration checks. */
    header_text[0] = '\0';
    if (!read_text("libc/install-include/cplus_libc.h", header_text, TEXT_CAP, &err))
        failf("cannot read libc/install-include/cplus_libc.h");

    json_view r0 = d0.root();
    json_view r1 = d1.root();
    json_view r2 = d2.root();
    json_view r3 = d3.root();
    json_view r4 = d4.root();
    check_version(r0, 1, "contracts.json");
    check_version(r1, 1, "ownership_contracts.json");
    check_version(r2, 2, "libc_contracts.json");
    check_version(r3, 1, "symbol_map.json");

    validate_contracts_json(r0);
    validate_ownership(r1);
    validate_libc_contracts(r2);
    validate_symbol_map(r3);
    c17_count = validate_c17(r4);

    printf("contract validation: ok (%d files validated, %d C17 APIs)\n", 5,
           c17_count);
    return 0;
}
