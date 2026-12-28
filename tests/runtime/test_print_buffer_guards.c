/*===-- test_print_buffer_guards.c - print buffer failure-path regressions -*- C -*-===
 *
 * Regression tests for issue #824 (the #165/#467 runtime print-buffer guards
 * dropped by the alpha reconciliation):
 *   1. Nesting past CPLUS_PRINT_MAX_DEPTH must not clobber an enclosing print
 *      slot: the reserved frames' buffered output must survive.
 *   2. cplus_print_append() must fail closed with CPLUS_EXIT_RESOURCE (107)
 *      when cplus_print_len + n + 1 would wrap size_t, never crash.
 *
 * The runtime translation unit is included directly so the internal print
 * state and static append helper can be asserted on deterministically.
 *
 *===----------------------------------------------------------------------===*/

#include "cplus/cplus.h"
#include "../../runtime/cplus_runtime.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

static int failures = 0;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "  FAIL %s (line %d)\n", (msg), __LINE__);               \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

static int read_all(FILE *f, char *buf, size_t cap) {
  size_t n = 0;
  int ch;
  while ((ch = fgetc(f)) != EOF && n + 1 < cap)
    buf[n++] = (char)ch;
  buf[n] = '\0';
  return (int)n;
}

static void test_depth_overflow_keeps_outer_output(void) {
  char path[64];
  snprintf(path, sizeof(path), "/tmp/cplus_print_depth_XXXXXX");
  int fd = mkstemp(path);
  if (fd < 0) {
    CHECK(0, "depth overflow: cannot create capture file");
    return;
  }
  fflush(stdout);
  int saved = dup(STDOUT_FILENO);
  if (saved < 0 || dup2(fd, STDOUT_FILENO) < 0) {
    CHECK(0, "depth overflow: cannot capture stdout");
    close(fd);
    return;
  }

  cplus_print_begin();
  cplus_print_value(CPLUS_PRINT_STR, "OUTER");
  for (int i = 0; i < CPLUS_PRINT_MAX_DEPTH + 4; ++i) {
    cplus_print_begin();
    cplus_print_value(CPLUS_PRINT_STR, "x");
  }
  for (int i = 0; i < CPLUS_PRINT_MAX_DEPTH + 4; ++i)
    cplus_println_end();
  cplus_print_value(CPLUS_PRINT_STR, "TAIL");
  cplus_println_end();

  fflush(stdout);
  dup2(saved, STDOUT_FILENO);
  close(saved);

  CHECK(cplus_print_depth == 0, "depth is restored to zero");

  FILE *in = fopen(path, "rb");
  unlink(path);
  if (!in) {
    CHECK(0, "depth overflow: cannot read capture file");
    return;
  }
  char out[4096];
  read_all(in, out, sizeof(out));
  fclose(in);

  int lines = 0;
  const char *last = "";
  char copy[4096];
  strncpy(copy, out, sizeof(copy) - 1);
  copy[sizeof(copy) - 1] = '\0';
  for (char *p = copy; *p != '\0';) {
    char *nl = strchr(p, '\n');
    if (!nl)
      break;
    *nl = '\0';
    ++lines;
    last = p;
    p = nl + 1;
  }
  CHECK(lines == CPLUS_PRINT_MAX_DEPTH,
        "all 64 reserved frames flushed exactly once");
  CHECK(strcmp(last, "OUTER TAIL") == 0,
        "outer frame output survives the depth overflow");
  CHECK(strncmp(out, "x x x x x x\n", 12) == 0,
        "overflowing frames do not corrupt the innermost reserved slot");
  CHECK(strstr(out, "OUTER TAIL") != NULL,
        "outer and tail text are both emitted");
}

static void test_append_size_overflow_fails_closed(void) {
  char errpath[64];
  snprintf(errpath, sizeof(errpath), "/tmp/cplus_print_append_err_XXXXXX");
  int efd = mkstemp(errpath);
  if (efd < 0) {
    CHECK(0, "append overflow: cannot create capture file");
    return;
  }

  fflush(stdout);
  fflush(stderr);
  pid_t pid = fork();
  if (pid < 0) {
    CHECK(0, "append overflow: fork failed");
    close(efd);
    unlink(errpath);
    return;
  }
  if (pid == 0) {
    dup2(efd, STDERR_FILENO);
    close(efd);
    cplus_print_begin();
    cplus_print_append(0, "abc", SIZE_MAX);
    _exit(0); /* unreachable when the guard fires */
  }
  close(efd);
  int status = 0;
  waitpid(pid, &status, 0);

  CHECK(WIFEXITED(status), "overflowing append terminates by exit, not a signal");
  if (WIFEXITED(status))
    CHECK(WEXITSTATUS(status) == CPLUS_EXIT_RESOURCE,
          "overflowing append exits with CPLUS_EXIT_RESOURCE (107)");

  FILE *in = fopen(errpath, "rb");
  unlink(errpath);
  if (in) {
    char err[512];
    read_all(in, err, sizeof(err));
    fclose(in);
    CHECK(strstr(err, "print buffer size overflow") != NULL,
          "overflowing append reports the size-overflow diagnostic");
  }
}

static void *print_worker(void *unused) {
  (void)unused;
  cplus_print_begin();
  cplus_print_value(CPLUS_PRINT_STR, "worker payload");
  cplus_println_end();
  return NULL;
}

static void test_thread_exit_reclaims_print_buffer(void) {
  unsigned long before =
      __atomic_load_n(&cplus_print_tls_reclaims, __ATOMIC_RELAXED);
  pthread_t worker;
  CHECK(pthread_create(&worker, NULL, print_worker, NULL) == 0,
        "tls reclaim: pthread_create");
  if (pthread_join(worker, NULL) != 0) {
    CHECK(0, "tls reclaim: pthread_join");
    return;
  }
  unsigned long after =
      __atomic_load_n(&cplus_print_tls_reclaims, __ATOMIC_RELAXED);
  CHECK(after == before + 1u,
        "thread exit releases the per-thread print buffer record");
}

int main(void) {
  test_depth_overflow_keeps_outer_output();
  test_append_size_overflow_fails_closed();
  test_thread_exit_reclaims_print_buffer();
  if (failures == 0) {
    printf("print_buffer_guards: ok\n");
    return 0;
  }
  printf("print_buffer_guards: %d failure(s)\n", failures);
  return 1;
}
