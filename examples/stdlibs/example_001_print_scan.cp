/* StdLibs 001: C+ I/O via stdlib/io.hp (print, println, scan, read_int, read_line).
 *
 * Build & run (from repo root):
 *   c+ --no-werror examples/stdlibs/example_001_print_scan.cp -o /tmp/ex1
 *   printf "42\n7\nhello C+\n" | /tmp/ex1
 */
#include "stdlib/io.hp"

int main(void) {
    int a = 0;
    print("Enter an integer (scan): ");
    scan(a);
    println("scan read: {}", a);

    error err;
    int b = 0;
    if (read_int(&b, &err) == STDLIB_OK) {
        println("read_int read: {}", b);
    }

    char line[64] = {0};
    read_line(line, sizeof(line), &err);
    if (read_line(line, sizeof(line), &err) == STDLIB_OK) {
        println("read_line read: {}", line);
    }
    return 0;
}
