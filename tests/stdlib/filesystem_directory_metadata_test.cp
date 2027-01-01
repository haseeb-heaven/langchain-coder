/* Directory iteration and path metadata helpers in stdlib/fs.hp. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "cplus/cplus.h"
#include "stdlib/file.hp"
#include "stdlib/fs.hp"

int main(void) {
    char root[128];
    char path[192];
    char name[256];
    Error err = Error();
    directory dir;
    int seen_alpha = 0;
    int seen_beta = 0;
    int seen_dot = 0;
    int others = 0;
    unsigned int mode = 0u;
    long long modified = 0;

    strcpy(root, "/tmp/cplus_fs_meta_XXXXXX");
    if (fs_mkdtemp(root, sizeof(root), &err) != STDLIB_OK) {
        println("mkdtemp failed");
        return 1;
    }
    strcpy(path, root);
    strcat(path, "/alpha.txt");
    {
        file created = file(path, "w");
        created.write("abc");
        created.close(&err);
    }
    strcpy(path, root);
    strcat(path, "/beta.txt");
    {
        file created = file(path, "w");
        created.write("beta");
        created.close(&err);
    }

    dir = directory(root);
    println("open={}", dir.is_open());
    for (;;) {
        int rc = dir.next_entry(name, sizeof(name), &err);
        if (rc == STDLIB_EOF)
            break;
        if (rc != STDLIB_OK) {
            println("iteration failed");
            return 1;
        }
        if (strcmp(name, "alpha.txt") == 0) seen_alpha = 1;
        else if (strcmp(name, "beta.txt") == 0) seen_beta = 1;
        else if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) seen_dot = 1;
        else others++;
    }
    println("alpha={} beta={} others={}", seen_alpha, seen_beta, others);
    println("closed={}", dir.close(&err) == STDLIB_OK);

    strcpy(path, root);
    strcat(path, "/alpha.txt");
    println("file={} dir={} missing={}", fs_is_file(path), fs_is_dir(path),
            fs_is_file("/tmp/cplus_fs_meta_missing_path_12345"));
    println("symlink={}", path_is_symlink(path));
    println("mode-set={}", path_set_permissions(path, 0640u, &err) == STDLIB_OK);
    println("mode-get={} mask={}", path_permissions(path, &mode, &err) == STDLIB_OK,
            mode == 0640u);
    println("mtime={}", path_modified_time(path, &modified, &err) == STDLIB_OK &&
                                modified > 0 ? 1 : 0);
    println("size={}", fs_size(path, &err));
    println("remove={}", fs_remove(path, &err) == STDLIB_OK);

    strcpy(path, root);
    strcat(path, "/beta.txt");
    fs_remove(path, &err);
    rmdir(root);
    return 0;
}
