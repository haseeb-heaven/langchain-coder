/* StdLibs 010: text I/O, files, strings, trim, and conversion.
 *
 * Covers the everyday helpers that are easy to miss:
 *   - print / println (the `{}` placeholder form)
 *   - scan / read_int / read_line (stdlib/io.hp)
 *   - file open / read / write / drop (stdlib/file.hp)
 *   - string trim / remove / replace / split (stdlib/string.hp)
 *   - explicit strtol / strtod conversion (no hidden parser)
 *
 * Build & run (from repo root):
 *   c+ --no-werror examples/stdlibs/example_010_text_io_files.cp -o /tmp/ex10
 *   printf "42\n99\n  Ada Lovelace  \n" | /tmp/ex10
 *
 * `--no-werror` is used because scan() carries a provenance warning today;
 * the program itself is checked and runs without a runtime violation.
 */
#include <stdlib.h>
#include <string.h>
#include "stdlib/io.hp"
#include "stdlib/string.hp"
#include "stdlib/file.hp"

/* Small, explicit file reader.  The RAII `file` wrapper owns the handle, so
 * every return path closes it without a manual fclose(). */
static int read_file(const char *path, char *buf, size_t cap, size_t *out_len,
                     error *err) {
    file input = file(path, "rb");
    size_t n;
    if (buf == NULL || cap == 0 || out_len == NULL) {
        error_fail_cat(err, STDLIB_CATEGORY_INVALID, CPLUS_EXIT_IO,
                       "read_file: invalid buffer");
        return STDLIB_FAIL;
    }
    if (!input.is_open()) {
        error_fail_cat(err, STDLIB_CATEGORY_IO, CPLUS_EXIT_IO,
                       "read_file: cannot open file");
        return STDLIB_FAIL;
    }
    n = fread(buf, 1, cap - 1, input.native());
    buf[n] = '\0';
    *out_len = n;
    input.drop();
    return STDLIB_OK;
}

int main(void) {
    error err = error();

    /* 1. print / println -------------------------------------------------- */
    print("C+ text I/O demo\n");
    println("println formats values: int={} double={} text={}", 7, 3.5, "ok");

    /* 2. scan / read_int / read_line ------------------------------------- */
    int scanned = 0;
    print("Enter an integer (scan): ");
    scan(scanned);
    println("scan={}", scanned);

    int parsed = 0;
    if (read_int(&parsed, &err) == STDLIB_OK) {
        println("read_int={}", parsed);
    } else {
        println("read_int failed: {}", err.what());
    }

    char line[64] = {0};
    if (read_line(line, sizeof(line), &err) == STDLIB_OK) {
        println("read_line='{}'", line);
    } else {
        println("read_line failed: {}", err.what());
    }

    /* 3. string trim / remove / replace ----------------------------------- */
    string spaced = string("  alpha, beta, gamma  ");
    spaced.trim();
    println("trim='{}' len={}", spaced.c_str(), spaced.len());

    string text = string("alpha, beta, gamma");
    text.replace(",", " ");
    println("replace='{}'", text.c_str());

    text.remove(" beta");
    println("remove='{}'", text.c_str());

    /* 4. string split on a delimiter -------------------------------------- */
    string csv = string("red,green,blue");
    char fields[3][16] = {{0}};
    size_t field_count = csv.split(',', &fields[0][0], 3, 16);
    println("split={} first='{}' second='{}' third='{}'", field_count,
            fields[0], fields[1], fields[2]);

    /* 5. explicit conversion (strtol / strtod) ---------------------------- */
    char endbuf[2] = {0};
    char *end = endbuf;
    long number = strtol("1234", &end, 10);
    double real = strtod("2.75", &end);
    println("convert int={} double={}", number, real);

    /* 6. file write then read back ---------------------------------------- */
    const char *path = "cplus_example_010.txt";
    file output = file(path, "wb");
    if (output.is_open()) {
        output.write("line one\nline two\n");
        output.drop();
    }

    char file_text[128] = {0};
    size_t file_len = 0;
    if (read_file(path, file_text, sizeof(file_text), &file_len, &err) ==
        STDLIB_OK) {
        println("file bytes={} contents='{}'", file_len, file_text);
    } else {
        println("file read failed: {}", err.what());
    }

    /* 7. RAII cleanup: strings and file handles close at scope exit. */
    spaced.drop();
    text.drop();
    csv.drop();
    println("done");
    return 0;
}
