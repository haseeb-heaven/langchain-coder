/* WASI preopened directory: filesystem API works inside the capability and
 * reports entries deterministically. */
#include <stdio.h>
#include "stdlib/filesystem.hp"

int main(void) {
    error err = error();
    Directory work = Directory("/work");
    int exists = work.exists();
    File file = File("/work/preopen.txt");
    int create = file.create(&err);
    int ok_create = err.ok();
    int write = file.write("wasi-preopen", &err);
    file.close(&err);
    string data = file.read_all(&err);
    PathList listing = work.list(&err);
    Path entry = listing.at(0);
    string name = entry.filename();
    long long bytes = file.size(&err);
    int remove = file.remove(&err);
    println("FILESYSTEM_PREOPEN exists={} create={} create_ok={} write={} content={} len={} entries={} first={} size={} remove={}",
            exists, create, ok_create, write, data.c_str(), data.len(),
            listing.size(), name.c_str(), bytes, remove);
    return 0;
}
