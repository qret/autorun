#!/usr/bin/env python3
"""Fast waits (dlls/ntdll/unix/horizon_sync_fast.h and its hooks in horizon.c:
horizon_server_sync_call, horizon_sync_notify_object_locked,
horizon_server_signal_changed_locked, horizon_sync_notify_async_locked,
horizon_server_handle_select; [SYNC] fast in thread_profile.c, fast_report;
fast-waits in runtime.c).

1. Semantics, through horizon_server_sync_call with check_horizon_fast_sync.py's
   fixture around horizon.c's code and the header itself, under ASan/UBSan and
   TSan: a handle is learnt by the server's lock and then served without it --
   set, reset and pulse, semaphore limits, mutex recursion, owner and
   abandonment, the queries, wait-any's index, wait-all taking all or nothing,
   timeouts, all while the test holds the server's lock. A sleeping fast waiter
   is woken by a fast change without that lock, and by a change made under it
   (the server's handlers); exactly one by a set or a pulse of an auto-reset
   event, all by a manual one's pulse, two by a semaphore given two, the mutex
   handed over; 20 at once by one set. A waiter of the server's (alertable) or
   a select on the shared condition variable sends a change to the server's
   lock; a suspension, a ready socket operation and the quit send a fast
   waiter there; a stopped thread is kicked, not served; a closed handle keeps
   its object for the waiter and gives it back after. A registry
   notification's event (horizon_registry_server.h: horizon_registry_arm,
   horizon_registry_signal) is reset and set under the fast lock too -- TSan
   sees a fast change just before it ordered -- and its fast waiter is woken
   as by a set, nobody kicked.
2. Races, many threads under both sanitizers: a semaphore's counts kept, one
   waiter per set of an auto-reset event, a mutex excluding, wait-all against
   wait-any, fast and server waiters on one semaphore, short timeouts against
   releases, and all of it with fast waiters kicked to the server's lock all
   the while. A lost wake-up hangs: the run's time limit catches it.
3. [SYNC] fast: fast_report cut out of thread_profile.c prints the deltas since
   the last line, only while fast waits are on.
4. The wiring: off in horizon.c until the game starts, on by default in
   runtime.c, the setting read and handed over after Horizon sync is chosen,
   logged, the line printed with [SYNC] lock, this test in
   check-runtime-console.sh.

Each mutant of horizon.c, the header, thread_profile.c and runtime.c must fail.
Scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
unix = root / 'dlls/ntdll/unix'
horizon = (unix / 'horizon.c').read_text()
header = (unix / 'horizon_sync_fast.h').read_text()
registry = (unix / 'horizon_registry_server.h').read_text()
profile = (hw / 'source/thread_profile.c').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
private_h = (unix / 'horizon_private.h').read_text()
console = (hw / 'check-runtime-console.sh').read_text()
fast_sync = (hw / 'tests/check_horizon_fast_sync.py').read_text()
work = Path(tempfile.mkdtemp(prefix='sync-fast-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
         '-Wno-missing-field-initializers', '-fno-omit-frame-pointer', '-pthread']
asan = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
tsan = ['-fsanitize=thread']
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))


def compile_run(name, files, sanitizer=asan, timeout=120):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    for file, text in files.items():
        (tree / file).write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, *flags, *sanitizer, f'-I{tree}', f'-I{unix}', str(tree / 'test.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        raise RuntimeError(f'{name} does not build:\n{built.stderr[-4000:]}')
    env = dict(os.environ, TSAN_OPTIONS='halt_on_error=1', ASAN_OPTIONS='detect_leaks=0')
    try:
        return subprocess.run([str(exe)], capture_output=True, text=True, timeout=timeout, env=env)
    except subprocess.TimeoutExpired as e:
        return subprocess.CompletedProcess(e.cmd, 124, '', 'Assertion: timed out')


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos] + '\n'


def between(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin) + len(end)]


def mutate(source, name, old, new):
    if isinstance(old, tuple):
        for one, other in zip(old, new):
            source = mutate(source, name, one, other)
        return source
    assert source.count(old) == 1, f'{name}: {source.count(old)} matches'
    return source.replace(old, new)


def must_fail(name, result):
    # A mutant must build and then fail a check; one that does not build
    # proves nothing.
    assert result.returncode != 0, f'mutant survived: {name}'
    assert any(word in result.stderr for word in ('Assertion', 'ThreadSanitizer', 'AddressSanitizer')), \
        f'{name}: {result.stderr[-800:]}'
    print(f'mutant fails as it should: {name}')


# 1-2. The fixture of check_horizon_fast_sync.py around horizon.c's code.
prefix = fast_sync[:fast_sync.index("\ntests = r'''")]
prefix = mutate(prefix, 'fixture root', 'root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else '
                'Path(__file__).resolve().parents[2]\n', 'root = ROOT\n')
prefix = mutate(prefix, 'fixture source', 'source = (root / "dlls/ntdll/unix/horizon.c").read_text()\n',
                'source = SOURCE\n')

tests = r'''
#include <sched.h>
typedef union { uint64_t align; unsigned char bytes[64]; } reply_t;
#define INFINITE_WAIT INT64_MAX
#define MORE 8
static struct horizon_server_object more[MORE];   /* threads of tid 12, 16, ... */
static unsigned long long stat(unsigned long long *counter) { return __atomic_load_n(counter, __ATOMIC_RELAXED); }
#define STAT(name) stat(&wine_nx_sync_fast_stats.name)

static unsigned call(unsigned tid, const void *req, const void *data, unsigned size, void *reply, void *extra) {
    assert(horizon_server_sync_call(tid, req, data, size, reply, extra));
    assert(!horizon_server_current);
    return ((struct horizon_server_reply_header *)reply)->error;
}
static unsigned event_op(unsigned tid, unsigned h, int op, int *previous) {
    struct horizon_event_op_request r = { .header.req = HORIZON_REQ_EVENT_OP, .handle = h, .op = op };
    reply_t reply;
    unsigned status = call(tid, &r, NULL, 0, &reply, NULL);
    if (previous) *previous = ((struct horizon_event_op_reply *)&reply)->state;
    return status;
}
static unsigned set_event(unsigned tid, unsigned h) { return event_op(tid, h, HORIZON_SET_EVENT, NULL); }
static unsigned release_semaphore(unsigned tid, unsigned h, unsigned count, unsigned *previous) {
    struct horizon_release_semaphore_request r = { .header.req = HORIZON_REQ_RELEASE_SEMAPHORE, .handle = h, .count = count };
    reply_t reply;
    unsigned status = call(tid, &r, NULL, 0, &reply, NULL);
    if (previous) *previous = ((struct horizon_release_semaphore_reply *)&reply)->prev_count;
    return status;
}
static unsigned release_mutex(unsigned tid, unsigned h, unsigned *previous) {
    struct horizon_release_mutex_request r = { .header.req = HORIZON_REQ_RELEASE_MUTEX, .handle = h };
    reply_t reply;
    unsigned status = call(tid, &r, NULL, 0, &reply, NULL);
    if (previous) *previous = ((struct horizon_release_mutex_reply *)&reply)->prev_count;
    return status;
}
static struct horizon_query_event_reply query_event(unsigned tid, unsigned h) {
    struct horizon_query_event_request r = { .header.req = HORIZON_REQ_QUERY_EVENT, .handle = h };
    reply_t reply;
    assert(!call(tid, &r, NULL, 0, &reply, NULL));
    return *(struct horizon_query_event_reply *)&reply;
}
static struct horizon_query_mutex_reply query_mutex(unsigned tid, unsigned h) {
    struct horizon_query_mutex_request r = { .header.req = HORIZON_REQ_QUERY_MUTEX, .handle = h };
    reply_t reply;
    assert(!call(tid, &r, NULL, 0, &reply, NULL));
    return *(struct horizon_query_mutex_reply *)&reply;
}
static struct horizon_query_semaphore_reply query_semaphore(unsigned tid, unsigned h) {
    struct horizon_query_semaphore_request r = { .header.req = HORIZON_REQ_QUERY_SEMAPHORE, .handle = h };
    reply_t reply;
    assert(!call(tid, &r, NULL, 0, &reply, NULL));
    return *(struct horizon_query_semaphore_reply *)&reply;
}
static unsigned wait_many(unsigned tid, const unsigned *handles, unsigned count, int all, long long timeout, int alertable) {
    struct horizon_select_request r = { .header = { .req = HORIZON_REQ_SELECT, .reply_size = 64 },
        .flags = alertable ? HORIZON_SELECT_ALERTABLE : 0, .timeout = timeout, .size = 4 + 4 * count };
    struct { unsigned char apc[HORIZON_APC_RESULT_SIZE]; int op; unsigned handles[64]; } d;
    unsigned char extra[64];
    reply_t reply;
    memset(&d, 0, sizeof(d));
    d.op = all ? HORIZON_SELECT_WAIT_ALL : HORIZON_SELECT_WAIT;
    memcpy(d.handles, handles, count * sizeof(*handles));
    r.header.request_size = HORIZON_APC_RESULT_SIZE + r.size;
    unsigned status = call(tid, &r, &d, r.header.request_size, &reply, extra);
    if (status == HORIZON_STATUS_KERNEL_APC) assert(extra[0] == 0x5a);
    else assert(((struct horizon_select_reply *)&reply)->signaled == 1);
    return status;
}
static unsigned wait_one(unsigned tid, unsigned h, long long timeout) { return wait_many(tid, &h, 1, 0, timeout, 0); }
static long long in_ms(int ms) { return -(clock_ticks() + ms * 10000LL); }
/* A thread's first call finds its thread object under the server's lock. */
static void first_call(unsigned tid) { (void)query_event(tid, 5); }

static unsigned fast_waiting(void) {
    unsigned n = 0;
    pthread_mutex_lock(&horizon_fast_lock);
    for (struct horizon_fast_waiter *w = horizon_fast_waiters; w; w = w->next) n++;
    pthread_mutex_unlock(&horizon_fast_lock);
    return n;
}
static void await_fast(unsigned count) {
    long long deadline = clock_ticks() + 50000000;
    while (fast_waiting() != count) { assert(clock_ticks() < deadline); usleep(100); }
}
static unsigned server_waiting(void) {
    unsigned n = 0;
    pthread_mutex_lock(&horizon_server_objects_mutex);
    for (struct horizon_sync_waiter *w = horizon_sync_waiters; w; w = w->next) n++;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    return n;
}
static void await_server(unsigned count) {
    long long deadline = clock_ticks() + 50000000;
    while (server_waiting() != count) { assert(clock_ticks() < deadline); usleep(100); }
}

/* A wait on a thread of its own, its first call made before it waits. */
struct job {
    unsigned tid, handles[2], count, status;
    int all, alertable, ready, done;
    long long timeout;
    void (*after)(struct job *);
    pthread_t thread;
};
static void *job_run(void *arg) {
    struct job *j = arg;
    first_call(j->tid);
    __atomic_store_n(&j->ready, 1, __ATOMIC_RELEASE);
    j->status = wait_many(j->tid, j->handles, j->count, j->all, j->timeout, j->alertable);
    if (j->after) j->after(j);
    __atomic_store_n(&j->done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static void start(struct job *j, unsigned tid, unsigned h, unsigned second, int all, int alertable) {
    memset(j, 0, sizeof(*j));
    j->tid = tid; j->handles[0] = h; j->handles[1] = second; j->count = second ? 2 : 1;
    j->all = all; j->alertable = alertable; j->timeout = INFINITE_WAIT; j->status = 0xdead;
    assert(!pthread_create(&j->thread, NULL, job_run, j));
    while (!__atomic_load_n(&j->ready, __ATOMIC_ACQUIRE)) usleep(50);
}
static int done(struct job *j) { return __atomic_load_n(&j->done, __ATOMIC_ACQUIRE); }
static void join(struct job *j) { assert(!pthread_join(j->thread, NULL)); }
static void await_done(struct job *j) {
    long long deadline = clock_ticks() + 50000000;
    while (!done(j)) { assert(clock_ticks() < deadline); usleep(100); }
    join(j);
}
static unsigned count_done(struct job *jobs, unsigned n) {
    unsigned k = 0;
    for (unsigned i = 0; i < n; i++) k += done(&jobs[i]);
    return k;
}
/* None of the n left woken in 30 ms: what a change did not release stays. */
static void stays(struct job *jobs, unsigned n, unsigned expected) {
    usleep(30000);
    assert(count_done(jobs, n) == expected);
}
static void await_count(struct job *jobs, unsigned n, unsigned expected) {
    long long deadline = clock_ticks() + 50000000;
    while (count_done(jobs, n) != expected) { assert(clock_ticks() < deadline); usleep(100); }
    stays(jobs, n, expected);
}

/* Runs fn on a thread of its own while this one holds the server's lock: it
 * must end, so nothing it did took that lock. */
struct offlock { unsigned tid; void (*fn)(unsigned); int ready, go, done; pthread_t thread; };
static void *offlock_run(void *arg) {
    struct offlock *o = arg;
    first_call(o->tid);
    __atomic_store_n(&o->ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&o->go, __ATOMIC_ACQUIRE)) usleep(50);
    o->fn(o->tid);
    __atomic_store_n(&o->done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static void without_server_lock(unsigned tid, void (*fn)(unsigned)) {
    struct offlock o = { .tid = tid, .fn = fn };
    assert(!pthread_create(&o.thread, NULL, offlock_run, &o));
    while (!__atomic_load_n(&o.ready, __ATOMIC_ACQUIRE)) usleep(50);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    __atomic_store_n(&o.go, 1, __ATOMIC_RELEASE);
    long long deadline = clock_ticks() + 50000000;
    while (!__atomic_load_n(&o.done, __ATOMIC_ACQUIRE)) {
        assert(clock_ticks() < deadline && "the fast path waited for the server's lock");
        usleep(100);
    }
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(o.thread, NULL));
}

/* 1, 2: auto-reset events; 3: a mutex; 4: a semaphore of 3; 5: a manual-reset
 * event; 6: a semaphore without a limit to speak of; 7: a thread (or a file). */
static void semantics(unsigned t) {
    unsigned previous;
    int state;
    unsigned long long ops = STAT(ops), missed = STAT(missed);
    /* 1 was set before. */
    assert(!wait_one(t, 1, 0) && wait_one(t, 1, 0) == HORIZON_STATUS_TIMEOUT);
    assert(!event_op(t, 1, HORIZON_SET_EVENT, &state) && state == 0);
    assert(!event_op(t, 1, HORIZON_SET_EVENT, &state) && state == 1);
    struct horizon_query_event_reply e = query_event(t, 1);
    assert(e.state == 1 && e.manual_reset == 0);
    assert(!event_op(t, 1, HORIZON_RESET_EVENT, &state) && state == 1);
    assert(wait_one(t, 1, 0) == HORIZON_STATUS_TIMEOUT);
    /* A pulse with nobody waiting leaves it reset. */
    assert(!event_op(t, 1, HORIZON_PULSE_EVENT, &state) && state == 0);
    assert(wait_one(t, 1, 0) == HORIZON_STATUS_TIMEOUT && !query_event(t, 1).state);
    assert(!set_event(t, 5) && !wait_one(t, 5, 0) && !wait_one(t, 5, 0));
    assert(query_event(t, 5).manual_reset == 1);
    assert(!event_op(t, 5, HORIZON_RESET_EVENT, NULL) && wait_one(t, 5, 0) == HORIZON_STATUS_TIMEOUT);
    /* The semaphore of 3. */
    assert(release_semaphore(t, 4, 0, NULL) == HORIZON_STATUS_INVALID_PARAMETER);
    assert(!release_semaphore(t, 4, 2, &previous) && previous == 0);
    assert(release_semaphore(t, 4, 2, NULL) == HORIZON_STATUS_SEMAPHORE_LIMIT_EXCEEDED);
    assert(query_semaphore(t, 4).current == 2 && query_semaphore(t, 4).max == 3);
    assert(!release_semaphore(t, 4, 1, &previous) && previous == 2);
    for (int i = 0; i < 3; i++) assert(!wait_one(t, 4, 0));
    assert(wait_one(t, 4, 0) == HORIZON_STATUS_TIMEOUT && !query_semaphore(t, 4).current);
    /* The mutex: taken twice, not given back by another, then given back. */
    assert(!wait_one(t, 3, 0) && !wait_one(t, 3, 0));
    struct horizon_query_mutex_reply m = query_mutex(t, 3);
    assert(m.count == 2 && m.owned && !m.abandoned && !query_mutex(t + 4, 3).owned);
    assert(release_mutex(t + 4, 3, &previous) == HORIZON_STATUS_MUTANT_NOT_OWNED && previous == 2);
    assert(!release_mutex(t, 3, &previous) && previous == 2);
    assert(!release_mutex(t, 3, &previous) && previous == 1);
    assert(release_mutex(t, 3, NULL) == HORIZON_STATUS_MUTANT_NOT_OWNED && !query_mutex(t, 3).count);
    /* Wait-any: the index of the first signaled; wait-all: all or nothing. */
    unsigned pair[2] = { 2, 1 };
    assert(!set_event(t, 1) && wait_many(t, pair, 2, 0, 0, 0) == 1);
    assert(!set_event(t, 2) && !set_event(t, 1) && wait_many(t, pair, 2, 0, 0, 0) == 0);
    assert(!wait_one(t, 1, 0));
    unsigned both[2] = { 1, 4 };
    assert(!set_event(t, 1) && wait_many(t, both, 2, 1, 0, 0) == HORIZON_STATUS_TIMEOUT);
    assert(query_event(t, 1).state == 1);
    assert(!release_semaphore(t, 4, 1, NULL) && !wait_many(t, both, 2, 1, 0, 0));
    assert(!query_event(t, 1).state && !query_semaphore(t, 4).current);
    /* Deadlines: the performance counter's and the system time's. */
    long long start = clock_ticks();
    assert(wait_one(t, 1, in_ms(20)) == HORIZON_STATUS_TIMEOUT && clock_ticks() - start >= 200000);
    start = clock_ticks();
    assert(wait_many(t, both, 2, 1, clock_ticks() + 200000, 0) == HORIZON_STATUS_TIMEOUT);
    assert(clock_ticks() - start >= 190000);
    assert(!horizon_fast_waiters && !objects[1].fast_links && !objects[4].fast_links && !objects[1].fast_waiters);
    assert(STAT(ops) > ops + 20 && STAT(missed) == missed);
}
static void other_owner(unsigned t) {
    assert(wait_one(t, 3, 0) == HORIZON_STATUS_TIMEOUT);
    assert(wait_one(t, 3, in_ms(10)) == HORIZON_STATUS_TIMEOUT);
}
static void abandoned(unsigned t) {
    unsigned pair[2] = { 2, 3 };
    assert(wait_many(t, pair, 2, 0, 0, 0) == HORIZON_STATUS_ABANDONED_WAIT_0 + 1);
    assert(!query_mutex(t, 3).abandoned && query_mutex(t, 3).owned);
    assert(!release_mutex(t, 3, NULL));
}
static void set_one(unsigned t) { assert(!set_event(t, 1)); }

/* As the server's handlers set it, under its lock; and under the fast one,
 * which the fast path reads it under, for TSan (horizon.c's fast path reads a
 * stale one at worst, and the change then kicks it: signal_changed). */
static void suspend(unsigned i, int value) {
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_fast_lock_take();
    more[i].thread.suspend = value;
    horizon_fast_lock_drop();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
}
static unsigned freed_before;
static void sleeping(void) {
    struct job jobs[20];
    unsigned long long slept = STAT(slept), woken = STAT(woken);

    /* Woken by a fast set while the server's lock is held elsewhere. */
    start(&jobs[0], 12, 1, 0, 0, 0);
    await_fast(1);
    without_server_lock(16, set_one);
    await_done(&jobs[0]);
    assert(!jobs[0].status && !objects[1].signaled && !horizon_fast_waiters);
    assert(STAT(slept) == slept + 1 && STAT(woken) == woken + 1);

    /* Woken by a change under the server's lock: its own handler. */
    start(&jobs[0], 12, 1, 0, 0, 0);
    await_fast(1);
    struct horizon_server_connection standard = { .tid = 4, .thread = threads };
    struct horizon_event_op_request set = { .header.req = HORIZON_REQ_EVENT_OP, .handle = 1, .op = HORIZON_SET_EVENT };
    horizon_server_current = &standard;
    assert(!horizon_server_handle_event_op(&standard, (const unsigned char *)&set));
    horizon_server_current = NULL;
    await_done(&jobs[0]);
    assert(!jobs[0].status && !objects[1].signaled);

    /* An auto-reset event: one waiter per set and per pulse. */
    start(&jobs[0], 12, 1, 0, 0, 0); start(&jobs[1], 16, 1, 0, 0, 0);
    await_fast(2);
    assert(!set_event(4, 1));
    await_count(jobs, 2, 1);
    assert(!objects[1].signaled);
    assert(!event_op(4, 1, HORIZON_PULSE_EVENT, NULL));
    await_count(jobs, 2, 2);
    assert(!objects[1].signaled);
    join(&jobs[0]); join(&jobs[1]);
    /* A manual-reset one: a pulse releases every waiter and leaves it reset. */
    start(&jobs[0], 12, 5, 0, 0, 0); start(&jobs[1], 16, 5, 0, 0, 0);
    await_fast(2);
    assert(!event_op(4, 5, HORIZON_PULSE_EVENT, NULL));
    await_count(jobs, 2, 2);
    assert(!objects[5].signaled);
    join(&jobs[0]); join(&jobs[1]);
    /* Two of three for a semaphore given two. */
    for (unsigned i = 0; i < 3; i++) start(&jobs[i], 12 + 4 * i, 4, 0, 0, 0);
    await_fast(3);
    assert(!release_semaphore(4, 4, 2, NULL));
    await_count(jobs, 3, 2);
    assert(!objects[4].count && !release_semaphore(4, 4, 1, NULL));
    await_count(jobs, 3, 3);
    for (unsigned i = 0; i < 3; i++) { join(&jobs[i]); assert(!jobs[i].status); }
    /* The mutex goes to its waiter as it is given back. */
    assert(!wait_one(4, 3, 0));
    start(&jobs[0], 12, 3, 0, 0, 0);
    await_fast(1);
    stays(jobs, 1, 0);
    assert(!release_mutex(4, 3, NULL));
    await_done(&jobs[0]);
    assert(!jobs[0].status && objects[3].mutex.owner == 12 && objects[3].mutex.count == 1);
    /* Its owner gone (its thread ended): abandoned, to a waiter for it among others. */
    without_server_lock(4, other_owner);
    start(&jobs[0], 16, 2, 3, 0, 0);
    await_fast(1);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_fast_lock_take();
    assert(horizon_mutex_abandon(&objects[3].mutex, 12));
    horizon_sync_notify_object_locked(objects + 3, 1);
    horizon_fast_lock_drop();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_done(&jobs[0]);
    assert(jobs[0].status == HORIZON_STATUS_ABANDONED_WAIT_0 + 1 && objects[3].mutex.owner == 16);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_fast_lock_take();
    assert(horizon_mutex_abandon(&objects[3].mutex, 16));
    horizon_fast_lock_drop();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    without_server_lock(4, abandoned);
    /* Wait-all: nothing taken until all are there. */
    start(&jobs[0], 12, 1, 4, 1, 0);
    await_fast(1);
    assert(!set_event(4, 1));
    stays(jobs, 1, 0);
    assert(objects[1].signaled);
    assert(!release_semaphore(4, 4, 1, NULL));
    await_done(&jobs[0]);
    assert(!jobs[0].status && !objects[1].signaled && !objects[4].count);
    /* Twenty at once, more than a thread keeps to wake after its lock. */
    /* Slices of 10 s here: a wake-up lost is not made up for by the next look. */
    __atomic_store_n(&long_sleeps, 1, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < 20; i++) start(&jobs[i], 12, 5, 0, 0, 0);
    await_fast(20);
    assert(!set_event(4, 5));
    await_count(jobs, 20, 20);
    __atomic_store_n(&long_sleeps, 0, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < 20; i++) { join(&jobs[i]); assert(!jobs[i].status); }
    assert(!event_op(4, 5, HORIZON_RESET_EVENT, NULL));

    /* A waiter of the server's lock on the object: a change goes there. */
    unsigned long long to_server = STAT(to_server);
    start(&jobs[0], 12, 1, 0, 0, 1);
    await_server(1);
    assert(!set_event(4, 1));
    await_done(&jobs[0]);
    assert(!jobs[0].status && !objects[1].signaled && STAT(to_server) == to_server + 1);
    /* So does one sleeping on the shared condition variable: a wait for a file too. */
    objects[7].type = HORIZON_SERVER_OBJECT_FILE;
    start(&jobs[0], 12, 1, 7, 0, 0);
    long long deadline = clock_ticks() + 50000000;
    for (;;) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        int sleeping = horizon_server_sleepers == 1;
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        if (sleeping) break;
        assert(clock_ticks() < deadline);
        usleep(100);
    }
    assert(__atomic_load_n(&horizon_fast_legacy, __ATOMIC_RELAXED) == 1);
    to_server = STAT(to_server);
    assert(!set_event(4, 1));
    await_done(&jobs[0]);
    assert(!jobs[0].status && STAT(to_server) == to_server + 1 && !horizon_fast_legacy);
    objects[7].type = HORIZON_SERVER_OBJECT_THREAD;

    /* A suspension sends the fast waiters to the server's lock. */
    unsigned long long kicked = STAT(kicked);
    start(&jobs[0], 12, 1, 0, 0, 0);
    await_fast(1);
    suspend(0, 1);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_server_signal_changed_locked();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_server(1);
    assert(STAT(kicked) == kicked + 1 && !fast_waiting());
    suspend(0, 0);
    assert(!set_event(4, 1));
    await_done(&jobs[0]);
    assert(!jobs[0].status);
    /* A thread stopped while it waits is sent there, not served (the server's
     * lock stops it there; this fixture has no suspension, so it takes it). */
    start(&jobs[0], 12, 1, 0, 0, 0);
    await_fast(1);
    suspend(0, 1);
    kicked = STAT(kicked);
    assert(!set_event(4, 1));
    await_done(&jobs[0]);
    assert(!jobs[0].status && STAT(kicked) == kicked + 1 && !objects[1].signaled);
    suspend(0, 0);
    /* A socket operation ready for its thread: there too, and it runs it. */
    start(&jobs[0], 8, 1, 0, 0, 0);
    await_fast(1);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    threads[1].system_apc = 1; __atomic_store_n(&horizon_asyncs.ready, 1, __ATOMIC_RELAXED);
    horizon_sync_notify_async_locked();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_done(&jobs[0]);
    assert(jobs[0].status == HORIZON_STATUS_KERNEL_APC && !threads[1].system_apc);
    /* ... and a wait starting while one is ready goes there at once. */
    threads[1].system_apc = 1;
    to_server = STAT(to_server);
    start(&jobs[0], 8, 1, 0, 0, 0);
    await_done(&jobs[0]);
    assert(jobs[0].status == HORIZON_STATUS_KERNEL_APC && STAT(to_server) == to_server + 1);
    __atomic_store_n(&horizon_asyncs.ready, 0, __ATOMIC_RELAXED);
    /* The quit: a fast waiter looks at it at least every 250 ms. */
    start(&jobs[0], 12, 1, 0, 0, 0);
    await_fast(1);
    unsigned checks = quit_checks;
    long long asked = clock_ticks();
    pthread_mutex_lock(&horizon_server_objects_mutex);
    __atomic_store_n(&wine_nx_quit_requested, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_server(1);
    assert(clock_ticks() - asked < 10000000);
    deadline = clock_ticks() + 50000000;
    for (;;) {   /* the server's lock clears it, under itself */
        pthread_mutex_lock(&horizon_server_objects_mutex);
        int asking = wine_nx_quit_requested;
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        if (!asking) break;
        assert(clock_ticks() < deadline);
        usleep(100);
    }
    assert(quit_checks == checks + 1);
    assert(!set_event(4, 1));
    await_done(&jobs[0]);
    assert(!jobs[0].status);

    /* A handle closed while a fast waiter waits: the object is kept for it
     * and given back once it has gone, under the server's lock. */
    start(&jobs[0], 12, 2, 0, 0, 0);
    await_fast(1);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_fast_forget_locked(2, objects + 2);
    objects[2].refs--;   /* what the close then does */
    assert(objects[2].refs == 1 && objects[2].fast_pins == 1 && !horizon_fast_find(2));
    horizon_fast_lock_take();
    objects[2].signaled = 1;
    horizon_sync_notify_object_locked(objects + 2, 1);
    horizon_fast_lock_drop();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_done(&jobs[0]);
    assert(!jobs[0].status && horizon_fast_released == objects + 2 && freed == freed_before);
    struct horizon_query_event_request q = { .header.req = HORIZON_REQ_QUERY_EVENT, .handle = 7 };
    reply_t reply;
    call(4, &q, NULL, 0, &reply, NULL);   /* a thread: the server's lock */
    assert(freed == freed_before + 1 && !horizon_fast_released && !objects[2].fast_pins);
    objects[2].refs = 1;
    (void)query_event(4, 2);
    assert(horizon_fast_find(2) == objects + 2);
}

/* A registry notification's event (horizon_registry_server.h), armed and
 * signaled under the server's lock. A fast change on a thread of its own just
 * before, ordered with the registry's by nothing but the fast lock: TSan
 * calls it a race unless the registry's change takes that lock too. The
 * thread stays until then: TSan may miss a race with a thread gone. */
struct beside { unsigned tid; int op, ready, go, done, leave; pthread_t thread; };
static void *beside_run(void *arg) {
    struct beside *b = arg;
    first_call(b->tid);
    __atomic_store_n(&b->ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&b->go, __ATOMIC_ACQUIRE)) usleep(50);
    assert(!event_op(b->tid, 1, b->op, NULL));
    __atomic_store_n(&b->done, 1, __ATOMIC_RELAXED);   /* relaxed: orders nothing */
    while (!__atomic_load_n(&b->leave, __ATOMIC_RELAXED)) sched_yield();
    return NULL;
}
static void registry_after_fast(int op, int arm) {
    struct beside b = { .tid = 16, .op = op };
    unsigned long long ops = STAT(ops);
    assert(!pthread_create(&b.thread, NULL, beside_run, &b));
    while (!__atomic_load_n(&b.ready, __ATOMIC_ACQUIRE)) usleep(50);
    __atomic_store_n(&b.go, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&b.done, __ATOMIC_RELAXED)) sched_yield();
    pthread_mutex_lock(&horizon_server_objects_mutex);
    if (arm) horizon_registry_arm(objects + 1);
    else horizon_registry_signal(objects + 1);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    __atomic_store_n(&b.leave, 1, __ATOMIC_RELAXED);
    assert(!pthread_join(b.thread, NULL));
    assert(STAT(ops) > ops);   /* the change was the fast path's */
}
static void registry_events(void) {
    struct job job;
    unsigned kept = freed;
    /* Armed: kept for the notification and reset, as fast waits see it. */
    assert(!set_event(4, 1));
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_registry_arm(objects + 1);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(objects[1].refs == 2 && wait_one(4, 1, 0) == HORIZON_STATUS_TIMEOUT);
    /* Signaled: its fast waiter woken as by a set, nobody kicked. */
    unsigned long long kicked = STAT(kicked), woken = STAT(woken);
    start(&job, 12, 1, 0, 0, 0);
    await_fast(1);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_registry_signal(objects + 1);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_done(&job);
    assert(!job.status && !objects[1].signaled && objects[1].refs == 1 && freed == kept);
    assert(STAT(kicked) == kicked && STAT(woken) == woken + 1);
    /* Just after fast changes: armed after a set, signaled after a reset. */
    registry_after_fast(HORIZON_SET_EVENT, 1);
    assert(!objects[1].signaled && objects[1].refs == 2);
    registry_after_fast(HORIZON_RESET_EVENT, 0);
    assert(objects[1].signaled && objects[1].refs == 1 && freed == kept);
    assert(!wait_one(4, 1, 0) && wait_one(4, 1, 0) == HORIZON_STATUS_TIMEOUT);
}

/* 2. Races. */
#define ROUNDS 1500
static int stop_kicking;
static void *kicker(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&stop_kicking, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        horizon_server_signal_changed_locked();
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        usleep(200);
    }
    return NULL;
}
struct worker { unsigned tid, n; int kind; pthread_t thread; };
static unsigned consumed4, consumed6, got, exited;
static int inside, counter, finished;
static void *race_worker(void *arg) {
    struct worker *w = arg;
    unsigned all[2] = { 4, 6 };
    first_call(w->tid);
    switch (w->kind) {
    case 0:   /* gives 6 */
        for (unsigned i = 0; i < w->n; i++) { assert(!release_semaphore(w->tid, 6, 1, NULL)); if (!(i & 7)) sched_yield(); }
        break;
    case 1:   /* takes 6 for ever */
        for (unsigned i = 0; i < w->n; i++) assert(!wait_one(w->tid, 6, INFINITE_WAIT));
        break;
    case 2:   /* takes 6, alertable every other time: the server's lock */
        for (unsigned i = 0; i < w->n; i++) assert(!wait_many(w->tid, all + 1, 1, 0, INFINITE_WAIT, i & 1));
        break;
    case 3:   /* takes 6 with short deadlines until all is taken */
        while (__atomic_load_n(&consumed6, __ATOMIC_RELAXED) < w->n) {
            unsigned s = wait_one(w->tid, 6, in_ms(1 + (w->tid >> 2) % 3));
            if (!s) __atomic_add_fetch(&consumed6, 1, __ATOMIC_RELAXED);
            else assert(s == HORIZON_STATUS_TIMEOUT);
        }
        break;
    case 4:   /* the mutex */
        for (unsigned i = 0; i < w->n; i++) {
            assert(!wait_one(w->tid, 3, INFINITE_WAIT));
            assert(!inside); inside = 1; counter++; inside = 0;
            assert(!release_mutex(w->tid, 3, NULL));
        }
        break;
    case 5:   /* one per set of the auto-reset event */
        for (;;) {
            assert(!wait_one(w->tid, 2, INFINITE_WAIT));
            if (__atomic_load_n(&finished, __ATOMIC_ACQUIRE)) break;
            __atomic_add_fetch(&got, 1, __ATOMIC_RELAXED);
        }
        __atomic_add_fetch(&exited, 1, __ATOMIC_RELEASE);
        break;
    case 6:   /* wait-all of 4 and 6 */
    case 7:   /* 4 alone */
    case 8:   /* 6 alone */
        while (__atomic_load_n(&consumed4, __ATOMIC_RELAXED) < w->n || __atomic_load_n(&consumed6, __ATOMIC_RELAXED) < w->n) {
            unsigned s = w->kind == 6 ? wait_many(w->tid, all, 2, 1, in_ms(5), 0)
                                      : wait_one(w->tid, w->kind == 7 ? 4 : 6, in_ms(5));
            if (s == HORIZON_STATUS_TIMEOUT) continue;
            assert(!s);
            if (w->kind != 8) __atomic_add_fetch(&consumed4, 1, __ATOMIC_RELAXED);
            if (w->kind != 7) __atomic_add_fetch(&consumed6, 1, __ATOMIC_RELAXED);
        }
        break;
    case 9:   /* gives 4 and 6 */
        for (unsigned i = 0; i < w->n; i++) {
            assert(!release_semaphore(w->tid, 4, 1, NULL) && !release_semaphore(w->tid, 6, 1, NULL));
            if (!(i & 3)) sched_yield();
        }
        break;
    }
    return NULL;
}
static void run(struct worker *w, unsigned count) {
    for (unsigned i = 0; i < count; i++) assert(!pthread_create(&w[i].thread, NULL, race_worker, &w[i]));
    for (unsigned i = 0; i < count; i++) assert(!pthread_join(w[i].thread, NULL));
}
static void races(int kick) {
    pthread_t kick_thread;
    if (kick) { stop_kicking = 0; assert(!pthread_create(&kick_thread, NULL, kicker, NULL)); }
    /* A semaphore's counts: three give, three take for ever. */
    struct worker a[6] = { {12, ROUNDS, 0}, {16, ROUNDS, 0}, {20, ROUNDS, 0}, {24, ROUNDS, 1}, {28, ROUNDS, 1}, {32, ROUNDS, 1} };
    run(a, 6);
    assert(!objects[6].count);
    /* Fast and server waiters on one semaphore. */
    struct worker b[4] = { {12, ROUNDS, 0}, {16, ROUNDS, 0}, {20, ROUNDS, 2}, {24, ROUNDS, 2} };
    run(b, 4);
    assert(!objects[6].count && !horizon_sync_waiters);
    /* Short deadlines against releases: nothing granted to a waiter gone. */
    consumed6 = 0;
    struct worker c[4] = { {12, ROUNDS, 0}, {16, ROUNDS, 3}, {20, ROUNDS, 3}, {24, ROUNDS, 3} };
    run(c, 4);
    assert(consumed6 == ROUNDS && !objects[6].count);
    /* The mutex excludes. */
    counter = 0;
    struct worker d[4] = { {12, ROUNDS / 2, 4}, {16, ROUNDS / 2, 4}, {20, ROUNDS / 2, 4}, {24, ROUNDS / 2, 4} };
    run(d, 4);
    assert(counter == 2 * ROUNDS && !objects[3].mutex.count);
    /* Wait-all against wait-any: everything given is taken once. */
    consumed4 = consumed6 = 0;
    objects[4].max = 1000000;
    struct worker e[4] = { {12, ROUNDS, 9}, {16, ROUNDS, 6}, {20, ROUNDS, 7}, {24, ROUNDS, 8} };
    run(e, 4);
    assert(consumed4 == ROUNDS && consumed6 == ROUNDS && !objects[4].count && !objects[6].count);
    objects[4].max = 3;
    /* One waiter per set of an auto-reset event. */
    got = 0; finished = 0; exited = 0;
    struct worker f[3] = { {12, 0, 5}, {16, 0, 5}, {20, 0, 5} };
    for (unsigned i = 0; i < 3; i++) assert(!pthread_create(&f[i].thread, NULL, race_worker, &f[i]));
    for (unsigned i = 0; i < ROUNDS / 3; i++) {
        long long deadline = clock_ticks() + 50000000;
        while (fast_waiting() + server_waiting() < 1) { assert(clock_ticks() < deadline); sched_yield(); }
        assert(!set_event(4, 2));
        while (__atomic_load_n(&got, __ATOMIC_RELAXED) != i + 1) { assert(clock_ticks() < deadline); sched_yield(); }
        if (!(i & 63)) { usleep(1000); assert(__atomic_load_n(&got, __ATOMIC_RELAXED) == i + 1); }
    }
    __atomic_store_n(&finished, 1, __ATOMIC_RELEASE);
    long long deadline = clock_ticks() + 100000000;
    while (__atomic_load_n(&exited, __ATOMIC_ACQUIRE) < 3) {
        assert(clock_ticks() < deadline);
        assert(!set_event(4, 2));
        usleep(500);
    }
    for (unsigned i = 0; i < 3; i++) assert(!pthread_join(f[i].thread, NULL));
    assert(got == ROUNDS / 3 && !event_op(4, 2, HORIZON_RESET_EVENT, NULL));
    if (kick) {
        __atomic_store_n(&stop_kicking, 1, __ATOMIC_RELEASE);
        assert(!pthread_join(kick_thread, NULL));
    }
    assert(!horizon_fast_waiters && !horizon_sync_waiters);
    for (unsigned i = 1; i < 8; i++) assert(!objects[i].fast_links && !objects[i].fast_waiters && !objects[i].waiters);
}

int main(void) {
    threads[0].thread.tid = 4; threads[1].thread.tid = 8;
    threads[0].refs = threads[1].refs = 1; threads[0].thread_next = &threads[1]; threads[1].thread_next = more;
    for (unsigned i = 0; i < MORE; i++) {
        more[i].thread.tid = 12 + 4 * i; more[i].refs = 1;
        more[i].thread_next = i + 1 < MORE ? &more[i + 1] : NULL;
    }
    for (unsigned i = 0; i < 8; i++) { objects[i].refs = 1; objects[i].id = i; handles[i].object = &objects[i]; }
    objects[1].type = objects[2].type = objects[5].type = HORIZON_SERVER_OBJECT_EVENT;
    objects[5].manual_reset = 1;
    objects[3].type = HORIZON_SERVER_OBJECT_MUTEX;
    objects[4].type = objects[6].type = HORIZON_SERVER_OBJECT_SEMAPHORE;
    objects[4].max = 3; objects[6].max = 1000000;
    objects[7].type = HORIZON_SERVER_OBJECT_THREAD;
    horizon_sync_fast_enabled = 1;

    /* Learnt by the server's lock, the first time each is asked for. */
    unsigned long long missed = STAT(missed), ops = STAT(ops);
    /* A thread's first call takes it anyway: its thread object. */
    assert(!set_event(4, 1) && STAT(missed) == missed && STAT(ops) == ops);
    assert(horizon_fast_find(1) == objects + 1);
    (void)query_event(4, 2); (void)query_event(4, 5);
    (void)query_mutex(4, 3); (void)query_semaphore(4, 4); (void)query_semaphore(4, 6);
    assert(horizon_fast_find(3) == objects + 3 && horizon_fast_find(6) == objects + 6 && !horizon_fast_find(7));
    assert(STAT(missed) == missed + 5);
    without_server_lock(4, semantics);
    assert(!wait_one(4, 3, 0));
    without_server_lock(8, other_owner);
    assert(!release_mutex(4, 3, NULL));
    /* An unknown handle, another kind, an invalid operation: the server's lock answers. */
    assert(event_op(4, 7, HORIZON_SET_EVENT, NULL) == HORIZON_STATUS_OBJECT_TYPE_MISMATCH);
    assert(event_op(4, 4, HORIZON_SET_EVENT, NULL) == HORIZON_STATUS_OBJECT_TYPE_MISMATCH);
    assert(event_op(4, 1, -1, NULL) == HORIZON_STATUS_INVALID_PARAMETER);
    /* 16385 takes the slot of 1 in the cache, and is not a handle. */
    assert(event_op(4, 16385, HORIZON_SET_EVENT, NULL) == HORIZON_STATUS_INVALID_HANDLE);
    unsigned mixed[2] = { 1, 7 };
    missed = STAT(missed);
    assert(wait_many(4, mixed, 2, 0, 0, 0) == HORIZON_STATUS_TIMEOUT && STAT(missed) == missed + 1);
    puts("fast waits: learnt by the server's lock, then events, semaphores, mutexes, queries, wait-any, wait-all "
         "and deadlines served without it");
    freed_before = freed;
    sleeping();
    puts("fast waits asleep: woken without the server's lock and by it, one per auto-reset set or pulse, all per "
         "manual pulse, semaphores, mutex hand-over and abandonment, wait-all, 20 at once; server waiters, shared "
         "sleepers, suspension, stopped threads, ready operations and the quit sent to the server's lock; a closed "
         "handle kept and given back");
    registry_events();
    puts("registry notifications: their event reset and set under the fast lock, its fast waiter woken as by a set, "
         "nobody kicked");
    races(0);
    races(1);
    puts("fast waits raced: semaphore counts, fast with server waiters, deadlines, mutex exclusion, wait-all "
         "against wait-any, one waiter per auto-reset set, and all again with waiters kicked all the while");
    return 0;
}
'''


def program(source, header_text=header, registry_text=registry):
    space = {'ROOT': root, 'SOURCE': source, '__name__': 'fixture'}
    exec(compile(prefix, 'check_horizon_fast_sync.py', 'exec'), space)
    fixture = mutate(space['fixture'], 'long sleeps', '    struct timespec ts = { ns / 1000000000, ns % 1000000000 };',
                     '    struct timespec ts = { ns / 1000000000 + (__atomic_load_n(&long_sleeps, __ATOMIC_RELAXED) ? 10 : 0),\n'
                     '                           ns % 1000000000 };')
    fixture = mutate(fixture, 'long sleeps declared', 'static int horizon_fast_futex_wait(',
                     'static int long_sleeps;\nstatic int horizon_fast_futex_wait(')
    fixture = mutate(fixture, 'free counted',
                     'static void horizon_server_free_object(struct horizon_server_object *o) { (void)o; assert(0); }',
                     'static unsigned freed;\nstatic void horizon_server_free_object(struct horizon_server_object *o) '
                     '{ assert(!o->refs && !o->fast_links); freed++; }')
    notifications = function(registry_text, 'horizon_registry_signal') + function(registry_text, 'horizon_registry_arm')
    return {'test.c': space['constants'] + '\n' + space['types'] + fixture + space['functions'] + notifications + tests,
            'horizon_sync_fast.h': header_text}


def waits_run(name, source=horizon, header_text=header, registry_text=registry):
    files = program(source, header_text, registry_text)
    for sanitizer, label in ((asan, 'asan'), (tsan, 'tsan')):
        result = compile_run(f'{name}-{label}', files, sanitizer, timeout=240)
        if result.returncode:
            return result
    return result


result = waits_run('original')
assert result.returncode == 0, result.stderr[-6000:]
print(result.stdout, end='')

header_mutants = {
    'wait-all takes before all are there': (
        '            if (!horizon_fast_signaled( waiter->links[i].object, waiter->tid )) return HORIZON_STATUS_TIMEOUT;\n',
        '            ;\n'),
    'auto-reset left set': ('        if (!object->manual_reset) object->signaled = 0;\n        return 0;',
                            '        return 0;'),
    'semaphore not taken': ('        if (object->count) object->count--;\n', ''),
    'pulse leaves it set': ('        horizon_fast_changed_locked( object, tid );\n        object->signaled = 0;\n',
                            '        horizon_fast_changed_locked( object, tid );\n'),
    'semaphore limit not kept': ('else if (count > object->max || object->count > object->max - count)',
                                 'else if (count > object->max)'),
    'server waiters left unserved': ('if (change && (object->waiters || ', 'if (change && (0 || '),
    'shared sleepers left unserved': (' || __atomic_load_n( &horizon_fast_legacy, __ATOMIC_RELAXED )))', '))'),
    'timed out waiter left queued': ('        if (!(word = waiter.word)) horizon_fast_unqueue_locked( &waiter );\n',
                                     '        word = waiter.word;\n'),
    'closed handle not kept': ('        object->fast_pins++;\n        object->refs++;\n', ''),
    'kept object never given back': ('        object->refs -= object->fast_pins;\n', ''),
    'stopped thread served': ('            if (horizon_fast_thread_stopped( waiter->thread ))\n',
                              '            if (0)\n'),
    'quit not looked at asleep': ('        if (horizon_fast_quitting()) break;\n', ''),
    'kick does nothing': ('        if (which && !which( waiter, context )) continue;\n',
                          '        if (!which || which( waiter, context ) || waiter) continue;\n'),
    'deadline never ends the sleep': ('        if (!(left = horizon_fast_time_left( timeout ))) break;\n',
                                      '        left = horizon_fast_time_left( timeout );\n'),
    'another handle of the slot served': ('    return handle && slot->handle == handle ? slot->object : NULL;',
                                          '    return handle ? slot->object : NULL;'),
    'wake-ups past 16 lost': ('    else horizon_fast_futex_wake( word );\n', ''),
    'one waiter served per change': ('        if (!changed) return;\n', '        if (changed >= 0) return;\n'),
    'a started wait not looked at under the lock': (
        '    if ((*status = horizon_fast_try_locked( &waiter )) != HORIZON_STATUS_TIMEOUT || !timeout ||',
        '    if ((*status = HORIZON_STATUS_TIMEOUT) != HORIZON_STATUS_TIMEOUT || !timeout ||'),
    'a ready operation at the start not seen': (
        '    if (thread->thread.tid != tid || horizon_fast_thread_stopped( thread ) || horizon_fast_asyncs_ready() ||',
        '    if (thread->thread.tid != tid || horizon_fast_thread_stopped( thread ) ||'),
}
horizon_mutants = {
    'server changes do not serve fast waiters': ('    if (satisfy) horizon_fast_notify_locked( object );\n', ''),
    'changes of threads do not kick': ('    horizon_fast_kick_all_locked();\n}', '}'),
    'ready operations do not kick': ('    horizon_fast_kick_locked( horizon_sync_fast_async_ready, &now );\n', ''),
    'handles never learnt': ('    if (horizon_sync_fast_enabled) horizon_sync_fast_learn_locked( request, data, data_size );\n',
                             ''),
    'fast path never asked': ('    else if (horizon_sync_fast_enabled &&\n', '    else if (0 &&\n'),
    'shared sleepers not counted': ('        if (queued <= 0) horizon_fast_legacy_add( 1 );\n', ''),
    'kept objects never looked at': ('    horizon_fast_release_locked( horizon_server_free_object );\n', ''),
    'stopped thread not asked for': (
        '    return __atomic_load_n( &thread->ending, __ATOMIC_ACQUIRE ) || thread->thread.terminated ||\n'
        '           thread->thread.suspend;',
        '    return __atomic_load_n( &thread->ending, __ATOMIC_ACQUIRE ) || thread->thread.terminated;'),
}
registry_mutants = {
    'registry signal outside the fast lock': (
        ('    horizon_fast_lock_take();\n    if (!object->signaled)\n', '    }\n    horizon_fast_lock_drop();\n'),
        ('    if (!object->signaled)\n', '    }\n')),
    'registry reset outside the fast lock': (
        '    horizon_fast_lock_take();\n    object->signaled = 0;\n    horizon_fast_lock_drop();\n',
        '    object->signaled = 0;\n'),
    'registry signal kicks every fast waiter': ('        horizon_sync_notify_object_locked( object, 1 );\n',
                                                '        horizon_server_signal_changed_locked();\n'),
    'registry signal wakes nobody': ('        horizon_sync_notify_object_locked( object, 1 );\n', ''),
    'registry event not reset': ('    object->signaled = 0;\n', ''),
}
jobs = [(f'header, {name}', pool.submit(waits_run, re.sub(r'\W+', '-', name), horizon, mutate(header, name, old, new)))
        for name, (old, new) in header_mutants.items()]
jobs += [(f'horizon.c, {name}', pool.submit(waits_run, re.sub(r'\W+', '-', name), mutate(horizon, name, old, new)))
         for name, (old, new) in horizon_mutants.items()]
jobs += [(f'horizon_registry_server.h, {name}',
          pool.submit(waits_run, re.sub(r'\W+', '-', name), horizon, header, mutate(registry, name, old, new)))
         for name, (old, new) in registry_mutants.items()]

# 3. [SYNC] fast.
report_fixture = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "horizon_sync_lock.h"
#define NX_PROF_LINE 1000
typedef uint64_t u64;
static unsigned long long armTicksToNs(u64 ticks) { return ticks; }
static char last_line[1200];
static int lines;
static void wine_nx_runtime_trace(const char *line) { snprintf(last_line, sizeof(last_line), "%s", line); lines++; }
'''
report_tests = r'''
int horizon_sync_fast_enabled;
struct nx_sync_fast_stats wine_nx_sync_fast_stats;
int main(void) {
    struct nx_sync_fast_stats *s = &wine_nx_sync_fast_stats;
    *s = (struct nx_sync_fast_stats){ 100, 100, 100, 100, 100, 100, 100, 100, 100, 100 };
    horizon_sync_fast_enabled = 1;
    fast_report(0);
    assert(!lines);
    s->ops += 1; s->waits += 2; s->at_once += 3; s->slept += 4; s->woken += 5; s->timed_out += 6; s->kicked += 7;
    s->to_server += 8; s->missed += 9; s->lock_waited += 10;
    fast_report(10000000000ull);
    assert(!strcmp(last_line, "[SYNC] fast 10s: ops=1 waits=2 at_once=3 slept=4 woken=5 timed_out=6 kicked=7 "
                              "to_server=8 missed=9 lock_waited=10"));
    s->ops += 3;
    fast_report(10000000000ull);
    assert(!strcmp(last_line, "[SYNC] fast 10s: ops=3 waits=0 at_once=0 slept=0 woken=0 timed_out=0 kicked=0 "
                              "to_server=0 missed=0 lock_waited=0") && lines == 2);
    horizon_sync_fast_enabled = 0;
    s->ops += 3;
    fast_report(10000000000ull);
    assert(lines == 2);
    puts("[SYNC] fast: deltas since the last line, counts before the first left out, only while on passed");
    return 0;
}
'''


def report_run(name, text):
    externs = between(text, "/* ... and its fast waits", 'wine_nx_sync_fast_stats __attribute__((weak));\n')
    part = externs + function(text, 'appendf') + function(text, 'fast_report')
    return compile_run('report-' + name, {'test.c': report_fixture + part + report_tests})


result = report_run('original', profile)
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new) in {
    'no deltas': ('        last[i] = now[i];\n', ''),
    'printed at the first call': (
        '    if (!interval || !&horizon_sync_fast_enabled || !horizon_sync_fast_enabled) return;\n',
        '    if (!&horizon_sync_fast_enabled || !horizon_sync_fast_enabled) return;\n'),
    'printed while off': (
        '    if (!interval || !&horizon_sync_fast_enabled || !horizon_sync_fast_enabled) return;\n',
        '    if (!interval) return;\n'),
    'counts mixed up': ('delta[4], delta[5], delta[6]', 'delta[5], delta[4], delta[6]'),
}.items():
    must_fail('[SYNC] fast, ' + name, report_run(re.sub(r'\W+', '-', name), mutate(profile, name, old, new)))


# 4. The wiring.
def wiring(horizon, runtime, private_h, profile, console, registry):
    # Off until the game starts; the header's hooks are horizon.c's.
    assert '\nint horizon_sync_fast_enabled;\n' in horizon
    assert horizon.index('#include "horizon_sync_fast.h"') < horizon.index('static int horizon_server_handle_select(')
    assert 'extern int horizon_sync_fast_enabled;' in private_h
    assert 'svcWaitForAddress( word, ArbitrationType_WaitIfEqual, 0, ns )' in function(horizon, 'horizon_fast_futex_wait')
    assert 'svcSignalToAddress( word, SignalType_Signal, 0, 1 )' in function(horizon, 'horizon_fast_futex_wake')
    # Every change of state under the server's lock holds the fast lock too.
    for name in ('horizon_server_signal_object_locked', 'horizon_server_wait_object_locked',
                 'horizon_server_handle_event_op', 'horizon_server_handle_release_mutex',
                 'horizon_server_handle_release_semaphore', 'horizon_sync_unqueue_locked',
                 'horizon_sync_queue_locked', 'horizon_sync_notify_object_locked', 'horizon_async_finish_locked',
                 'horizon_server_ioctl_start', 'horizon_server_handle_socket_get_events',
                 'horizon_server_async_create_locked', 'horizon_server_end_thread_locked'):
        body = function(horizon, name)
        assert body.count('horizon_fast_lock_take();') >= 1 and \
            body.count('horizon_fast_lock_take();') <= body.count('horizon_fast_lock_drop();'), name
    # A registry notification's event changes only through the two run above.
    assert 'if (status == HORIZON_REG_PENDING) horizon_registry_arm( entry->object );' in \
        function(registry, 'horizon_server_handle_registry')
    assert registry.count('signaled =') == 2 and \
        function(registry, 'horizon_registry_signal').count('signaled =') == 1 and \
        function(registry, 'horizon_registry_arm').count('signaled =') == 1
    assert 'horizon_fast_forget_locked( entry->handle, entry->object );' in \
        function(horizon, 'horizon_server_unlink_handle_locked')
    assert 'pthread_mutex_trylock( &horizon_fast_lock )' in function(horizon, 'horizon_server_log_waiters')
    # On by default, the setting read, handed over once Horizon sync is chosen, and said.
    assert 'static int runtime_fast_waits = 1;' in runtime
    reset = runtime.index('        runtime_fast_waits = 1;\n')
    read = runtime.index('                if (launcher_kv_get( &kv, "fast-waits", value, sizeof(value) ))\n'
                         '                    runtime_fast_waits = strcmp( value, "0" ) && strcasecmp( value, "off" );\n')
    targeted = runtime.index('    horizon_sync_targeted_wakes = runtime_targeted_wakes;\n')
    handed = runtime.index('    horizon_sync_fast_enabled = horizon_fast_sync_enabled && runtime_fast_waits;\n')
    said = runtime.index('    log_line( "[SYNC] fast waits (fast-waits): %s",\n')
    assert reset < read < targeted < handed < said
    told = runtime[said:runtime.index(');\n', said)]
    assert '"off with Standard sync"' in told and 'fast-waits=0' in told
    # [SYNC] fast with every [SYNC] lock, its counts started with the first call.
    report = function(profile, 'sync_report')
    first = report[report.index('    if (!interval)\n    {\n'):]
    assert first.index('        fast_report( 0 );\n') < first.index('        return;\n    }')
    assert report.index('    wake_report( interval );\n') < report.index('    fast_report( interval );\n')
    assert 'alone \'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sync_fast.py"\'' in console


sources = dict(horizon=horizon, runtime=runtime, private_h=private_h, profile=profile, console=console,
               registry=registry)
wiring(**sources)
print('wiring: off until the game, hooks on Horizon\'s address waits, the fast lock wherever the state changes, '
      'on by default, read, handed over after the sync mode and logged, the line with [SYNC] lock, in '
      'check-runtime-console.sh passed')
for name, (which, old, new) in {
    'on before the game': ('horizon', '\nint horizon_sync_fast_enabled;\n', '\nint horizon_sync_fast_enabled = 1;\n'),
    'not declared': ('private_h', 'extern int horizon_sync_fast_enabled;\n', ''),
    'a release outside the fast lock': ('horizon', '''    horizon_fast_lock_take();
    if (status == HORIZON_STATUS_SUCCESS)
        status = horizon_mutex_release( &object->mutex, connection->tid, &reply.prev_count );''', '''    if (status == HORIZON_STATUS_SUCCESS)
        status = horizon_mutex_release( &object->mutex, connection->tid, &reply.prev_count );'''),
    'closed handle not forgotten': ('horizon', '    horizon_fast_forget_locked( entry->handle, entry->object );\n', ''),
    'off by default': ('runtime', 'static int runtime_fast_waits = 1;', 'static int runtime_fast_waits = 0;'),
    'not reset per game': ('runtime', '        runtime_fast_waits = 1;\n', ''),
    'the setting not read': ('runtime', '"fast-waits", value', '"fast-wait", value'),
    'never handed over': ('runtime', '    horizon_sync_fast_enabled = horizon_fast_sync_enabled && runtime_fast_waits;\n', ''),
    'on with Standard sync': ('runtime', '    horizon_sync_fast_enabled = horizon_fast_sync_enabled && runtime_fast_waits;\n',
                              '    horizon_sync_fast_enabled = runtime_fast_waits;\n'),
    'not in the log': ('runtime', '    log_line( "[SYNC] fast waits (fast-waits): %s",\n', '    log_line( "[SYNC] %s",\n'),
    'line not printed': ('profile', '    fast_report( interval );\n', ''),
    'counts not started': ('profile', '        fast_report( 0 );\n', ''),
    'registry notification armed by hand': (
        'registry', 'if (status == HORIZON_REG_PENDING) horizon_registry_arm( entry->object );',
        'if (status == HORIZON_REG_PENDING) { entry->object->refs++; entry->object->signaled = 0; }'),
    'test not run': ('console', 'alone \'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sync_fast.py"\'', ''),
}.items():
    changed = dict(sources)
    changed[which] = mutate(sources[which], name, old, new)
    try:
        wiring(**changed)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: wiring, {name}')
        continue
    raise AssertionError(f'mutant survived: wiring, {name}')

for name, job in jobs:
    must_fail(name, job.result())
print(f'Fast waits check passed; scratch in {work}')
