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

int main(void) {
    Error read_error = Error();

    /* 1. print / println -------------------------------------------------- */
    print("C+ text I/O demo\n");
    println("println formats values: int={} double={} text={}", 7, 3.5, "ok");

    /* 2. scan / read_int / read_line ------------------------------------- */
    int scanned = 0;
    print("Enter an integer (scan): ");
    scan(scanned);
    println("scan={}", scanned);

    int parsed = 0;
    if (read_int(&parsed, &read_error) == STDLIB_OK) {
        println("read_int={}", parsed);
    } else {
        println("read_int failed: {}", read_error.what());
    }

    char line[64] = {0};
    if (read_line(line, sizeof(line), &read_error) == STDLIB_OK) {
        println("read_line='{}'", line);
    } else {
        println("read_line failed: {}", read_error.what());
    }

    /* 3. string trim / remove / replace ----------------------------------- */
    string spaced = string("  alpha, beta, gamma  ");
    spaced.trim();
    println("trim='{}' len={}", spaced, spaced.len());

    string text = string("alpha, beta, gamma");
    text.replace(",", " ");
    println("replace='{}'", text);

    text.remove(" beta");
    println("remove='{}'", text);

    /* 4. string split on a delimiter -------------------------------------- */
    string csv = string("red,green,blue");
    char fields[3][16] = {{0}};
    size_t field_count = csv.split(',', &fields[0][0], 3, 16);
    println("split={} first='{}' second='{}' third='{}'", field_count,
            fields[0], fields[1], fields[2]);

    /* 5. explicit conversion (strtol / strtod) ---------------------------- */
    long number = strtol("1234", NULL, 10);
    double real = strtod("2.75", NULL);
    println("convert int={} double={}", number, real);

    /* 6. file write then read back ---------------------------------------- */
    string path = string("cplus_example_010.txt");
    file output = file(path.c_str(), "wb");
    if (output.is_open()) {
        output.write("line one\nline two\n");
        output.drop();
    }

    file input = file(path.c_str(), "rb");
    char file_text[128] = {0};
    size_t file_length = 0;
    if (input.is_open()) {
        file_length = fread(file_text, 1, sizeof(file_text) - 1, input.native());
        file_text[file_length] = '\0';
        input.drop();
    }
    if (file_length > 0) {
        println("file bytes={} contents='{}'", file_length, file_text);
    } else {
        println("file read failed");
    }

    /* 7. RAII cleanup: strings and file handles close at scope exit. */
    spaced.drop();
    text.drop();
    csv.drop();
    path.drop();
    println("done");
    return 0;
}
