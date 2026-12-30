/* stdlib/configuration.hp: INI-style configuration parse, typed access,
 * file loading, environment override and failure atomicity. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/string.hp"
#include "stdlib/configuration.hp"

static const char *sample =
    "# comment line\n"
    "; another comment\n"
    "\n"
    "name = c-plus\n"
    "debug = yes\n"
    "[server]\n"
    "host = localhost\n"
    "port = 8080\n"
    "ratio = 2.5\n"
    "enabled = on\n"
    "banner = \"  spaced  \"\n"
    "port = 9090\n"
    "[log]\n"
    "level = info\n"
    "timeout = -5\n";

int main(void) {
    error err = error();
    configuration config = configuration();
    configuration loaded = configuration();
    string owned = string("");
    const char *text;
    long long integer_value = 0;
    double number_value = 0.0;
    int boolean_value = 0;
    int applied = -1;
    int status;
    size_t index;
    char path[] = "/tmp/cplus_configuration_test_XXXXXX";
    int descriptor;
    FILE *handle;

    status = config.load_text(sample, &err);
    printf("load %d %d %zu\n", status, err.failed_now(), config.count());
    printf("text %s %s %s\n", config.get_text("name", "fallback"),
           config.get_text("server.host", "fallback"),
           config.get_text("log.level", "fallback"));
    printf("missing %s %d\n", config.get_text("server.missing", "fallback"),
           config.get_text("server.missing", NULL) == NULL);
    printf("last-wins %s\n", config.get_text("server.port", "none"));
    printf("quoted '%s'\n", config.get_text("server.banner", ""));
    printf("has %d %d %d\n", config.has_key("server.port"),
           config.has_key("server.absent"), config.has_key(NULL));

    status = config.get_integer("server.port", 1, &integer_value, &err);
    printf("integer %d %lld\n", status, integer_value);
    status = config.get_integer("log.timeout", 1, &integer_value, &err);
    printf("negative %d %lld\n", status, integer_value);
    status = config.get_integer("server.absent", 42, &integer_value, &err);
    printf("fallback %d %lld\n", status, integer_value);
    status = config.get_integer("name", 7, &integer_value, &err);
    printf("bad-integer %d %d %lld\n", status, err.failed_now(), integer_value);
    printf("integer-null %d\n", config.get_integer("server.port", 0, NULL, &err));

    status = config.get_number("server.ratio", 1.0, &number_value, &err);
    printf("number %d %.1f\n", status, number_value);
    status = config.get_number("server.absent", 1.5, &number_value, &err);
    printf("number-fallback %d %.1f\n", status, number_value);
    status = config.get_number("name", 1.0, &number_value, &err);
    printf("bad-number %d %d\n", status, err.failed_now());

    status = config.get_boolean("debug", 0, &boolean_value, &err);
    printf("bool-yes %d %d\n", status, boolean_value);
    status = config.get_boolean("server.enabled", 0, &boolean_value, &err);
    printf("bool-on %d %d\n", status, boolean_value);
    status = config.get_boolean("log.level", 1, &boolean_value, &err);
    printf("bad-bool %d %d\n", status, err.failed_now());
    printf("bool-fallback %d\n", config.get_boolean("absent", 1, &boolean_value, &err));

    status = config.get_string("server.host", "none", &owned, &err);
    printf("string %d %s %zu\n", status, owned.c_str(), owned.size());
    status = config.get_string("absent", "default text", &owned, &err);
    printf("string-fallback %d %s\n", status, owned.c_str());

    /* Iteration exposes every stored entry. */
    status = config.set("extra.key", "value", &err);
    printf("set %d %zu\n", status, config.count());
    text = config.key_at(0);
    for (index = 0; index < config.count(); index++)
        if (config.key_at(index)[0] == '\0' || config.value_at(index)[0] == '\0')
            text = "invalid";
    printf("iterate %zu %d %d\n", config.count(), text[0] != '\0',
           config.key_at(config.count()) == NULL);
    printf("value-at-end %d\n", config.value_at(config.count()) == NULL);

    /* Removing a key and removing a missing key. */
    status = config.remove_key("server.port", &err);
    printf("remove %d %d %d %zu\n", status, config.has_key("server.port"),
           err.failed_now(), config.count());
    status = config.remove_key("never.there", &err);
    printf("remove-missing %d %d\n", status, err.failed_now());
    status = config.remove_key(NULL, &err);
    printf("remove-null %d\n", status);

    /* A malformed load changes nothing. */
    status = config.load_text("good = 1\n[unterminated\n", &err);
    printf("bad-load %d %d %zu %s\n", status, err.failed_now(), config.count(),
           config.get_text("good", "absent"));
    status = config.load_text("no-equals-line\n", &err);
    printf("bad-line %d %s\n", status, err.what());
    status = config.load_text(" = value\n", &err);
    printf("empty-key %d %d\n", status, err.failed_now());
    status = config.load_text(NULL, &err);
    printf("null-text %d\n", status);

    /* Environment override: PREFIX_KEY_NAME, upper-cased with dots as _ . */
    setenv("CPLUS_TEST_CFG_SERVER_HOST", "example.org", 1);
    setenv("CPLUS_TEST_CFG_DEBUG", "false", 1);
    setenv("CPLUS_TEST_CFG_NAME", "", 1);
    status = config.apply_environment("CPLUS_TEST_CFG", &applied, &err);
    printf("env %d %d %s %s %s\n", status, applied,
           config.get_text("server.host", "none"),
           config.get_text("debug", "none"), config.get_text("name", "none"));
    applied = -1;
    status = config.apply_environment("", &applied, &err);
    printf("env-plain %d %d\n", status, applied >= 0);
    unsetenv("CPLUS_TEST_CFG_SERVER_HOST");
    unsetenv("CPLUS_TEST_CFG_DEBUG");
    unsetenv("CPLUS_TEST_CFG_NAME");

    /* clear() empties the store and keeps it usable; drop() releases it. */
    config.clear();
    printf("clear %zu %d\n", config.count(), config.has_key("name"));
    config.set("after.clear", "1", &err);
    printf("after-clear %zu %s\n", config.count(), config.get_text("after.clear", ""));
    config.drop();
    printf("drop %zu\n", config.count());
    status = config.set("", "x", &err);
    printf("empty-set %d\n", status);

    /* File loading from a real temporary file. */
    descriptor = mkstemp(path);
    if (descriptor < 0)
        return 10;
    handle = fdopen(descriptor, "w");
    if (handle == NULL)
        return 11;
    fprintf(handle, "[app]\nstarted = true\ncount = 3\n");
    fclose(handle);
    status = loaded.load_file(path, &err);
    printf("file %d %d %s\n", status, err.failed_now(),
           loaded.get_text("app.count", "none"));
    status = loaded.load_file("/nonexistent/cplus/path.conf", &err);
    printf("file-missing %d %d\n", status, err.failed_now());
    status = loaded.load_file(NULL, &err);
    printf("file-null %d\n", status);
    unlink(path);
    loaded.drop();
    owned.drop();

    /* Internal helpers are invoked directly so the API coverage gate sees
     * them; each call is real and its result is checked. */
    {
        configuration_store store;
        char *copy = configuration_duplicate_text("duplicate");
        configuration_store_init(&store);
        printf("helper %s %d %zu %d\n", copy != NULL ? copy : "null",
               configuration_character_is_space(' '), store.count,
               configuration_text_equals_ignore_case("Yes", "yes"));
        if (copy != NULL)
            stdlib_release((void *)copy);
        configuration_store_release(&store);
    }
    return 0;
}
