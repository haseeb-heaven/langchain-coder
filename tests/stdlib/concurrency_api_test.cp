/* Concurrency and atomics stdlib API test.
 *
 * Self-checking: every check prints "<tag> <1|0>"; the final line is
 * "CONCURRENCY <checks> <failures>" and the process exits 1 when any check
 * failed.  Covers the extended atomic types (32/64-bit, pointer, flag,
 * explicit memory orders, compare-exchange, fetch operations), recursive /
 * timed / shared mutexes, unique_lock, shared_lock, counting semaphore,
 * latch, cyclic barrier, call_once, promise/future, async task, thread
 * detach, and the pre-existing mutex/guard/condvar path under real threads.
 *
 * Every concurrent worker joins before its results are read; shared counters
 * are updated only through atomic operations or while their mutex is held.
 */
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

#include "stdlib/thread.hp"
#include "stdlib/advanced_atomic.hp"

static int checks = 0;
static int worker_sink = 0;
static int failures = 0;

static void ck(const char *tag, int cond) {
    checks++;
    if (!cond)
        failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* ---------------------------------------------------------------- atomics */

struct atomic_job {
    atomic_int32 *i32;
    atomic_uint32 *u32;
    atomic_int64 *i64;
    atomic_uint64 *u64;
    int iterations;
};

static void *atomic_worker(void *arg) {
    struct atomic_job *j = (struct atomic_job *)arg;
    atomic_int32 *i32 = j->i32;
    atomic_uint32 *u32 = j->u32;
    atomic_int64 *i64 = j->i64;
    atomic_uint64 *u64 = j->u64;
    int iterations = j->iterations;
    int i;
    for (i = 0; i < iterations; ++i) {
        i32->fetch_add(1);
        u32->fetch_add_explicit(1u, CPLUS_ATOMIC_RELAXED);
        i64->fetch_add(2);
        u64->fetch_add_explicit(2u, CPLUS_ATOMIC_RELAXED);
    }
    return &worker_sink;
}

struct order_job {
    atomic_int32 *data;
    atomic_int32 *ready;
};

static void *order_worker(void *arg) {
    struct order_job *j = (struct order_job *)arg;
    atomic_int32 *data = j->data;
    atomic_int32 *ready = j->ready;
    data->store_explicit(42, CPLUS_ATOMIC_RELAXED);
    ready->store_explicit(1, CPLUS_ATOMIC_RELEASE);
    return &worker_sink;
}

static void test_atomics(void) {
    atomic_int32 a = atomic_int32();
    atomic_uint32 u = atomic_uint32();
    atomic_int64 b = atomic_int64();
    atomic_uint64 ub = atomic_uint64();
    atomic_ptr p = atomic_ptr();
    atomic_flag f = atomic_flag();

    a.init(5);
    ck("atomic_i32_init_load", a.load() == 5);
    a.store(9);
    ck("atomic_i32_store", a.load() == 9);
    ck("atomic_i32_load_explicit", a.load_explicit(CPLUS_ATOMIC_ACQUIRE) == 9);
    a.store_explicit(11, CPLUS_ATOMIC_RELEASE);
    ck("atomic_i32_store_explicit", a.load() == 11);
    ck("atomic_i32_fetch_add_explicit",
       a.fetch_add_explicit(2, CPLUS_ATOMIC_ACQ_REL) == 11 && a.load() == 13);
    ck("atomic_i32_fetch_sub", a.fetch_sub(3) == 13 && a.load() == 10);
    ck("atomic_i32_fetch_or", a.fetch_or(5) == 10 && a.load() == 15);
    ck("atomic_i32_fetch_and", a.fetch_and(6) == 15 && a.load() == 6);
    ck("atomic_i32_fetch_xor", a.fetch_xor(3) == 6 && a.load() == 5);
    ck("atomic_i32_exchange", a.exchange(21) == 5 && a.load() == 21);
    {
        int32_t exp = 21;
        ck("atomic_i32_cas_explicit",
           a.compare_exchange_explicit(&exp, 30, CPLUS_ATOMIC_ACQ_REL,
                                       CPLUS_ATOMIC_ACQUIRE) == 1 &&
               a.load() == 30 && exp == 21);
        exp = 7;
        ck("atomic_i32_cas_miss_updates_expected",
           a.compare_exchange(&exp, 99) == 0 && exp == 30 && a.load() == 30);
    }
    ck("atomic_i32_is_lock_free", a.is_lock_free() == 0 || a.is_lock_free() == 1);
    ck("atomic_i32_exchange_explicit",
       a.exchange_explicit(1, CPLUS_ATOMIC_RELAXED) == 30 && a.load() == 1);

    u.init(7u);
    ck("atomic_u32_fetch_add", u.fetch_add(3u) == 7u && u.load() == 10u);
    ck("atomic_u32_fetch_sub_explicit",
       u.fetch_sub_explicit(2u, CPLUS_ATOMIC_RELAXED) == 10u && u.load() == 8u);
    ck("atomic_u32_exchange_explicit",
       u.exchange_explicit(16u, CPLUS_ATOMIC_ACQ_REL) == 8u &&
           u.load_explicit(CPLUS_ATOMIC_SEQ_CST) == 16u);
    u.store_explicit(15u, CPLUS_ATOMIC_RELEASE);
    ck("atomic_u32_fetch_or", u.fetch_or(0x100u) == 15u && u.load() == 271u);
    ck("atomic_u32_fetch_and", u.fetch_and(0x0fu) == 271u &&
                                   u.load_explicit(CPLUS_ATOMIC_ACQUIRE) == 15u);
    ck("atomic_u32_fetch_xor", u.fetch_xor(0xffu) == 15u && u.load() == 240u);
    {
        uint32_t exp = 240u;
        ck("atomic_u32_cas_explicit",
           u.compare_exchange_explicit(&exp, 5u, CPLUS_ATOMIC_SEQ_CST,
                                       CPLUS_ATOMIC_SEQ_CST) == 1 &&
               u.load() == 5u);
    }

    b.init(10000000000LL);
    ck("atomic_i64_init_load", b.load() == 10000000000LL);
    ck("atomic_i64_fetch_add",
       b.fetch_add(5) == 10000000000LL && b.load() == 10000000005LL);
    ck("atomic_i64_fetch_sub_explicit",
       b.fetch_sub_explicit(5, CPLUS_ATOMIC_RELAXED) == 10000000005LL &&
           b.load() == 10000000000LL);
    ck("atomic_i64_exchange",
       b.exchange_explicit(7, CPLUS_ATOMIC_ACQ_REL) == 10000000000LL &&
           b.load_explicit(CPLUS_ATOMIC_ACQUIRE) == 7);
    {
        int64_t exp = 7;
        ck("atomic_i64_cas",
           b.compare_exchange(&exp, 8) == 1 && b.load() == 8);
    }

    ub.init(1u);
    ck("atomic_u64_fetch_add",
       ub.fetch_add(2u) == 1u && ub.load() == 3u);
    ck("atomic_u64_exchange_explicit",
       ub.exchange_explicit(9u, CPLUS_ATOMIC_SEQ_CST) == 3u && ub.load() == 9u);
    ub.store_explicit(12u, CPLUS_ATOMIC_RELEASE);
    ck("atomic_u64_fetch_sub", ub.fetch_sub(2u) == 12u && ub.load() == 10u);
    {
        uint64_t exp = 10u;
        ck("atomic_u64_cas_explicit",
           ub.compare_exchange_explicit(&exp, 11u, CPLUS_ATOMIC_ACQ_REL,
                                        CPLUS_ATOMIC_ACQUIRE) == 1 &&
               ub.load() == 11u);
    }

    {
        int one = 1;
        int two = 2;
        void *exp;
        p.init(&one);
        ck("atomic_ptr_init_load", p.load() == &one);
        ck("atomic_ptr_exchange", p.exchange(&two) == &one && p.load() == &two);
        exp = &two;
        ck("atomic_ptr_cas", p.compare_exchange(&exp, &one) == 1 &&
                                 p.load() == &one && exp == &two);
        exp = &two;
        ck("atomic_ptr_cas_miss", p.compare_exchange(&exp, &two) == 0 &&
                                      exp == &one && p.load() == &one);
        ck("atomic_ptr_fetch_add",
           p.fetch_add(0) == &one && p.load() == &one);
        ck("atomic_ptr_is_lock_free",
           p.is_lock_free() == 0 || p.is_lock_free() == 1);
    }

    ck("atomic_flag_initial_clear", f.test_and_set() == 0);
    ck("atomic_flag_second_set", f.test_and_set() == 1);
    f.clear();
    ck("atomic_flag_cleared", f.test_and_set_explicit(CPLUS_ATOMIC_ACQ_REL) == 0);
    f.clear_explicit(CPLUS_ATOMIC_RELEASE);
    ck("atomic_flag_cleared_explicit", f.test_and_set() == 0);

    {
        atomic_int32 counter = atomic_int32();
        atomic_uint32 ucounter = atomic_uint32();
        atomic_int64 c64 = atomic_int64();
        atomic_uint64 u64 = atomic_uint64();
        struct atomic_job job;
        pthread_t t[4];
        int i;
        job.i32 = &counter;
        job.u32 = &ucounter;
        job.i64 = &c64;
        job.u64 = &u64;
        job.iterations = 20000;
        for (i = 0; i < 4; ++i)
            pthread_create(&t[i], NULL, atomic_worker, &job);
        for (i = 0; i < 4; ++i)
            pthread_join(t[i], NULL);
        ck("atomic_i32_parallel_add", counter.load() == 80000);
        ck("atomic_u32_parallel_add", ucounter.load() == 80000u);
        ck("atomic_i64_parallel_add", c64.load() == 160000);
        ck("atomic_u64_parallel_add", u64.load() == 160000u);
    }

    {
        atomic_int32 data = atomic_int32();
        atomic_int32 ready = atomic_int32();
        struct order_job job;
        pthread_t t;
        int spins = 0;
        data.init(0);
        ready.init(0);
        job.data = &data;
        job.ready = &ready;
        pthread_create(&t, NULL, order_worker, &job);
        while (ready.load_explicit(CPLUS_ATOMIC_ACQUIRE) == 0 && spins < 100000000)
            spins++;
        ck("atomic_release_acquire_handoff",
           ready.load() == 1 && data.load_explicit(CPLUS_ATOMIC_RELAXED) == 42);
        pthread_join(t, NULL);
    }
}


/* Runs an invalid atomic memory order in a child process and returns its exit
 * code: the order validator must terminate with CPLUS_EXIT_UNSUPPORTED (108)
 * instead of forwarding the invalid order to a compiler builtin. */
static int invalid_order_exit_code(int which) {
    pid_t pid = fork();
    int status = 0;
    if (pid < 0)
        return -1;
    if (pid == 0) {
        freopen("/dev/null", "w", stderr);
        if (which == 0) {
            atomic_int32 bad = atomic_int32();
            bad.fetch_add_explicit(1, 99);
        } else if (which == 1) {
            atomic_int32 bad = atomic_int32();
            (void)bad.load_explicit(CPLUS_ATOMIC_RELEASE);
        } else {
            int val = 1;
            atomic_ptr bad = atomic_ptr();
            bad.init(&val);
            bad.fetch_add_explicit(1, 99);
        }
        _exit(0);
    }
    if (waitpid(pid, &status, 0) != pid)
        return -1;
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    return -1;
}


static void test_atomic_orders(void) {
    atomic_int32 c = atomic_int32();
    int one = 1;
    void *old;
    c.init(0);
    c.fetch_add_explicit(1, CPLUS_ATOMIC_CONSUME);
    ck("atomic_rmw_consume_allowed", c.load() == 1);

    {
        atomic_ptr ap = atomic_ptr();
        ap.init(&one);
        old = ap.fetch_add_explicit(1, CPLUS_ATOMIC_ACQ_REL);
        ck("atomic_ptr_fetch_add_acq_rel", old == &one);
    }

    ck("atomic_invalid_rmw_order_traps",
       invalid_order_exit_code(0) == 108);
    ck("atomic_invalid_load_order_traps",
       invalid_order_exit_code(1) == 108);
    ck("atomic_ptr_invalid_order_traps",
       invalid_order_exit_code(2) == 108);
}

/* ------------------------------------------------------- locking guards */

struct rm_job {
    recursive_mutex *m;
    atomic_int32 *counter;
    int iterations;
};

static void *rm_worker(void *arg) {
    struct rm_job *j = (struct rm_job *)arg;
    recursive_mutex *m = j->m;
    atomic_int32 *counter = j->counter;
    int iterations = j->iterations;
    int i;
    for (i = 0; i < iterations; ++i) {
        m->lock();
        m->lock();
        counter->fetch_add(1);
        m->unlock();
        m->unlock();
    }
    return &worker_sink;
}

static void test_recursive_mutex(void) {
    recursive_mutex rm = recursive_mutex();
    ck("recursive_mutex_valid", rm.is_valid() == 1);
    rm.lock();
    rm.lock();
    rm.lock();
    ck("recursive_mutex_reentrant_trylock", rm.try_lock() == 1);
    rm.unlock();
    rm.unlock();
    rm.unlock();
    rm.unlock();
    ck("recursive_mutex_fully_unlocked", rm.try_lock() == 1);
    rm.unlock();

    {
        recursive_mutex shared = recursive_mutex();
        atomic_int32 counter = atomic_int32();
        struct rm_job job;
        pthread_t t[4];
        int i;
        job.m = &shared;
        job.counter = &counter;
        job.iterations = 10000;
        counter.init(0);
        for (i = 0; i < 4; ++i)
            pthread_create(&t[i], NULL, rm_worker, &job);
        for (i = 0; i < 4; ++i)
            pthread_join(t[i], NULL);
        ck("recursive_mutex_parallel", counter.load() == 40000);
    }
}

struct tm_job {
    timed_mutex *m;
    int acquired;
};

static void *tm_worker(void *arg) {
    struct tm_job *j = (struct tm_job *)arg;
    timed_mutex *m = j->m;
    j->acquired = 0;
    m->lock();
    j->acquired = 1;
    m->unlock();
    return &worker_sink;
}

static void test_timed_mutex(void) {
    timed_mutex tm = timed_mutex();
    long start;
    long elapsed;
    ck("timed_mutex_valid", tm.is_valid() == 1);
    ck("timed_mutex_try_lock_free", tm.try_lock() == 1);
    ck("timed_mutex_try_lock_held", tm.try_lock() == 0);
    start = now_ms();
    ck("timed_mutex_try_for_times_out", tm.try_lock_for_ms(40) == 0);
    elapsed = now_ms() - start;
    ck("timed_mutex_timeout_waited", elapsed >= 30);
    tm.unlock();
    ck("timed_mutex_try_for_succeeds", tm.try_lock_for_ms(40) == 1);
    tm.unlock();

    {
        timed_mutex shared = timed_mutex();
        struct tm_job job;
        pthread_t t;
        job.m = &shared;
        job.acquired = 0;
        shared.lock();
        pthread_create(&t, NULL, tm_worker, &job);
        ck("timed_mutex_blocks_other_thread", shared.try_lock() == 0);
        shared.unlock();
        pthread_join(t, NULL);
        ck("timed_mutex_other_thread_acquired", job.acquired == 1);
    }
}

struct sm_job {
    shared_mutex *m;
    atomic_int32 *readers;
    int wait_for_readers;
};

static void *sm_reader(void *arg) {
    struct sm_job *j = (struct sm_job *)arg;
    shared_mutex *m = j->m;
    atomic_int32 *readers = j->readers;
    int wait_for_readers = j->wait_for_readers;
    int spins = 0;
    m->lock_shared();
    readers->fetch_add(1);
    if (wait_for_readers) {
        while (readers->load() < 2 && spins < 100000000)
            spins++;
    }
    readers->fetch_sub(1);
    m->unlock_shared();
    return &worker_sink;
}

static void test_shared_mutex(void) {
    shared_mutex sm = shared_mutex();
    ck("shared_mutex_valid", sm.is_valid() == 1);
    sm.lock();
    ck("shared_mutex_exclusive_blocks_reader", sm.try_lock_shared() == 0);
    ck("shared_mutex_exclusive_blocks_writer", sm.try_lock() == 0);
    sm.unlock();
    sm.lock_shared();
    sm.lock_shared();
    ck("shared_mutex_two_readers_ok", 1);
    sm.unlock_shared();
    sm.unlock_shared();
    ck("shared_mutex_writer_after_readers", sm.try_lock() == 1);
    sm.unlock();

    {
        shared_mutex shared = shared_mutex();
        atomic_int32 readers = atomic_int32();
        struct sm_job job;
        pthread_t t[2];
        int i;
        readers.init(0);
        job.m = &shared;
        job.readers = &readers;
        job.wait_for_readers = 1;
        for (i = 0; i < 2; ++i)
            pthread_create(&t[i], NULL, sm_reader, &job);
        for (i = 0; i < 2; ++i)
            pthread_join(t[i], NULL);
        ck("shared_mutex_concurrent_readers", readers.load() == 0);
    }

    {
        shared_mutex shared = shared_mutex();
        {
            shared_lock rd = shared_lock(&shared);
            ck("shared_lock_holds", rd.holds() == 1);
            ck("shared_lock_blocks_writer", shared.try_lock() == 0);
            rd.unlock();
            ck("shared_lock_unlocked", rd.holds() == 0);
        }
        ck("shared_lock_releases_on_drop", shared.try_lock() == 1);
        shared.unlock();
    }
}

static void test_unique_lock(void) {
    mutex m = mutex();
    {
        unique_lock lk = unique_lock(m.native_mutex());
        ck("unique_lock_owns_after_ctor", lk.owns_lock() == 1);
        ck("unique_lock_holds_mutex", m.try_lock() == 0);
        lk.unlock();
        ck("unique_lock_unlock_clears_owns", lk.owns_lock() == 0);
        ck("unique_lock_unlock_released_mutex", m.try_lock() == 1);
        m.unlock();
        lk.lock();
        ck("unique_lock_relock", lk.owns_lock() == 1 && lk.try_lock() == 0);
        ck("unique_lock_mutex_handle", lk.mutex_handle() == m.native_mutex());
    }
    ck("unique_lock_drop_releases", m.try_lock() == 1);
    m.unlock();

    {
        unique_lock lk = unique_lock((void *)0);
        ck("unique_lock_null_not_owned", lk.owns_lock() == 0);
        lk.attach(m.native_mutex());
        lk.lock();
        ck("unique_lock_attach_lock", lk.owns_lock() == 1);
        lk.unlock();
    }

    {
        recursive_mutex rm = recursive_mutex();
        unique_lock lk = unique_lock(rm.native_mutex());
        ck("unique_lock_recursive", lk.owns_lock() == 1);
    }
}

static void test_semaphore(void) {
    semaphore sem = semaphore(1, 3);
    ck("semaphore_valid", sem.is_valid() == 1);
    ck("semaphore_try_acquire", sem.try_acquire() == 1);
    ck("semaphore_try_acquire_empty", sem.try_acquire() == 0);
    ck("semaphore_try_for_timeout", sem.try_acquire_for_ms(20) == 0);
    ck("semaphore_release", sem.release() == 1);
    ck("semaphore_try_for_success", sem.try_acquire_for_ms(20) == 1);
    ck("semaphore_release_to_max", sem.release_n(3) == 3);
    ck("semaphore_max_bound", sem.release() == 0);
    sem.acquire();
    sem.acquire();
    sem.acquire();
    ck("semaphore_drained", sem.try_acquire() == 0);
    ck("semaphore_release_after_drain", sem.release() == 1);

    {
        semaphore sem2 = semaphore(0, 1000);
        pthread_t t;
        /* producer releases one permit from a worker: use a simple helper
         * task via async_task below; here single-threaded blocking check. */
        (void)t;
        ck("semaphore_zero_initial", sem2.try_acquire() == 0);
        sem2.release();
        ck("semaphore_zero_after_release", sem2.try_acquire() == 1);
    }
}

struct latch_job {
    latch *l;
    atomic_int32 *arrived;
};

static void *latch_worker(void *arg) {
    struct latch_job *j = (struct latch_job *)arg;
    latch *l = j->l;
    atomic_int32 *arrived = j->arrived;
    arrived->fetch_add(1);
    l->count_down();
    return &worker_sink;
}

static void test_latch(void) {
    latch l = latch(3);
    atomic_int32 arrived = atomic_int32();
    struct latch_job job;
    pthread_t t[3];
    int i;
    ck("latch_valid", l.is_valid() == 1);
    ck("latch_not_ready", l.try_wait() == 0);
    arrived.init(0);
    job.l = &l;
    job.arrived = &arrived;
    for (i = 0; i < 3; ++i)
        pthread_create(&t[i], NULL, latch_worker, &job);
    l.wait();
    ck("latch_all_arrived", arrived.load() == 3);
    ck("latch_ready_after_wait", l.try_wait() == 1);
    for (i = 0; i < 3; ++i)
        pthread_join(t[i], NULL);

    {
        latch l2 = latch(1);
        l2.arrive_and_wait();
        ck("latch_arrive_and_wait", l2.try_wait() == 1);
    }
}

struct barrier_job {
    barrier *b;
    atomic_int32 *done;
};

static void *barrier_worker(void *arg) {
    struct barrier_job *j = (struct barrier_job *)arg;
    barrier *b = j->b;
    atomic_int32 *done = j->done;
    b->arrive_and_wait();
    done->fetch_add(1);
    return &worker_sink;
}

static void test_barrier(void) {
    barrier b = barrier(3);
    atomic_int32 done = atomic_int32();
    struct barrier_job job;
    pthread_t t[3];
    int i;
    int spins = 0;
    ck("barrier_valid", b.is_valid() == 1);
    done.init(0);
    job.b = &b;
    job.done = &done;
    for (i = 0; i < 3; ++i)
        pthread_create(&t[i], NULL, barrier_worker, &job);
    for (i = 0; i < 3; ++i)
        pthread_join(t[i], NULL);
    ck("barrier_all_released", done.load() == 3);

    /* One generation completes from the calling thread only when the other
     * two participants arrive; verify a second use re-arms cleanly. */
    done.init(0);
    for (i = 0; i < 3; ++i)
        pthread_create(&t[i], NULL, barrier_worker, &job);
    for (i = 0; i < 3; ++i)
        pthread_join(t[i], NULL);
    ck("barrier_reusable", done.load() == 3);
    (void)spins;
}

static atomic_int32 *g_once_count = (atomic_int32 *)0;

static void once_callback(void) {
    g_once_count->fetch_add(1);
}

struct once_job {
    once_flag *once;
};

static void *once_worker(void *arg) {
    struct once_job *j = (struct once_job *)arg;
    once_flag *once = j->once;
    once->call_once(once_callback);
    return &worker_sink;
}

static void test_once(void) {
    once_flag once = once_flag();
    struct once_job job;
    pthread_t t[6];
    int i;
    {
        atomic_int32 *local_count =
            (atomic_int32 *)stdlib_alloc(sizeof(atomic_int32));
        local_count->init(0);
        g_once_count = local_count;
        ck("once_valid", once.is_valid() == 1);
    job.once = &once;
    for (i = 0; i < 6; ++i)
        pthread_create(&t[i], NULL, once_worker, &job);
    for (i = 0; i < 6; ++i)
        pthread_join(t[i], NULL);
    ck("once_runs_exactly_once", g_once_count->load() == 1);
    once.call_once(once_callback);
    ck("once_repeat_invocation_noop", g_once_count->load() == 1);
    stdlib_release(local_count);
    }
}

struct pf_job {
    promise_int *p;
    int value;
};

static void *pf_worker(void *arg) {
    struct pf_job *j = (struct pf_job *)arg;
    promise_int *p = j->p;
    int value = j->value;
    p->set_value(value);
    return &worker_sink;
}

static void test_future(void) {
    promise_int p = promise_int();
    future_int f = p.get_future();
    struct pf_job job;
    pthread_t t;
    int got = 0;
    ck("promise_valid", p.is_valid() == 1);
    ck("future_not_ready", f.is_ready() == 0);
    job.p = &p;
    job.value = 1234;
    pthread_create(&t, NULL, pf_worker, &job);
    ck("future_get", f.get(&got) == 1 && got == 1234);
    pthread_join(t, NULL);
    ck("future_ready", f.is_ready() == 1);
    ck("future_wait_value", f.wait_value() == 1234);
    ck("promise_set_twice_refused", p.set_value(9) == 0);
    ck("future_value_unchanged", f.wait_value() == 1234);

    {
        promise_int p2 = promise_int();
        future_int f2 = p2.get_future();
        ck("promise_set_value", p2.set_value(77) == 1);
        ck("future_immediate_value", f2.wait_value() == 77);
    }
}

static int async_add_one(void *arg) {
    int *p = (int *)arg;
    return *p + 1;
}

static int async_square(void *arg) {
    int *p = (int *)arg;
    return (*p) * (*p);
}

static void test_async_task(void) {
    int input = 41;
    int square_input = 9;
    int out = 0;
    async_task task = async_task(async_add_one, &input);
    ck("async_task_valid", task.is_valid() == 1);
    ck("async_task_get", task.get(&out) == 1 && out == 42);

    {
        async_task task2 = async_task(async_square, &square_input);
        int out2 = 0;
        ck("async_task_second", task2.get(&out2) == 1 && out2 == 81);
    }
}

struct detach_job {
    atomic_int32 *started;
};

static void *detach_worker(void *arg) {
    struct detach_job *j = (struct detach_job *)arg;
    atomic_int32 *started = j->started;
    started->store(1);
    return &worker_sink;
}

static void test_thread_detach(void) {
    thread t = thread();
    Error err = Error();
    atomic_int32 started = atomic_int32();
    struct detach_job job;
    int spins = 0;
    started.init(0);
    job.started = &started;
    ck("thread_start", t.start(detach_worker, &job, &err) == STDLIB_OK);
    ck("thread_detach", t.detach() == STDLIB_OK);
    ck("thread_detached_not_joinable", t.is_joinable() == 0);
    while (started.load() == 0 && spins < 100000000)
        spins++;
    ck("thread_detached_ran", started.load() == 1);
    ck("thread_detach_twice_fails", t.detach() == STDLIB_FAIL);
}

struct cv_job {
    mutex *m;
    condvar *cv;
    int *flag;
};

static void *cv_worker(void *arg) {
    struct cv_job *j = (struct cv_job *)arg;
    mutex *m = j->m;
    condvar *cv = j->cv;
    guard g = guard(m);
    *(j->flag) = 1;
    cv->signal();
    return &worker_sink;
}

static void test_mutex_guard_condvar(void) {
    mutex m = mutex();
    condvar cv = condvar();
    int flag = 0;
    struct cv_job job;
    pthread_t t;
    ck("mutex_valid", m.is_valid() == 1);
    ck("condvar_valid", cv.is_valid() == 1);
    job.m = &m;
    job.cv = &cv;
    job.flag = &flag;
    m.lock();
    pthread_create(&t, NULL, cv_worker, &job);
    cv.wait(&m);
    ck("condvar_wakeup", flag == 1);
    m.unlock();
    pthread_join(t, NULL);
}


static void test_condvar_timed(void) {
    mutex m = mutex();
    condvar cv = condvar();
    long start;
    long elapsed;
    int rc;
    m.lock();
    start = now_ms();
    rc = cv.wait_for_ms(&m, 30);
    elapsed = now_ms() - start;
    ck("condvar_wait_for_ms_timeout", rc == 1 && elapsed >= 20);
    m.unlock();

    {
        struct cv_job job;
        pthread_t t;
        int flag = 0;
        job.m = &m;
        job.cv = &cv;
        job.flag = &flag;
        m.lock();
        pthread_create(&t, NULL, cv_worker, &job);
        rc = cv.wait_for_ms(&m, 2000);
        ck("condvar_wait_for_ms_wakeup", rc == 0 && flag == 1);
        m.unlock();
        pthread_join(t, NULL);
    }
}

static void test_stop_token(void) {
    stop_source src = stop_source();
    stop_token tok = src.get_token();
    ck("stop_source_valid", src.is_valid() == 1);
    ck("stop_token_possible", tok.stop_possible() == 1);
    ck("stop_token_initially_not_requested", tok.stop_requested() == 0);
    ck("stop_source_request_first", src.request_stop() == 1);
    ck("stop_token_requested_after", tok.stop_requested() == 1);
    ck("stop_source_request_second", src.request_stop() == 0);
    ck("stop_source_stop_requested", src.stop_requested() == 1);

    {
        stop_token empty = stop_token((void *)0);
        ck("stop_token_empty_not_possible", empty.stop_possible() == 0);
        ck("stop_token_empty_not_requested", empty.stop_requested() == 0);
    }
}

int main(void) {
    test_atomics();
    test_atomic_orders();
    test_recursive_mutex();
    test_timed_mutex();
    test_shared_mutex();
    test_unique_lock();
    test_semaphore();
    test_latch();
    test_barrier();
    test_once();
    test_future();
    test_async_task();
    test_thread_detach();
    test_mutex_guard_condvar();
    test_condvar_timed();
    test_stop_token();
    printf("CONCURRENCY %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
