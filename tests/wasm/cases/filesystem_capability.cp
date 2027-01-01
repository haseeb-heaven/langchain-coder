/* WASI capability restriction: without a preopened directory the filesystem
 * API must fail cleanly with a reported error, never crash or assume access. */
#include <stdio.h>
#include "stdlib/filesystem.hp"

int main(void) {
    Error err = Error();
    Directory root = Directory(".");
    int exists = root.exists();
    File file = File("denied.txt");
    int create = file.create(&err);
    int create_failed = err.failed_now();
    err.clear();
    PathList listing = root.list(&err);
    int list_failed = err.failed_now();
    err.clear();
    Directory nested = Directory("denied/nested");
    int mkdir = nested.create_all(&err);
    int mkdir_failed = err.failed_now();
    println("FILESYSTEM_WASI exists={} create={} create_failed={} list={} list_failed={} mkdir={} mkdir_failed={}",
            exists, create, create_failed, listing.size(), list_failed,
            mkdir, mkdir_failed);
    return 0;
}
