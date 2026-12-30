/* stdlib/memory_mapped_file.hp: read-only and read/write mappings. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/memory_mapped_file.hp"

int main(void) {
    error err = error();
    memory_mapped_file view = memory_mapped_file();
    memory_mapped_file writer = memory_mapped_file();
    char path[] = "/tmp/cplus_mapped_test_XXXXXX";
    char empty_path[] = "/tmp/cplus_mapped_empty_XXXXXX";
    int descriptor;
    int empty_descriptor;
    const char *content = "C+ mapped file test\n";
    size_t content_size = strlen(content);
    const unsigned char *bytes;
    unsigned char *writable;
    int status;

    descriptor = mkstemp(path);
    if (descriptor < 0)
        return 10;
    if (write(descriptor, content, content_size) != (long)content_size)
        return 11;
    close(descriptor);

    printf("supported %d\n", MEMORY_MAPPED_FILE_SUPPORTED);
    printf("closed %d %zu %d %d\n", view.is_open(), view.size(),
           view.is_writable(), view.data() == NULL);

    status = view.open_readonly(path, &err);
    printf("readonly %d %d %d %zu\n", status, view.is_open(), view.is_writable(),
           view.size());
    bytes = view.data();
    printf("bytes %d %c %c %s\n", bytes != NULL, bytes[0], bytes[3],
           memcmp(bytes, content, content_size) == 0 ? "match" : "differ");
    printf("mutable %d\n", view.mutable_data() == NULL);
    status = view.sync(&err);
    printf("sync-readonly %d %d\n", status, err.failed_now());
    status = view.open_readonly(path, &err);
    printf("already-open %d %d\n", status, err.failed_now());
    view.drop();
    printf("after-drop %d %zu %d\n", view.is_open(), view.size(),
           view.data() == NULL);
    view.drop();
    printf("double-drop %d\n", view.is_open());

    /* Read/write mapping: a byte written through the view persists. */
    status = writer.open_readwrite(path, &err);
    printf("readwrite %d %d %d %zu\n", status, writer.is_writable(),
           writer.is_open(), writer.size());
    writable = writer.mutable_data();
    if (writable == NULL)
        return 12;
    writable[0] = 'D';
    status = writer.sync(&err);
    printf("sync-write %d %d\n", status, err.failed_now());
    writer.drop();

    status = view.open_readonly(path, &err);
    bytes = view.data();
    printf("persisted %d %c\n", status, bytes[0]);
    view.drop();

    /* A zero-length file opens with an empty view. */
    empty_descriptor = mkstemp(empty_path);
    if (empty_descriptor < 0)
        return 13;
    close(empty_descriptor);
    status = view.open_readonly(empty_path, &err);
    printf("empty %d %zu %d %d\n", status, view.size(), view.data() == NULL,
           view.is_open());
    view.drop();
    unlink(empty_path);

    /* Error contracts. */
    status = view.open_readonly("/nonexistent/cplus/file.bin", &err);
    printf("missing %d %d %d\n", status, err.failed_now(), view.is_open());
    status = view.open_readonly("/tmp", &err);
    printf("directory %d %d\n", status, err.failed_now());
    status = view.open_readonly(NULL, &err);
    printf("null %d\n", status);
    status = view.sync(&err);
    printf("sync-closed %d %d\n", status, err.failed_now());
    status = writer.open_readwrite("/nonexistent/cplus/file.bin", &err);
    printf("missing-write %d %d\n", status, err.failed_now());
    writer.drop();

    unlink(path);
    return 0;
}
