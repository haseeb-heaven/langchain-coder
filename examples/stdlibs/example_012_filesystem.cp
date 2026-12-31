/* StdLibs 012: modern filesystem API (File, Directory, Path).
 *
 * Covers the owning File class, Directory creation/listing/removal and the
 * lexical Path helpers on top of stdlib/file.hp and stdlib/filesystem.hp.
 * Every fallible operation reports through the shared `error` type.
 *
 * Build & run (from repo root):
 *   c+ examples/stdlibs/example_012_filesystem.cp -o /tmp/ex12
 *   /tmp/ex12
 */
#include <string.h>
#include "stdlib/filesystem.hp"

#if defined(__APPLE__)
#define CPLUS_EXAMPLE_ROOT "/private/tmp/cplus_example_012"
#else
#define CPLUS_EXAMPLE_ROOT "/tmp/cplus_example_012"
#endif

int main(void) {
    Error err = Error();
    const char *root = CPLUS_EXAMPLE_ROOT;

    Directory directory = Directory(root);
    if (directory.exists())
        directory.remove_all(&err);
    err.clear();
    directory.create_all(&err);

    File file = File(CPLUS_EXAMPLE_ROOT "/hello.txt");
    file.create(&err);
    file.write("Hello from C+", &err);
    file.append("\nsecond line", &err);
    file.close(&err);

    string content = file.read_all(&err);
    println("Exists: {}", file.exists());
    println("Content: {}", content.c_str());

    Path path = Path(CPLUS_EXAMPLE_ROOT "/hello.txt");
    string name = path.filename();
    string stem = path.stem();
    string extension = path.extension();
    Path parent = path.parent();
    println("Path: name={} stem={} extension={} parent={}", name.c_str(),
            stem.c_str(), extension.c_str(), parent.c_str());

    if (file.copy_to(CPLUS_EXAMPLE_ROOT "/backup.txt", &err) == STDLIB_OK) {
        println("Copied: {}", err.ok());
    }
    File backup = File(CPLUS_EXAMPLE_ROOT "/backup.txt");
    backup.rename_to(CPLUS_EXAMPLE_ROOT "/renamed.txt", &err);

    PathList files = directory.list_files(&err);
    println("Files: {}", files.size());
    Path first = files.at(0);
    string firstName = first.filename();
    println("First file: {}", firstName.c_str());

    Path documents = Path(CPLUS_EXAMPLE_ROOT);
    Path joined = documents.join("renamed.txt");
    println("Joined exists: {}", joined.exists());

    backup.remove(&err);
    file.remove(&err);
    directory.remove_all(&err);
    return 0;
}
