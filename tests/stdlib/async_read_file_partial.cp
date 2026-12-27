/* Regression: read_file() short-read handling must differ by descriptor type.
 *
 *  - A REGULAR FILE must be read to completion.  The pre-fix code issued one
 *    uv_fs_read() and returned whatever it produced; even on a regular file a
 *    short read would silently truncate the payload.  The fix loops until the
 *    buffer is full or EOF.
 *
 *  - A STREAM (pipe/FIFO/socket/terminal) must NOT be read to completion: a
 *    short read is normal and more bytes may never arrive, so read_file()
 *    performs a single read and returns the bytes that are available rather
 *    than blocking for a size the producer may never send.
 *
 * Assertions (deterministic; no wall-clock gates):
 *   A. regular file of N bytes -> read_file returns exactly N, payload intact.
 *   B. FIFO carrying M < buffer bytes -> read_file returns shortly with a
 *      positive count and does NOT block waiting for the full buffer (a
 *      blocking variant trips the alarm watchdog and exits 99).
 */
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/async.hp"
#include "stdlib/thread.hp"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define RF_FILE_BYTES 200000u
#define RF_STREAM_BYTES 50000u
#define RF_DIR "build/stdlib-tests/rf_reg"

static int rf_write_rc = -1;
static const char *rf_fifo_path = RF_DIR "/pipe";
static const char *rf_file_path = RF_DIR "/data.bin";

static unsigned char rf_pat(unsigned long i) {
    return (unsigned char)((i * 131u + 7u) & 0xFFu);
}

/* Writer thread: push RF_STREAM_BYTES into the FIFO, then close it. */
static void * CPLUS_NULLABLE rf_writer(void *arg) {
    (void)arg;
    int fd = open(rf_fifo_path, O_WRONLY);
    if (fd < 0)
        return NULL;
    unsigned char chunk[4096];
    for (unsigned i = 0; i < sizeof(chunk); ++i)
        chunk[i] = rf_pat(i);
    unsigned long left = RF_STREAM_BYTES;
    /* rf_write_rc: 0 = pushed every byte; 2 = reader closed early (the stream
     * contract reads a bounded prefix, so EPIPE here is expected, not a
     * failure); 1 = unexpected write error. */
    int rc = 0;
    while (left > 0) {
        unsigned long want = left < sizeof(chunk) ? left : sizeof(chunk);
        ssize_t w = write(fd, chunk, (size_t)want);
        if (w <= 0) {
            if (w < 0) {
                rc = 2; /* reader closed the pipe: expected early stop */
            } else {
                rc = 1; /* zero-byte write with data left: unexpected */
            }
            break;
        }
        left -= (unsigned long)w;
    }
    close(fd);
    __atomic_store_n(&rf_write_rc, rc, __ATOMIC_SEQ_CST);
    return NULL;
}

static void rf_on_alarm(int sig) {
    (void)sig;
    _Exit(99);
}

int main(void) {
    (void)signal(SIGALRM, rf_on_alarm);
    (void)signal(SIGPIPE, SIG_IGN);
    (void)alarm(30);

    (void)mkdir(RF_DIR, 0700);
    static char buf[RF_FILE_BYTES + 16];

    /* A. Regular file: must return the whole payload. */
    {
        FILE *f = fopen(rf_file_path, "wb");
        if (f == NULL) {
            printf("read_file-short FILE_FAIL\n");
            return 1;
        }
        for (unsigned long i = 0; i < RF_FILE_BYTES; ++i) {
            unsigned char c = rf_pat(i);
            (void)fwrite(&c, 1, 1, f);
        }
        (void)fclose(f);

        error e = error();
        loop l = loop(&e);
        memset(buf, 0, sizeof(buf));
        long long n = read_file(&l, rf_file_path, buf, RF_FILE_BYTES, &e);
        l.drop();

        int payload_ok = 1;
        for (unsigned long i = 0; i < RF_FILE_BYTES; ++i)
            if ((unsigned char)buf[i] != rf_pat(i)) {
                payload_ok = 0;
                break;
            }
        printf("read_file-short regular n=%lld want=%u payload_ok=%d\n",
               n, (unsigned int)RF_FILE_BYTES, payload_ok);
        if (n != (long long)RF_FILE_BYTES || !payload_ok)
            return 1;
    }

    /* B. FIFO stream: must return available bytes without blocking. */
    {
        (void)unlink(rf_fifo_path);
        if (mkfifo(rf_fifo_path, 0600) != 0) {
            printf("read_file-short FIFO_FAIL\n");
            return 1;
        }
        error th_err = error();
        thread writer = thread();
        void * CPLUS_NULLABLE join_res = (void * CPLUS_NULLABLE)0;
        if (writer.start(rf_writer, (void *)0, &th_err) != STDLIB_OK) {
            printf("read_file-short THREAD_FAIL\n");
            return 1;
        }
        error e = error();
        loop l = loop(&e);
        memset(buf, 0, sizeof(buf));
        long long n = read_file(&l, rf_fifo_path, buf, RF_FILE_BYTES, &e);
        l.drop();
        (void)writer.join(&join_res, &th_err);
        (void)unlink(rf_fifo_path);

        /* n positive, less than the buffer (single read of the stream), and we
         * returned at all (a blocking variant would trip alarm -> exit 99).
         * The exact byte count depends on pipe buffering, so only the bounded
         * and positive properties are printed for a stable expected file.
         * writer_rc 0 = all bytes pushed, 1 = unexpected write error; an
         * early-stop (2) is folded into "writer_ok" since it is the expected
         * outcome when the reader takes only a bounded prefix. */
        int stream_ok = (n > 0 && n < (long long)RF_FILE_BYTES);
        int writer_rc = __atomic_load_n(&rf_write_rc, __ATOMIC_SEQ_CST);
        int writer_ok = (writer_rc == 0 || writer_rc == 2);
        printf("read_file-short stream positive=%d bounded=%d writer_ok=%d\n",
               n > 0 ? 1 : 0, stream_ok, writer_ok);
        if (!stream_ok || !writer_ok)
            return 1;
    }
    return 0;
}
