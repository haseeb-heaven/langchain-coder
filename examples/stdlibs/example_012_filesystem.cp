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

int main(void) {
    error err = error();
    const char *root = "/tmp/cplus_example_012";

    Directory directory = Directory(root);
    if (directory.exists())
        directory.remove_all(&err);
    err.clear();
    directory.create_all(&err);

    File file = File("/tmp/cplus_example_012/hello.txt");
    file.create(&err);
    file.write("Hello from C+", &err);
    file.append("\nsecond line", &err);
    file.close(&err);

    string content = file.read_all(&err);
    println("Exists: {}", file.exists());
    println("Content: {}", content.c_str());

    Path path = Path("/tmp/cplus_example_012/hello.txt");
    string name = path.filename();
    string stem = path.stem();
    string extension = path.extension();
    Path parent = path.parent();
    println("Path: name={} stem={} extension={} parent={}", name.c_str(),
            stem.c_str(), extension.c_str(), parent.c_str());

    if (file.copy_to("/tmp/cplus_example_012/backup.txt", &err) == STDLIB_OK) {
        println("Copied: {}", err.ok());
    }
    File backup = File("/tmp/cplus_example_012/backup.txt");
    backup.rename_to("/tmp/cplus_example_012/renamed.txt", &err);

    PathList files = directory.list_files(&err);
    println("Files: {}", files.size());
    Path first = files.at(0);
    string firstName = first.filename();
    println("First file: {}", firstName.c_str());

    Path documents = Path("/tmp/cplus_example_012");
    Path joined = documents.join("renamed.txt");
    println("Joined exists: {}", joined.exists());

    backup.remove(&err);
    file.remove(&err);
    directory.remove_all(&err);
    return 0;
}
