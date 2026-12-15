#!/usr/bin/env python3
"""Targeted wakes with Standard sync (dlls/ntdll/unix/horizon.c,
horizon_server_handle_select and horizon_sync_targeted_wakes; [SYNC] wakes in
horizon-wine/source/thread_profile.c, wake_report; the game setting
targeted-wakes in launcher_settings.h, launcher.c and runtime.c).

1. The server's waits as Standard sync makes them: connection threads (not the
   client's own, no direct reply) wait in horizon.c's own select loop, cut out
   with check_horizon_fast_sync.py's fixture, under ASan/UBSan and TSan. With
   targeted wakes each waits in the queue and a change wakes only the waiters
   of its object: one signal for one event of three, no broadcast; a manual
   PulseEvent releases every waiter and an auto-reset one exactly one, the
   event left reset; a semaphore given 2 releases 2 of 3; a mutex goes to its
   waiter; wait-all takes both at once; a timeout leaves the queue; an APC wins
   over a signal for an alertable wait. Woken at once, not by the 250 ms
   recheck. Switched off, or with Horizon sync on a connection thread, the
   wait sleeps on the shared condition variable as before, and the broadcast
   wakes every sleeper there: the numbers before and after are printed. Each
   mutant of horizon.c must fail: Standard waits not queued (the old code),
   every waiter woken, a wake lost, a pulse not handed over, the switch or
   Horizon sync ignored, the counts not kept.
2. [SYNC] wakes: wake_report cut out of thread_profile.c prints the deltas
   since the last report, the counts before the first call left out, and
   targeted=on/off/horizon. Mutants must fail.
3. The wiring: off in horizon.c until the game starts, on by default, the
   setting and no-targeted-wakes.txt read, handed over after the lock boost and
   logged, the launcher's switch, the line printed with [SYNC] lock, a wait
   with no thread object left on the shared condition variable, this test in
   check-runtime-console.sh. Mutants of each must fail.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
unix = root / 'dlls/ntdll/unix'
horizon = (unix / 'horizon.c').read_text()
lock_h = (unix / 'horizon_sync_lock.h').read_text()
profile = (hw / 'source/thread_profile.c').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
launcher = (hw / 'source/launcher.c').read_text()
settings_h = (hw / 'source/launcher_settings.h').read_text()
console = (hw / 'check-runtime-console.sh').read_text()
fast_sync = (hw / 'tests/check_horizon_fast_sync.py').read_text()
work = Path(tempfile.mkdtemp(prefix='sync-wakes-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fno-omit-frame-pointer', '-pthread']
asan = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
tsan = ['-fsanitize=thread']


def compile_run(name, files, sanitizer=asan, timeout=120):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    for file, text in files.items():
        (tree / file).write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, *flags, *sanitizer, f'-I{tree}', f'-I{unix}', str(tree / 'test.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        raise RuntimeError(f'{name} does not build:\n{built.stderr}')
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
    assert source.count(old) == 1, f'{name}: {source.count(old)} matches'
    return source.replace(old, new)


def must_fail(name, run):
    # A mutant must build and then fail a check; one that does not build
    # proves nothing.
    result = run()
    assert result.returncode != 0, f'mutant survived: {name}'
    assert any(word in result.stderr for word in ('Assertion', 'ThreadSanitizer', 'AddressSanitizer')), \
        f'{name}: {result.stderr[-600:]}'
    print(f'mutant fails as it should: {name}')


# 1. The waits, with check_horizon_fast_sync.py's fixture around horizon.c's code.
prefix = fast_sync[:fast_sync.index("\ntests = r'''")]
prefix = mutate(prefix, 'fixture root', 'root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else '
                'Path(__file__).resolve().parents[2]\n', 'root = ROOT\n')
prefix = mutate(prefix, 'fixture source', 'source = (root / "dlls/ntdll/unix/horizon.c").read_text()\n',
                'source = SOURCE\n')


def standard_program(source):
    space = {'ROOT': root, 'SOURCE': source, '__name__': 'fixture'}
    exec(compile(prefix, 'check_horizon_fast_sync.py', 'exec'), space)
    # A connection thread's reply goes down its pipe: the test keeps its status.
    capture = r'''
static __thread unsigned last_status;
static int capture_reply(int fd, const void *r, size_t s, const void *d, size_t ds) {
    (void)fd; (void)s; (void)d; (void)ds;
    last_status = ((const struct horizon_server_reply_header *)r)->error; return 0;
}
#define horizon_server_write_reply capture_reply
'''
    return space['constants'] + '\n' + space['types'] + space['fixture'] + capture + space['functions'] + standard_tests


standard_tests = r'''
#define JOBS 4
struct job {
    struct horizon_server_connection conn;
    struct horizon_server_object thread;
    unsigned handles[2], count, status;
    int all, alertable, done;
    long long timeout, done_at;
    pthread_t pthread;
};
static struct job jobs[JOBS];
static struct horizon_server_connection setter = { .tid = 4, .thread = threads };

static void *standard_wait(void *arg) {
    struct job *j = arg;
    struct horizon_select_request r = { .header = { .req = HORIZON_REQ_SELECT, .reply_size = 64 },
        .flags = j->alertable ? HORIZON_SELECT_ALERTABLE : 0, .timeout = j->timeout, .size = 4 + 4 * j->count };
    struct { unsigned char apc[HORIZON_APC_RESULT_SIZE]; unsigned op, handles[2]; } d = {0};
    d.op = j->all ? HORIZON_SELECT_WAIT_ALL : HORIZON_SELECT_WAIT;
    d.handles[0] = j->handles[0]; d.handles[1] = j->handles[1];
    r.header.request_size = HORIZON_APC_RESULT_SIZE + r.size;
    horizon_server_current = &j->conn;   /* as horizon_server_thread has it */
    assert(!horizon_server_handle_select(&j->conn, (const unsigned char *)&r, (const unsigned char *)&d,
                                         HORIZON_APC_RESULT_SIZE + r.size));
    horizon_server_current = NULL;
    j->status = last_status;
    j->done_at = clock_ticks();
    __atomic_store_n(&j->done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static void start(int i, unsigned h, unsigned second, long long timeout) {
    struct job *j = &jobs[i];
    j->handles[0] = h; j->handles[1] = second; j->count = second ? 2 : 1;
    j->timeout = timeout; j->done = 0; j->status = 0xdead;
    assert(!pthread_create(&j->pthread, NULL, standard_wait, j));
}
static int done(int i) { return __atomic_load_n(&jobs[i].done, __ATOMIC_ACQUIRE); }
static void join(int i) { assert(!pthread_join(jobs[i].pthread, NULL)); }
/* Returns with the lock held once queued waiters wait in the queue and shared
 * on the shared condition variable: a waiter lets the lock go only to sleep. */
static void await_sleeping(unsigned queued, unsigned shared) {
    long long deadline = clock_ticks() + 10000000;
    for (;;) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        unsigned n = 0;
        for (struct horizon_sync_waiter *w = horizon_sync_waiters; w; w = w->next) n++;
        if (n == queued && horizon_server_sleepers == shared) return;
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        assert(clock_ticks() < deadline);
        usleep(100);
    }
}
static unsigned event_op(unsigned h, int op) {
    struct horizon_event_op_request r = { .header.req = HORIZON_REQ_EVENT_OP, .handle = h, .op = op };
    horizon_server_current = &setter;
    assert(!horizon_server_handle_event_op(&setter, (const unsigned char *)&r));
    horizon_server_current = NULL;
    return last_status;
}
static unsigned release_semaphore(unsigned h, unsigned count) {
    struct horizon_release_semaphore_request r = { .header.req = HORIZON_REQ_RELEASE_SEMAPHORE, .handle = h, .count = count };
    horizon_server_current = &setter;
    assert(!horizon_server_handle_release_semaphore(&setter, (const unsigned char *)&r));
    horizon_server_current = NULL;
    return last_status;
}
static unsigned release_mutex(unsigned h) {
    struct horizon_release_mutex_request r = { .header.req = HORIZON_REQ_RELEASE_MUTEX, .handle = h };
    horizon_server_current = &setter;
    assert(!horizon_server_handle_release_mutex(&setter, (const unsigned char *)&r));
    horizon_server_current = NULL;
    return last_status;
}
/* Woken by the change itself, not by the queue's recheck every 250 ms. */
static void done_soon(int i, long long since) {
    while (!done(i)) { assert(clock_ticks() - since < 10000000); usleep(100); }
    join(i);
    assert(jobs[i].done_at - since < 1500000);
}
static unsigned count_done(void) { unsigned n = 0; for (int i = 0; i < JOBS; i++) n += done(i); return n; }
/* n waits ended, and no more a while later. */
static void await_done(unsigned n) {
    long long deadline = clock_ticks() + 10000000;
    while (count_done() < n) { assert(clock_ticks() < deadline); usleep(100); }
    usleep(20000);
    assert(count_done() == n);
}
static struct nx_sync_wake_stats stats(void) {
    pthread_mutex_lock(&horizon_server_objects_mutex);
    struct nx_sync_wake_stats s = wine_nx_sync_wake_stats;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    return s;
}
static void settle(void) {
    pthread_mutex_lock(&horizon_server_objects_mutex);
    assert(!horizon_sync_waiters && !horizon_server_sleepers);
    for (unsigned i = 1; i < 8; i++) assert(objects[i].refs == 1 && !objects[i].waiters);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    for (int i = 0; i < JOBS; i++) jobs[i].done = 0;  /* every job joined */
}

/* One event of three set: its waiter alone is woken. Returns the threads woken. */
static unsigned long long three_events(int queued) {
    struct nx_sync_wake_stats before = stats();
    for (int i = 0; i < 3; i++) start(i, 1 + i, 0, INT64_MAX);
    await_sleeping(queued ? 3 : 0, queued ? 0 : 3);
    unsigned signals = wake_signals;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    long long set_at = clock_ticks();
    assert(!event_op(2, HORIZON_SET_EVENT));
    done_soon(1, set_at);
    assert(!jobs[1].status && !objects[2].signaled);
    if (queued) {
        await_sleeping(2, 0);
        assert(wake_signals - signals == 1);   /* one waiter signalled, */
        for (struct horizon_sync_waiter *w = horizon_sync_waiters; w; w = w->next)
            assert(!w->notified && !w->completed);   /* the others left asleep */
        pthread_mutex_unlock(&horizon_server_objects_mutex);
    } else await_sleeping(0, 2), pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!done(0) && !done(2));
    assert(!event_op(1, HORIZON_SET_EVENT) && !event_op(3, HORIZON_SET_EVENT));
    join(0); join(2);
    assert(!jobs[0].status && !jobs[2].status && !objects[1].signaled && !objects[3].signaled);
    struct nx_sync_wake_stats after = stats();
    if (queued) {
        assert(after.queued - before.queued >= 3 && after.targeted - before.targeted >= 3);
        assert(after.targeted_woken - before.targeted_woken >= 3);
        assert(after.broadcasts == before.broadcasts && after.shared == before.shared);
    } else {
        assert(after.shared - before.shared >= 3 && after.broadcasts - before.broadcasts >= 3);
        assert(after.queued == before.queued);
    }
    settle();
    return queued ? after.targeted_woken - before.targeted_woken : after.broadcast_woken - before.broadcast_woken;
}

static void queued_behaviour(void) {
    long long at;

    /* A manual-reset event pulsed: every waiter released, the event reset. */
    objects[7].manual_reset = 1;
    start(0, 7, 0, INT64_MAX); start(1, 7, 0, INT64_MAX);
    await_sleeping(2, 0); pthread_mutex_unlock(&horizon_server_objects_mutex);
    at = clock_ticks();
    assert(!event_op(7, HORIZON_PULSE_EVENT));
    done_soon(0, at); done_soon(1, at);
    assert(!jobs[0].status && !jobs[1].status && !objects[7].signaled);
    settle();
    /* An auto-reset event pulsed: one waiter, then the other at the next pulse. */
    start(0, 4, 0, INT64_MAX); start(1, 4, 0, INT64_MAX);
    await_sleeping(2, 0); pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!event_op(4, HORIZON_PULSE_EVENT));
    await_sleeping(1, 0); pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_done(1);
    assert(!objects[4].signaled);
    int first = done(0) ? 0 : 1;
    join(first);
    assert(!jobs[first].status);
    at = clock_ticks();
    assert(!event_op(4, HORIZON_PULSE_EVENT));
    done_soon(!first, at);
    assert(!jobs[!first].status && !objects[4].signaled);
    settle();
    /* A pulse with no one waiting leaves the event as it was. */
    assert(!event_op(4, HORIZON_PULSE_EVENT) && !objects[4].signaled);

    /* A semaphore given two releases two waiters of three. */
    for (int i = 0; i < 3; i++) start(i, 5, 0, INT64_MAX);
    await_sleeping(3, 0); pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!release_semaphore(5, 2));
    await_sleeping(1, 0); pthread_mutex_unlock(&horizon_server_objects_mutex);
    await_done(2);
    assert(!objects[5].count);
    assert(!release_semaphore(5, 1));
    for (int i = 0; i < 3; i++) { join(i); assert(!jobs[i].status); }
    assert(!objects[5].count);
    settle();

    /* A mutex released by its owner goes to its waiter. */
    assert(!horizon_mutex_acquire(&objects[6].mutex, setter.tid));
    start(0, 6, 0, INT64_MAX);
    await_sleeping(1, 0); pthread_mutex_unlock(&horizon_server_objects_mutex);
    at = clock_ticks();
    assert(!release_mutex(6));
    done_soon(0, at);
    assert(!jobs[0].status && objects[6].mutex.owner == jobs[0].conn.tid && objects[6].mutex.count == 1);
    memset(&objects[6].mutex, 0, sizeof(objects[6].mutex));
    settle();

    /* Wait-all: the first event alone leaves it waiting, both take both. */
    jobs[0].all = 1;
    start(0, 1, 2, INT64_MAX);
    await_sleeping(1, 0); pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!event_op(1, HORIZON_SET_EVENT));
    await_sleeping(1, 0);
    assert(objects[1].signaled && !horizon_sync_waiters->completed);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    at = clock_ticks();
    assert(!event_op(2, HORIZON_SET_EVENT));
    done_soon(0, at);
    assert(!jobs[0].status && !objects[1].signaled && !objects[2].signaled);
    jobs[0].all = 0;
    settle();

    /* A timeout ends the wait and leaves the queue. */
    start(0, 3, 0, -(clock_ticks() + 200000));
    join(0);
    assert(jobs[0].status == HORIZON_STATUS_TIMEOUT);
    settle();

    /* An alertable wait with an APC queued: the APC, the event left set. */
    jobs[0].alertable = 1;
    start(0, 3, 0, INT64_MAX);
    await_sleeping(1, 0);
    jobs[0].thread.apc = calloc(1, sizeof(*jobs[0].thread.apc));
    jobs[0].thread.apc->size = 64; jobs[0].thread.apc->call[0] = 0x3c;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    at = clock_ticks();
    assert(!event_op(3, HORIZON_SET_EVENT));
    done_soon(0, at);
    assert(jobs[0].status == HORIZON_STATUS_USER_APC && objects[3].signaled);
    assert(!event_op(3, HORIZON_RESET_EVENT));
    jobs[0].alertable = 0;
    settle();
}

int main(void) {
    union { uint64_t align; unsigned char bytes[64]; } reply;
    (void)reply;
    threads[0].thread.tid = 4; threads[1].thread.tid = 8;
    threads[0].refs = threads[1].refs = 1; threads[0].thread_next = &threads[1];
    for (unsigned i = 0; i < 8; i++) { objects[i].refs = 1; handles[i].object = &objects[i]; }
    for (unsigned i = 1; i <= 4; i++) objects[i].type = HORIZON_SERVER_OBJECT_EVENT;
    objects[5].type = HORIZON_SERVER_OBJECT_SEMAPHORE; objects[5].max = 3;
    objects[6].type = HORIZON_SERVER_OBJECT_MUTEX;
    objects[7].type = HORIZON_SERVER_OBJECT_EVENT;
    for (int i = 0; i < JOBS; i++) {
        jobs[i].thread.thread.tid = jobs[i].conn.tid = 20 + i;
        jobs[i].thread.refs = 1;
        jobs[i].conn.thread = &jobs[i].thread;   /* a connection thread: no direct reply */
    }

    /* Standard sync as it was: every sleeper woken by each change. */
    horizon_fast_sync_enabled = 0;
    horizon_sync_targeted_wakes = 0;
    unsigned long long before = three_events(0);
    /* Horizon sync's connection threads keep the shared condition variable. */
    horizon_fast_sync_enabled = 1; horizon_sync_targeted_wakes = 1;
    three_events(0);
    /* Standard sync with targeted wakes. */
    horizon_fast_sync_enabled = 0;
    unsigned long long after = three_events(1);
    assert(after >= 3 && before > after);
    queued_behaviour();
    printf("Standard sync, three waiters on three events set one by one: threads woken %llu with the shared "
           "condition variable, %llu with targeted wakes\n", before, after);
    puts("Targeted wakes: one waiter signalled per change, PulseEvent manual (all) and auto (one), semaphore 2 of 3, "
         "mutex handed over, wait-all, timeout, APC first, woken at once, off and Horizon left shared passed");
    return 0;
}
'''


def standard_run(name, source, sanitizer=asan):
    return compile_run('standard-' + name, {'test.c': standard_program(source)}, sanitizer)


for sanitizer, label in ((asan, 'asan'), (tsan, 'tsan')):
    result = standard_run('original-' + label, horizon, sanitizer)
    assert result.returncode == 0, result.stderr[-3000:]
    print(result.stdout, end='')
    print(f'(under {label})')

standard_mutants = {
    'Standard waits not queued (the code before)': (
        '''        if (queued < 0 && (connection->direct_reply ||
                           (horizon_sync_targeted_wakes && !horizon_fast_sync_enabled && connection->thread)))''',
        '''        if (queued < 0 && connection->direct_reply)'''),
    'every queued waiter woken': (
        '''    horizon_sync_notify_legacy_locked();
    /* Its state''', '''    horizon_server_signal_changed_locked();
    /* Its state'''),
    'wake lost': ('''    nx_sync_lock_add( &wine_nx_sync_wake_stats.targeted, 1 );
    pthread_cond_signal( &waiter->cond );''', '''    nx_sync_lock_add( &wine_nx_sync_wake_stats.targeted, 1 );'''),
    'pulse not handed over': ('''            object->signaled = 1;
            horizon_sync_notify_object_locked( object, 1 );
            object->signaled = 0;''', '''            object->signaled = 1;
            horizon_sync_notify_object_locked( object, 0 );
            object->signaled = 0;'''),
    'switch ignored': ('(horizon_sync_targeted_wakes && !horizon_fast_sync_enabled && connection->thread)',
                       '(!horizon_fast_sync_enabled && connection->thread)'),
    'Horizon sync ignored': ('(horizon_sync_targeted_wakes && !horizon_fast_sync_enabled && connection->thread)',
                             '(horizon_sync_targeted_wakes && connection->thread)'),
    'queued sleeps not counted': ('    nx_sync_lock_add( &wine_nx_sync_wake_stats.queued, 1 );\n', ''),
    'shared sleeps not counted': ('    nx_sync_lock_add( &wine_nx_sync_wake_stats.shared, 1 );\n', ''),
    'broadcasts not counted': ('    nx_sync_lock_add( &wine_nx_sync_wake_stats.broadcasts, 1 );\n', ''),
    'targeted wake-ups not counted': ('    nx_sync_lock_add( &wine_nx_sync_wake_stats.targeted, 1 );\n', ''),
    'queued sleeps ended by a wake not counted': (
        '        nx_sync_lock_add( &wine_nx_sync_wake_stats.targeted_woken, 1 );\n', '        ;\n'),
}
for name, (old, new) in standard_mutants.items():
    must_fail('waits, ' + name, lambda: standard_run(re.sub(r'\W+', '-', name), mutate(horizon, name, old, new)))

# 2. [SYNC] wakes.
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
struct nx_lock_boost_stats wine_nx_lock_boost_stats;
'''
report_tests = r'''
struct nx_sync_wake_stats wine_nx_sync_wake_stats;
int horizon_sync_targeted_wakes, horizon_fast_sync_enabled;
int main(void) {
    struct nx_sync_wake_stats *s = &wine_nx_sync_wake_stats;
    unsigned long long *p = wine_nx_lock_boost_stats.by_priority;
    /* Before the first report: left out. */
    *s = (struct nx_sync_wake_stats){ 100, 100, 100, 100, 100, 100 };
    p[0] = p[1] = p[2] = p[3] = 50;
    wake_report(0);
    assert(!lines);
    s->queued += 5; s->shared += 7; s->broadcasts += 2; s->broadcast_woken += 6; s->targeted += 4;
    s->targeted_woken += 3; p[NX_LOCK_WAIT_57] += 10; p[NX_LOCK_WAIT_59] += 20; p[NX_LOCK_WAIT_63] += 30;
    p[NX_LOCK_WAIT_OTHER] += 40;
    horizon_sync_targeted_wakes = 1;
    wake_report(10000000000ull);
    assert(!strcmp(last_line, "[SYNC] wakes 10s: queued=5 shared=7 all=2 all_woke=6 one=4 one_woke=3 targeted=on "
                              "libnx_waits_57=10 libnx_waits_59=20 libnx_waits_63=30 libnx_waits_other=40"));
    s->queued += 1; p[NX_LOCK_WAIT_59] += 2;
    horizon_sync_targeted_wakes = 0;
    wake_report(10000000000ull);
    assert(!strcmp(last_line, "[SYNC] wakes 10s: queued=1 shared=0 all=0 all_woke=0 one=0 one_woke=0 targeted=off "
                              "libnx_waits_57=0 libnx_waits_59=2 libnx_waits_63=0 libnx_waits_other=0"));
    horizon_fast_sync_enabled = 1;
    wake_report(10000000000ull);
    assert(strstr(last_line, " targeted=horizon ") && lines == 3);
    puts("[SYNC] wakes: deltas since the last report, counts before the first left out, on/off/horizon passed");
    return 0;
}
'''


def report_run(name, text):
    externs = between(text, '/* ... how its waits slept and were woken', 'horizon_fast_sync_enabled __attribute__((weak));\n')
    part = externs + function(text, 'appendf') + function(text, 'wake_report')
    return compile_run('report-' + name, {'test.c': report_fixture + part + report_tests})


result = report_run('original', profile)
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new) in {
    'no deltas': ('    last = now;\n    for (i = 0;', '    for (i = 0;'),
    'priorities not deltas': ('        last_priority[i] = count;\n', ''),
    'printed at the first call': ('    if (!interval) return;\n    appendf( line, 0, "[SYNC] wakes',
                                  '    appendf( line, 0, "[SYNC] wakes'),
    'Horizon sync shown as on': ('&horizon_fast_sync_enabled && horizon_fast_sync_enabled ? "horizon" :',
                                 '0 ? "horizon" :'),
    'woken mixed up': ('delta.broadcasts, delta.broadcast_woken, delta.targeted, delta.targeted_woken,',
                       'delta.broadcasts, delta.targeted_woken, delta.targeted, delta.broadcast_woken,'),
}.items():
    must_fail('[SYNC] wakes, ' + name, lambda: report_run(re.sub(r'\W+', '-', name), mutate(profile, name, old, new)))


# 3. The wiring.
def wiring(horizon, runtime, launcher, settings_h, profile, console):
    # Off in the server until the game starts.
    assert re.search(r'^int horizon_sync_targeted_wakes;$', horizon, re.M)
    select = function(horizon, 'horizon_server_handle_select')
    # A wait with no thread object yet is never queued: the wake-up looks at its thread.
    assert ('(horizon_sync_targeted_wakes && !horizon_fast_sync_enabled && connection->thread)' in select)
    assert 'struct horizon_server_object *thread = waiter->connection->thread;' in \
        function(horizon, 'horizon_sync_notify_object_locked')
    # On by default, the game's setting and its folder's file, then handed
    # over after the lock boost and said in the log.
    default = runtime.index('        runtime_targeted_wakes = 1;\n')
    read = runtime.index('            runtime_targeted_wakes = settings.targeted_wakes;\n')
    marker = runtime.index('"%.*sno-targeted-wakes.txt"')
    boost = runtime.index('    wine_nx_lock_boost_configure( runtime_lock_boost );\n')
    handed = runtime.index('    horizon_sync_targeted_wakes = runtime_targeted_wakes;\n')
    said = runtime.index('    log_line( "[SYNC] targeted wakes (targeted-wakes): %s",\n')
    assert default < runtime.index('launcher_settings_read( &kv, &settings );', default) < read < marker < boost
    assert boost < handed < said
    assert 'runtime_targeted_wakes = 0;' in runtime[marker:marker + 300]
    told = runtime[said:runtime.index(');\n', said)]
    assert 'PulseEvent' in told and 'Horizon sync queues every wait anyway' in told and '"off: ' in told
    # The launcher: on by default, a switch that turns it over, reset on.
    assert '    p->settings.targeted_wakes = 1;' in launcher
    assert 'ADD_ROW( ROW_TARGETED_WAKES, SECTION_EMULATION, "Targeted wakes",' in launcher
    assert 'p->settings.targeted_wakes = action == UI_ACTION_RESET ? 1 : !p->settings.targeted_wakes;' in launcher
    assert 'settings->targeted_wakes = launcher_setting_state( kv, "targeted-wakes" ) != 0;' in settings_h
    assert 'launcher_kv_set( kv, "targeted-wakes", settings->targeted_wakes ? NULL : "0" )' in settings_h
    # [SYNC] wakes with every [SYNC] lock, its counts started with the first call.
    report = function(profile, 'sync_report')
    first = report[report.index('    if (!interval)\n    {\n'):]
    assert first.index('        wake_report( 0 );\n') < first.index('        return;\n    }')
    assert report.index('wine_nx_runtime_trace( line );') < report.index('    wake_report( interval );\n')
    begin = function(profile, 'lock_boost_begin')
    assert begin.index('    lock_wait_counted();\n') < begin.index('    if (!enabled) return 0;')
    assert 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sync_wakes.py"' in console


sources = dict(horizon=horizon, runtime=runtime, launcher=launcher, settings_h=settings_h, profile=profile,
               console=console)
wiring(**sources)
print('wiring: off until the game, on by default, setting and file read, handed over and logged, the switch, '
      'the line with [SYNC] lock, waits with no thread left shared, in check-runtime-console.sh passed')
for name, (which, old, new) in {
    'on before the game': ('horizon', '\nint horizon_sync_targeted_wakes;\n', '\nint horizon_sync_targeted_wakes = 1;\n'),
    'a wait with no thread queued': ('horizon', '(horizon_sync_targeted_wakes && !horizon_fast_sync_enabled && connection->thread)',
                                     '(horizon_sync_targeted_wakes && !horizon_fast_sync_enabled)'),
    'off by default': ('runtime', '        runtime_targeted_wakes = 1;\n', '        runtime_targeted_wakes = 0;\n'),
    'the setting not taken': ('runtime', '            runtime_targeted_wakes = settings.targeted_wakes;\n', ''),
    'the file not looked for': ('runtime', 'runtime_targeted_wakes = 0;', 'runtime_targeted_wakes = 1;'),
    'never handed over': ('runtime', '    horizon_sync_targeted_wakes = runtime_targeted_wakes;\n', ''),
    'not in the log': ('runtime', '    log_line( "[SYNC] targeted wakes (targeted-wakes): %s",\n',
                       '    log_line( "[SYNC] %s",\n'),
    'pulse change not told': ('runtime', 'and PulseEvent now releases', 'and it now releases'),
    'no switch in the launcher': ('launcher', 'ADD_ROW( ROW_TARGETED_WAKES, SECTION_EMULATION, "Targeted wakes",',
                                  'ADD_ROW( ROW_TARGETED_WAKES, SECTION_EMULATION, "Wakes",'),
    'launcher default off': ('launcher', '    p->settings.targeted_wakes = 1;', '    p->settings.targeted_wakes = 0;'),
    'setting not read': ('settings_h', 'settings->targeted_wakes = launcher_setting_state( kv, "targeted-wakes" ) != 0;',
                         'settings->targeted_wakes = 1;'),
    'line not printed': ('profile', '    wake_report( interval );\n', ''),
    'counts not started': ('profile', '        wake_report( 0 );\n', ''),
    'waits not counted by priority': ('profile', '    lock_wait_counted();\n', ''),
    'test not run': ('console', 'TMPDIR="$build" python3 "$root/horizon-wine/tests/check_sync_wakes.py"', ''),
}.items():
    changed = dict(sources)
    changed[which] = mutate(sources[which], name, old, new)
    try:
        wiring(**changed)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: wiring, {name}')
        continue
    raise AssertionError(f'mutant survived: wiring, {name}')
print(f'Targeted wakes check passed; scratch in {work}')
