/* Serialization.hp test: ownership, malformed input, versioning, limits. */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/serialization.hp"
#include "stdlib/json.hp"
#include "stdlib/string.hp"

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", tag); }
}

int main(void) {
    error e = error();

    {
        json_builder builder = json_builder();
        string out = string("");
        ck(builder.add_int("stars", 5, &e) == STDLIB_OK, "builder_int");
        ck(builder.add_string("name", "cplus", &e) == STDLIB_OK, "builder_string");
        ck(serialization_write_builder(&builder, &out, &e) == STDLIB_OK,
           "write_builder");
        ck(out.equals("{\"stars\":5,\"name\":\"cplus\"}"), "write_builder_value");
        ck(out.valid() == 1, "write_builder_owns_output");
        out.drop();
        builder.drop();
    }

    {
        string out = string("keep");
        ck(serialization_encode("{ \"a\" : 1 }", &out, &e) == STDLIB_OK,
           "encode_ok");
        ck(out.equals("{\"a\":1}"), "encode_normalized");
        out.drop();
    }

    {
        string out = string("keep");
        ck(serialization_encode("{", &out, &e) == STDLIB_FAIL, "encode_malformed");
        ck(e.failed_now() == 1, "encode_malformed_error");
        ck(out.equals("keep"), "encode_malformed_atomic");
        out.drop();
    }

    {
        string out = string("keep");
        ck(serialization_encode((const char *)0, &out, &e) == STDLIB_FAIL,
           "encode_null");
        ck(out.equals("keep"), "encode_null_atomic");
        out.drop();
    }

    {
        json doc = json("{\"a\":[1,2,3]}", &e);
        string out = string("");
        json_view root = doc.root();
        ck(serialization_write_view(&root, &out, &e) == STDLIB_OK, "write_view");
        ck(out.equals("{\"a\":[1,2,3]}"), "write_view_value");
        out.drop();
        doc.drop();
    }

    {
        const char *path = "serialization_test_input.json";
        FILE *fp = fopen(path, "wb");
        string out = string("keep");
        if (fp != NULL) {
            fputs("{\"ok\":true}", fp);
            fclose(fp);
            ck(serialization_encode_file(path, &out, &e) == STDLIB_OK,
               "encode_file");
            ck(out.equals("{\"ok\":true}"), "encode_file_value");
            remove(path);
        }
        ck(serialization_encode_file("/nonexistent/path.json", &out, &e) ==
               STDLIB_FAIL, "encode_file_missing");
        out.drop();
    }

    {
        string out = string("");
        string payload = string("");
        ck(serialization_write_versioned("{\"a\":1}", &out, &e) == STDLIB_OK,
           "versioned_write");
        ck(out.equals("{\"version\":1,\"payload\":{\"a\":1}}"), "versioned_write_value");
        ck(serialization_read_versioned("{\"version\":1,\"payload\":{\"a\":1}}",
                                        &payload, &e) == STDLIB_OK,
           "versioned_read");
        ck(payload.equals("{\"a\":1}"), "versioned_read_payload");
        out.drop();
        payload.drop();
    }

    {
        string out = string("keep");
        ck(serialization_write_versioned("{bad", &out, &e) == STDLIB_FAIL,
           "versioned_write_bad_payload");
        ck(out.equals("keep"), "versioned_write_bad_atomic");
        ck(serialization_read_versioned("{\"version\":2,\"payload\":{}}", &out, &e) ==
               STDLIB_FAIL, "versioned_wrong_version");
        ck(out.equals("keep"), "versioned_wrong_version_atomic");
        ck(serialization_read_versioned("{\"version\":1,\"payload\":{},\"x\":1}",
                                        &out, &e) == STDLIB_FAIL,
           "versioned_extra_field");
        ck(serialization_read_versioned("{\"version\":1}", &out, &e) == STDLIB_FAIL,
           "versioned_missing_payload");
        ck(serialization_read_versioned("{\"payload\":{}}", &out, &e) == STDLIB_FAIL,
           "versioned_missing_version");
        ck(serialization_read_versioned("{", &out, &e) == STDLIB_FAIL,
           "versioned_malformed");
        out.drop();
    }

    {
        /* Depth budget: nesting past CPLUS_JSON_MAX_DEPTH is refused. */
        size_t depth = (size_t)CPLUS_JSON_MAX_DEPTH + 100u;
        char *deep = (char *)malloc(depth * 2u + 1u);
        string out = string("keep");
        if (deep != NULL) {
            size_t i;
            for (i = 0; i < depth; i++)
                deep[i] = '[';
            for (i = 0; i < depth; i++)
                deep[depth + i] = ']';
            deep[depth * 2u] = '\0';
            ck(serialization_encode(deep, &out, &e) == STDLIB_FAIL,
               "depth_limit_rejected");
            ck(e.category() == STDLIB_CATEGORY_RANGE, "depth_limit_category");
            ck(out.equals("keep"), "depth_limit_atomic");
            free(deep);
        }
        out.drop();
    }

    printf("SERIALIZATION_API %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
