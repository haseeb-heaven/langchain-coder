/* CPLU-265: Environment, Process, Pipe and Signal behaviour tests.
 *
 * Self-checking: every check prints "<tag> ok|FAIL"; the program exits 0 only
 * when every check passed.  Covers success paths, error paths, resource
 * ownership, interrupted waits, broken pipes and concurrent pipe traffic.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/string.hp"
#include "stdlib/signal.hp"
#include "stdlib/process.hp"
#include "stdlib/thread.hp"

static int checks = 0;
static int failures = 0;

static void check(const char *tag, int condition) {
    checks++;
    if (condition) {
        printf("  ok   %s\n", tag);
    } else {
        failures++;
        printf("  FAIL %s\n", tag);
    }
}

/* ---- signal handler (only touches a volatile sig_atomic_t) -------------- */
static volatile sig_atomic_t captured_signal = 0;

static void record_signal(int signo) {
    captured_signal = (sig_atomic_t)signo;
}

/* ---- concurrent pipe writer --------------------------------------------- */
static void * CPLUS_NULLABLE big_pipe_writer(void *arg) {
    char buffer[256];
    Pipe *target = (Pipe *)arg;
    Error write_err = Error();
    int total = 200000;
    int sent = 0;
    int i;
    for (i = 0; i < 256; ++i)
        buffer[i] = (char)(i & 0xff);
    while (sent < total) {
        int chunk = total - sent;
        if (chunk > 256)
            chunk = 256;
        if (target->write(buffer, (size_t)chunk, &write_err) != STDLIB_OK)
            break;
        sent += chunk;
    }
    (void)target->close_write(&write_err);
    return NULL;
}

static void test_environment(void) {
    Error env_err = Error();
    Environment env = Environment();
    string key = string("CPLUS_TEST_PROCESS_ENV");
    string first_value = string("first");
    string second_value = string("second");
    string empty_value = string("");
    string readback = string("");

    unsetenv("CPLUS_TEST_PROCESS_ENV");
    check("env.contains-absent", env.contains(&key) == 0);
    check("env.set", env.set(&key, &first_value, &env_err) == STDLIB_OK);
    check("env.contains-present", env.contains(&key) == 1);
    check("env.get", env.get(&key, &readback, &env_err) == STDLIB_OK &&
                         readback.equals("first") == 1);
    check("env.set-overwrite",
          env.set(&key, &second_value, &env_err) == STDLIB_OK);
    check("env.get-overwrite", env.get(&key, &readback, &env_err) == STDLIB_OK &&
                                   readback.equals("second") == 1);
    check("env.get-secondary", getenv("CPLUS_TEST_PROCESS_ENV") != NULL &&
                                   strcmp(getenv("CPLUS_TEST_PROCESS_ENV"),
                                          "second") == 0);
    check("env.set-empty-value",
          env.set(&key, &empty_value, &env_err) == STDLIB_OK &&
              env.contains(&key) == 1);
    check("env.get-empty-value", env.get(&key, &readback, &env_err) == STDLIB_OK &&
                                     readback.size() == 0u);
    check("env.unset", env.unset(&key, &env_err) == STDLIB_OK);
    check("env.contains-after-unset", env.contains(&key) == 0);
    check("env.get-absent-fails",
          env.get(&key, &readback, &env_err) == STDLIB_FAIL &&
              env_err.failed_now() == 1 &&
              env_err.category() == STDLIB_CATEGORY_RANGE);
    env_err.clear();

    {
        string bad_name = string("NAME=WITH=EQUALS");
        check("env.set-invalid-name",
              env.set(&bad_name, &first_value, &env_err) == STDLIB_FAIL &&
                  env_err.category() == STDLIB_CATEGORY_INVALID);
        env_err.clear();
        check("env.unset-invalid-name",
              env.unset(&bad_name, &env_err) == STDLIB_FAIL &&
                  env_err.category() == STDLIB_CATEGORY_INVALID);
        env_err.clear();
        check("env.set-null-name",
              env.set(NULL, &first_value, &env_err) == STDLIB_FAIL);
        env_err.clear();
        check("env.set-null-value",
              env.set(&key, NULL, &env_err) == STDLIB_FAIL);
        env_err.clear();
        check("env.get-null-name",
              env.get(NULL, &readback, &env_err) == STDLIB_FAIL);
        env_err.clear();
        check("env.get-null-output",
              env.get(&key, NULL, &env_err) == STDLIB_FAIL);
        env_err.clear();
        check("env.unset-null-name", env.unset(NULL, &env_err) == STDLIB_FAIL);
        env_err.clear();
        check("env.contains-null", env.contains(NULL) == 0);
        {
            string empty_name = string("");
            check("env.set-empty-name",
                  env.set(&empty_name, &first_value, &env_err) == STDLIB_FAIL);
            env_err.clear();
        }
    }
}

static void test_process(void) {
    Error process_err = Error();
    {
        Process invalid = Process(NULL);
        check("proc.invalid-not-valid", invalid.is_valid() == 0);
        check("proc.invalid-start-fails",
              invalid.start(&process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.invalid-wait-fails",
              invalid.wait(&process_err) == STDLIB_FAIL);
        process_err.clear();
    }
    {
        Process echo = Process("/bin/echo");
        const char *echo_args[2];
        echo_args[0] = "hello";
        echo_args[1] = "world";
        check("proc.echo-valid", echo.is_valid() == 1);
        check("proc.echo-set-args",
              echo.set_arguments(2, echo_args, &process_err) == STDLIB_OK);
        check("proc.echo-start", echo.start(&process_err) == STDLIB_OK);
        check("proc.echo-is-started", echo.is_started() == 1);
        check("proc.echo-double-start-fails",
              echo.start(&process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.echo-set-args-after-start-fails",
              echo.set_arguments(1, echo_args, &process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.echo-wait-ok", echo.wait(&process_err) == STDLIB_OK);
        check("proc.echo-exit-zero", echo.exit_code() == 0);
        check("proc.echo-not-running", echo.is_running() == 0);
        check("proc.echo-not-signalled", echo.termination_signal() == 0);
        check("proc.echo-wait-again", echo.wait(&process_err) == STDLIB_OK);
    }
    {
        Process failure = Process("/bin/sh");
        const char *failure_args[2];
        failure_args[0] = "-c";
        failure_args[1] = "exit 7";
        failure.set_arguments(2, failure_args, &process_err);
        check("proc.exit7-start", failure.start(&process_err) == STDLIB_OK);
        check("proc.exit7-wait", failure.wait(&process_err) == STDLIB_OK);
        check("proc.exit7-code", failure.exit_code() == 7);
    }
    {
        Process missing = Process("cplus-no-such-executable-cplu265");
        check("proc.missing-start-fails",
              missing.start(&process_err) == STDLIB_FAIL);
        check("proc.missing-error-set",
              process_err.failed_now() == 1 &&
                  process_err.category() == STDLIB_CATEGORY_IO);
        process_err.clear();
    }
    {
        Process bad_args = Process("/bin/echo");
        const char *bad_list[2];
        bad_list[0] = "fine";
        bad_list[1] = NULL;
        check("proc.set-args-negative-count",
              bad_args.set_arguments(-1, bad_list, &process_err) ==
                  STDLIB_FAIL);
        process_err.clear();
        check("proc.set-args-null-array",
              bad_args.set_arguments(1, NULL, &process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.set-args-null-entry",
              bad_args.set_arguments(2, bad_list, &process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.set-args-zero",
              bad_args.set_arguments(0, NULL, &process_err) == STDLIB_OK);
    }
    {
        Process bad_cwd = Process("/bin/echo");
        check("proc.cwd-null",
              bad_cwd.set_working_directory(NULL, &process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.cwd-empty",
              bad_cwd.set_working_directory("", &process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.cwd-missing-start-fails",
              bad_cwd.set_working_directory("/nonexistent/cplus_dir_x265",
                                            &process_err) == STDLIB_OK &&
                  bad_cwd.start(&process_err) == STDLIB_FAIL);
        check("proc.cwd-missing-error",
              process_err.failed_now() == 1);
        process_err.clear();
    }
    {
        /* The child's working directory is /tmp, so pwd writes there. */
        char target_path[128];
        char line[256];
        FILE *stream;
        char * CPLUS_NULLABLE got;
        long pid_value = (long)getpid();
        snprintf(target_path, sizeof(target_path),
                 "/tmp/cplus_cplu265_cwd_%ld.txt", pid_value);
        {
            Process pwd = Process("/bin/sh");
            const char *pwd_args[2];
            char command[256];
            pwd_args[0] = "-c";
            snprintf(command, sizeof(command), "/bin/pwd > %s", target_path);
            pwd_args[1] = command;
            check("proc.cwd-set-args",
                  pwd.set_arguments(2, pwd_args, &process_err) == STDLIB_OK);
            check("proc.cwd-set-dir",
                  pwd.set_working_directory("/tmp", &process_err) ==
                      STDLIB_OK);
            check("proc.cwd-start", pwd.start(&process_err) == STDLIB_OK);
            check("proc.cwd-wait", pwd.wait(&process_err) == STDLIB_OK &&
                                       pwd.exit_code() == 0);
        }
        stream = fopen(target_path, "r");
        got = NULL;
        if (stream != NULL) {
            got = fgets(line, sizeof(line), stream);
            fclose(stream);
        }
        check("proc.cwd-output-present", got != NULL);
        check("proc.cwd-output-is-tmp",
              got != NULL && strstr(line, "tmp") != NULL);
        unlink(target_path);
    }
    {
        /* wait() must retry after an interrupted wait without failing. */
        Signal alarm_signal = Signal(SIGALRM);
        Process sleeper = Process("sleep");
        const char *sleep_args[1];
        sleep_args[0] = "2";
        captured_signal = 0;
        check("proc.eintr-install-handler",
              alarm_signal.install(record_signal, &process_err) == STDLIB_OK);
        check("proc.eintr-set-args",
              sleeper.set_arguments(1, sleep_args, &process_err) == STDLIB_OK);
        check("proc.eintr-start", sleeper.start(&process_err) == STDLIB_OK);
        alarm(1);
        check("proc.eintr-wait-ok", sleeper.wait(&process_err) == STDLIB_OK);
        alarm(0);
        check("proc.eintr-exit-zero", sleeper.exit_code() == 0);
        check("proc.eintr-handler-ran", captured_signal == SIGALRM);
        check("proc.eintr-restore",
              alarm_signal.restore(&process_err) == STDLIB_OK);
    }
    {
        Process running = Process("sleep");
        const char *long_args[1];
        long_args[0] = "30";
        running.set_arguments(1, long_args, &process_err);
        check("proc.term-start", running.start(&process_err) == STDLIB_OK);
        check("proc.term-wait-for-running",
              running.wait_for(50, &process_err) == 0);
        check("proc.term-is-running", running.is_running() == 1);
        check("proc.term-send", running.terminate(&process_err) == STDLIB_OK);
        check("proc.term-wait", running.wait(&process_err) == STDLIB_OK);
        check("proc.term-signalled",
              running.termination_signal() == SIGTERM && running.exit_code() == -1);
        check("proc.term-wait-for-negative",
              running.wait_for(-1, &process_err) == STDLIB_FAIL);
        process_err.clear();
    }
    {
        Process quick = Process("true");
        check("proc.quick-start", quick.start(&process_err) == STDLIB_OK);
        check("proc.quick-wait-for-exit",
              quick.wait_for(5000, &process_err) == 1 &&
                  quick.exit_code() == 0);
    }
    {
        Process bad_signal = Process("sleep");
        const char *bad_signal_args[1];
        bad_signal_args[0] = "30";
        bad_signal.set_arguments(1, bad_signal_args, &process_err);
        bad_signal.start(&process_err);
        check("proc.send-signal-invalid",
              bad_signal.send_signal(0, &process_err) == STDLIB_FAIL);
        process_err.clear();
        check("proc.send-signal-kill",
              bad_signal.send_signal(SIGKILL, &process_err) == STDLIB_OK);
        check("proc.send-signal-wait",
              bad_signal.wait(&process_err) == STDLIB_OK &&
                  bad_signal.termination_signal() == SIGKILL);
    }
    {
        /* Scope exit must terminate and reap a still-running child. */
        Process lingering = Process("sleep");
        const char *linger_args[1];
        linger_args[0] = "30";
        lingering.set_arguments(1, linger_args, &process_err);
        lingering.start(&process_err);
        lingering.drop();
        check("proc.drop-running-no-crash", lingering.is_started() == 0);
    }
}

static void test_pipe(void) {
    Error pipe_err = Error();
    {
        Pipe channel = Pipe();
        char buffer[64];
        check("pipe.initially-closed", channel.is_open() == 0);
        check("pipe.open", channel.open(&pipe_err) == STDLIB_OK);
        check("pipe.open-state", channel.is_open() == 1);
        check("pipe.double-open-fails",
              channel.open(&pipe_err) == STDLIB_FAIL);
        pipe_err.clear();
        check("pipe.write",
              channel.write("hello world", 11, &pipe_err) == STDLIB_OK);
        check("pipe.close-write",
              channel.close_write(&pipe_err) == STDLIB_OK);
        check("pipe.write-after-close-fails",
              channel.write("x", 1, &pipe_err) == STDLIB_FAIL);
        pipe_err.clear();
        check("pipe.close-write-idempotent",
              channel.close_write(&pipe_err) == STDLIB_OK);
        memset(buffer, 0, sizeof(buffer));
        check("pipe.read", channel.read(buffer, sizeof(buffer), &pipe_err) == 11 &&
                               strcmp(buffer, "hello world") == 0);
        check("pipe.read-eof", channel.read(buffer, sizeof(buffer), &pipe_err) == 0);
        check("pipe.close-read", channel.close_read(&pipe_err) == STDLIB_OK);
        check("pipe.read-after-close-fails",
              channel.read(buffer, sizeof(buffer), &pipe_err) == STDLIB_FAIL);
        pipe_err.clear();
        check("pipe.close-idempotent", channel.close(&pipe_err) == STDLIB_OK);
    }
    {
        Pipe invalid = Pipe();
        char buffer[4];
        check("pipe.read-before-open-fails",
              invalid.read(buffer, sizeof(buffer), &pipe_err) == STDLIB_FAIL);
        pipe_err.clear();
        check("pipe.write-before-open-fails",
              invalid.write("a", 1, &pipe_err) == STDLIB_FAIL);
        pipe_err.clear();
        check("pipe.open-for-invalid", invalid.open(&pipe_err) == STDLIB_OK);
        check("pipe.read-null-buffer-fails",
              invalid.read(NULL, sizeof(buffer), &pipe_err) == STDLIB_FAIL);
        pipe_err.clear();
        check("pipe.write-null-data-fails",
              invalid.write(NULL, 1, &pipe_err) == STDLIB_FAIL);
        pipe_err.clear();
        check("pipe.write-zero-length",
              invalid.write("a", 0, &pipe_err) == STDLIB_OK);
        check("pipe.read-zero-capacity",
              invalid.read(buffer, 0, &pipe_err) == 0);
    }
    {
        Signal sigpipe = Signal(SIGPIPE);
        Pipe broken = Pipe();
        check("pipe.broken-ignore-sigpipe",
              sigpipe.ignore(&pipe_err) == STDLIB_OK);
        check("pipe.broken-open", broken.open(&pipe_err) == STDLIB_OK);
        check("pipe.broken-close-read",
              broken.close_read(&pipe_err) == STDLIB_OK);
        check("pipe.broken-write-fails",
              broken.write("payload", 7, &pipe_err) == STDLIB_FAIL);
        check("pipe.broken-error-category",
              pipe_err.failed_now() == 1 &&
                  pipe_err.category() == STDLIB_CATEGORY_IO);
        pipe_err.clear();
        sigpipe.restore(&pipe_err);
    }
    {
        /* 200000 bytes exceeds the pipe buffer: the writer thread blocks until
         * the reader drains it, so neither side may deadlock.  Main joins the
         * writer before this scope exits; threading the address through a
         * pointer variable keeps the borrowed object's provenance explicit. */
        Pipe bulk = Pipe();
        Pipe *bulk_target = &bulk;
        unsigned long long received = 0;
        unsigned long long expected = 0;
        int expected_ok = 1;
        char chunk[256];
        Error thread_err = Error();
        check("pipe.bulk-open", bulk.open(&pipe_err) == STDLIB_OK);
        {
            thread writer = thread();
            check("pipe.bulk-thread-start",
                  writer.start(big_pipe_writer, bulk_target, &thread_err) ==
                      STDLIB_OK);
            for (;;) {
                int got = bulk.read(chunk, sizeof(chunk), &pipe_err);
                int i;
                if (got == 0)
                    break;
                if (got < 0) {
                    expected_ok = 0;
                    break;
                }
                for (i = 0; i < got; ++i) {
                    int expect = (int)((received + (unsigned long long)i) & 255u);
                    if ((unsigned char)chunk[i] != (unsigned char)expect)
                        expected_ok = 0;
                }
                received += (unsigned long long)got;
            }
            {
                void * CPLUS_NULLABLE join_result = NULL;
                check("pipe.bulk-thread-join",
                      writer.join(&join_result, &thread_err) == STDLIB_OK);
            }
            expected = 200000;
        }
        check("pipe.bulk-count", received == expected);
        check("pipe.bulk-content", expected_ok == 1);
    }
}

static void test_signal(void) {
    Error signal_err = Error();
    {
        Signal usr1 = Signal(SIGUSR1);
        captured_signal = 0;
        check("sig.install", usr1.install(record_signal, &signal_err) == STDLIB_OK);
        check("sig.installed-state", usr1.is_installed() == 1);
        check("sig.signal-number", usr1.signal_number() == SIGUSR1);
        check("sig.raise", usr1.raise(&signal_err) == STDLIB_OK);
        check("sig.handler-ran", captured_signal == SIGUSR1);
        check("sig.restore", usr1.restore(&signal_err) == STDLIB_OK);
        check("sig.restored-state", usr1.is_installed() == 0);
        check("sig.restore-idempotent",
              usr1.restore(&signal_err) == STDLIB_OK);
    }
    {
        Signal usr2 = Signal(SIGUSR2);
        captured_signal = 0;
        check("sig.ignore", usr2.ignore(&signal_err) == STDLIB_OK);
        check("sig.raise-ignored", usr2.raise(&signal_err) == STDLIB_OK);
        check("sig.ignored-handler-not-run", captured_signal == 0);
        usr2.drop();
        check("sig.drop-clears-state", usr2.is_installed() == 0);
    }
    {
        Signal blocked = Signal(SIGUSR1);
        check("sig.block", blocked.block(&signal_err) == STDLIB_OK);
        check("sig.is-blocked", blocked.is_blocked() == 1);
        check("sig.unblock", blocked.unblock(&signal_err) == STDLIB_OK);
        check("sig.not-blocked", blocked.is_blocked() == 0);
    }
    {
        Signal invalid_true = Signal(999);
        Signal invalid_zero = Signal(0);
        Signal uncatchable = Signal(SIGKILL);
        check("sig.invalid-number-fails",
              invalid_true.install(record_signal, &signal_err) == STDLIB_FAIL);
        signal_err.clear();
        check("sig.zero-number-fails",
              invalid_zero.raise(&signal_err) == STDLIB_FAIL);
        signal_err.clear();
        check("sig.uncatchable-fails",
              uncatchable.install(record_signal, &signal_err) == STDLIB_FAIL);
        signal_err.clear();
        Signal null_handler_signal = Signal(SIGUSR1);
        check("sig.null-handler",
              null_handler_signal.install(NULL, &signal_err) == STDLIB_FAIL);
        signal_err.clear();
    }
}

int main(void) {
    test_environment();
    test_process();
    test_pipe();
    test_signal();
    printf("PROCESS_TEST checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
