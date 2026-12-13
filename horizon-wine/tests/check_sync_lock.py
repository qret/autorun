#!/usr/bin/env python3
"""The server's object lock counted, the lock boost and the processor number
(dlls/ntdll/unix/horizon_sync_lock.h; horizon.c horizon_server_lock_counted,
horizon_server_unlock_counted, horizon_server_cond_wait_counted,
horizon_get_current_processor_number; thread.c NtGetCurrentProcessorNumber;
thread_profile.c lock_boost_begin, lock_boost_end, the wrappers of
svcArbitrateLock and svcWaitProcessWideKeyAtomic, offload_thread_locked,
restore_thread_locked, sync_report; the game setting lock-boost in
launcher_settings.h, launcher.c, runtime.c).

1. tests/sync_lock.c runs the header's rules and counters on the tree; each
   mutant of the header must fail it.
2. [SYNC] lock: horizon.c's counting, cut out of the file with its macros and
   run on pthreads: waits seen with their length, holds without the sleeps in a
   condition variable, other mutexes and uncounted holds left out, and 8 threads
   with a reader taking deltas as the report does (also under ThreadSanitizer).
   Each mutant of the source must fail.
3. The lock boost on a mocked kernel: a thread at 59 waits at 58 and is back at
   59 after, in both wrappers; other priorities, the switch off and a failed
   priority change leave it alone; the balancer and the wait never both set the
   priority (in turns, and two real threads racing); a lent priority is not
   kept as a graphics worker's own. Each mutant of the source must fail.
4. The wiring: the link wraps, the swap build's chain, the profiler's key, the
   setting read, written, handed over and switchable in the launcher, the line
   printed without the profiler, NtGetCurrentProcessorNumber without the server.
   Mutants of each must fail.
5. The processor number cut out of horizon.c on a mocked kernel, core 3 and a
   mask with a hole included (tests/horizon_threads.c has the rule's own test),
   with mutants of horizon_threads.h.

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
lock_h = (unix / 'horizon_sync_lock.h').read_text()
threads_h = (unix / 'horizon_threads.h').read_text()
horizon = (unix / 'horizon.c').read_text()
thread_c = (unix / 'thread.c').read_text()
profile = (hw / 'source/thread_profile.c').read_text()
profile_h = (hw / 'source/thread_profile.h').read_text()
swap_native = (hw / 'source/swap_native.c').read_text()
file_pages_native = (hw / 'source/file_pages_native.c').read_text()
cmake = (hw / 'CMakeLists.txt').read_text()
settings_h = (hw / 'source/launcher_settings.h').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
launcher = (hw / 'source/launcher.c').read_text()
work = Path(tempfile.mkdtemp(prefix='sync-lock-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
# Parts cut out of a file may leave a helper unused, as a mutant does on purpose.
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fno-omit-frame-pointer',
         '-pthread']
asan = ['-fsanitize=address,undefined']


def compile_run(name, files, sanitizer=asan, args=(), timeout=120):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    for file, text in files.items():
        (tree / file).parent.mkdir(parents=True, exist_ok=True)
        (tree / file).write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, *flags, *sanitizer, f'-I{tree}', str(tree / 'test.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        raise RuntimeError(f'{name} does not build:\n{built.stderr}')
    return subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=timeout)


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos] + '\n'


def between(source, start, end, inclusive=True):
    begin = source.index(start)
    stop = source.index(end, begin) + (len(end) if inclusive else 0)
    return source[begin:stop]


def mutate(source, name, old, new):
    assert source.count(old) == 1, f'{name}: {source.count(old)} matches'
    return source.replace(old, new)


def must_fail(name, run):
    # A mutant must build and then fail a check: one that does not build
    # proves nothing about the checks.
    result = run()
    assert result.returncode != 0, f'mutant survived: {name}'
    assert 'Assertion' in result.stderr or 'ThreadSanitizer' in result.stderr, f'{name}: {result.stderr[-500:]}'
    print(f'mutant fails as it should: {name}')


# 1. The headers.
unit = (hw / 'tests/sync_lock.c').read_text()


def headers(name, lock_text):
    return compile_run('headers-' + name, {
        'dlls/ntdll/unix/horizon_sync_lock.h': lock_text, 'horizon-wine/tests/sync_lock.c': unit,
        'test.c': '#include "horizon-wine/tests/sync_lock.c"\n'})


result = headers('original', lock_h)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
for name, (old, new) in {
    'any priority boosted': ('return enabled && priority == NX_LOCK_BOOST_FROM;', 'return enabled && priority >= 0;'),
    'boosted when off': ('return enabled && priority == NX_LOCK_BOOST_FROM;',
                         'return (enabled || 1) && priority == NX_LOCK_BOOST_FROM;'),
    'claim always taken': ('    return __atomic_compare_exchange_n( word, &idle, as, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED );',
                           '    (void)idle; __atomic_store_n( word, as, __ATOMIC_SEQ_CST ); return 1;'),
    'released word kept': ('    __atomic_store_n( word, NX_LOCK_BOOST_IDLE, __ATOMIC_RELEASE );', '    (void)word;'),
    'lent priority kept': ('return priority < NX_LOCK_BOOST_FROM ? NX_LOCK_BOOST_FROM : priority;', 'return priority;'),
    'waits not counted': ('    nx_sync_lock_add( &stats->waited, 1 );\n', ''),
    'wait time not counted': ('    nx_sync_lock_add( &stats->wait_ticks, ticks );\n', ''),
    'longest hold missed': ('    nx_sync_lock_peak( &stats->held_max, ticks );\n', ''),
    'place of every hold kept': ('    if (ticks > __atomic_load_n( &stats->held_max, __ATOMIC_RELAXED ))\n', '    if (1)\n'),
    'place where it ended not kept': ('        nx_sync_lock_site_store( &stats->held_max_ended, ended );\n', '        (void)ended;\n'),
    'place never starts over': (
        'delta->held_max_taken.func = __atomic_exchange_n( &stats->held_max_taken.func, NULL, __ATOMIC_RELAXED );',
        'delta->held_max_taken.func = __atomic_load_n( &stats->held_max_taken.func, __ATOMIC_RELAXED );'),
    'longest wait never starts over': ('__atomic_exchange_n( &stats->wait_max, 0, __ATOMIC_RELAXED )',
                                       '__atomic_load_n( &stats->wait_max, __ATOMIC_RELAXED )'),
    'reports from the start': ('    *last = now;\n', ''),
}.items():
    must_fail('header, ' + name, lambda: headers(re.sub(r'\W+', '-', name), mutate(lock_h, name, old, new)))

# 2. [SYNC] lock: horizon.c's counting with its macros, on pthreads.
COUNTING_END = ('#define condvarWaitTimeout( cond, mutex, timeout ) \\\n'
                '    horizon_server_cond_wait_counted( cond, mutex, timeout, __func__, __LINE__ )\n')
counting = between(horizon, 'struct nx_sync_lock_stats wine_nx_sync_lock_stats;',
                   COUNTING_END)
# The macros come after the lock and before anyone takes it; both sleeps on
# it give the lock's own Mutex, which the wrapper recognises.
assert (horizon.index('static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;') <
        horizon.index(counting) < horizon.index('pthread_mutex_lock( &horizon_server_objects_mutex )'))
assert horizon.count('condvarWaitTimeout( &horizon_server_objects_cond.cond, &horizon_server_objects_mutex.normal,') == 1
assert horizon.count('condvarWaitTimeout( &waiter->cond.cond, &horizon_server_objects_mutex.normal,') == 1
assert horizon.index(counting) < horizon.index('condvarWaitTimeout( &waiter->cond.cond,')
assert '#include "horizon_sync_lock.h"' in horizon
lock_fixture = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "horizon_sync_lock.h"
typedef uint32_t Result;
typedef uint64_t u64;
typedef pthread_cond_t CondVar;
typedef pthread_mutex_t Mutex;
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER, other = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static unsigned long long armGetSystemTick(void) {   /* ticks of a microsecond */
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
static Result condvarWaitTimeout(CondVar *c, Mutex *m, u64 ns) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += ns % 1000000000; ts.tv_sec += ns / 1000000000 + ts.tv_nsec / 1000000000; ts.tv_nsec %= 1000000000;
    return pthread_cond_timedwait(c, m, &ts) ? 0xea01 : 0;
}
'''
lock_tests = r'''
#define THREADS 8
#define ROUNDS 20000
static struct nx_sync_lock_stats seen;
static volatile int stop;
static unsigned int woke_line;
static void long_hold(void) {
    pthread_mutex_lock(&horizon_server_objects_mutex);
    usleep(20000);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
}
static void short_hold(void) {
    pthread_mutex_lock(&horizon_server_objects_mutex);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
}
static void sleep_then_hold(void) {
    pthread_mutex_lock(&horizon_server_objects_mutex);
    woke_line = __LINE__; condvarWaitTimeout(&cond, &horizon_server_objects_mutex, 1000000);
    usleep(20000);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
}
static void *holder(void *arg) {
    (void)arg;
    pthread_mutex_lock(&horizon_server_objects_mutex);
    usleep(30000);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    return NULL;
}
static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < ROUNDS; i++) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        pthread_mutex_unlock(&horizon_server_objects_mutex);
    }
    return NULL;
}
static void *reader(void *arg) {
    static struct nx_sync_lock_stats last;
    struct nx_sync_lock_stats delta;
    (void)arg;
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        nx_sync_lock_since(&wine_nx_sync_lock_stats, &last, &delta);
        seen.taken += delta.taken; seen.waited += delta.waited;
        usleep(200);
    }
    nx_sync_lock_since(&wine_nx_sync_lock_stats, &last, &delta);
    seen.taken += delta.taken; seen.waited += delta.waited;
    return NULL;
}
int main(int argc, char **argv) {
    struct nx_sync_lock_stats *s = &wine_nx_sync_lock_stats;
    pthread_t threads[THREADS], r;
    (void)argv;
    /* Taken, no wait, a hold of a few microseconds. */
    for (int i = 0; i < 100; i++) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        pthread_mutex_unlock(&horizon_server_objects_mutex);
    }
    assert(s->taken == 100 && !s->waited && !s->wait_ticks && s->held_max < 20000);
    /* Another lock is not this one. */
    pthread_mutex_lock(&other); pthread_mutex_unlock(&other);
    assert(s->taken == 100);
    /* Held 30 ms by one thread: the other waits that long. */
    assert(!pthread_create(&r, NULL, holder, NULL));
    usleep(5000);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!pthread_join(r, NULL));
    assert(s->taken == 102 && s->waited == 1 && s->wait_ticks >= 15000 && s->wait_max == s->wait_ticks);
    assert(s->held_max >= 25000);
    /* A sleep of 50 ms on a condition variable is no hold. */
    unsigned long long held = s->held_ticks;
    pthread_mutex_lock(&horizon_server_objects_mutex);
    condvarWaitTimeout(&cond, &horizon_server_objects_mutex, 50000000);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(s->taken == 103 && s->held_ticks - held < 15000);
    /* Taken where it is not counted (horizon_server_log_waiters' trylock): its hold is not either. */
    held = s->held_ticks;
    assert(!(pthread_mutex_trylock)(&horizon_server_objects_mutex));
    usleep(20000);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(s->taken == 103 && s->held_ticks == held);
    /* [SYNC] lock held_max_at=: the longest hold's own function, where it
     * took the lock and where it let it go; after waking in a condition
     * variable the hold begins at the wait. */
    {
        struct nx_sync_lock_stats last = {0}, delta;
        nx_sync_lock_since(s, &last, &delta);
        long_hold();
        short_hold();
        nx_sync_lock_since(s, &last, &delta);
        assert(delta.held_max >= 15000 && delta.held_max_taken.func && !strcmp(delta.held_max_taken.func, "long_hold"));
        assert(delta.held_max_ended.func && !strcmp(delta.held_max_ended.func, "long_hold"));
        assert(delta.held_max_ended.line == delta.held_max_taken.line + 2);
        assert(!s->held_max_taken.func && !s->held_max_ended.func);
        sleep_then_hold();
        short_hold();
        nx_sync_lock_since(s, &last, &delta);
        assert(delta.held_max >= 15000 && !strcmp(delta.held_max_taken.func, "sleep_then_hold"));
        assert(delta.held_max_taken.line == woke_line && delta.held_max_ended.line == woke_line + 2);
        held = s->held_ticks;
    }
    if (argc > 1) {  /* Under ThreadSanitizer: eight threads and a reader taking deltas. */
        unsigned long long before = s->taken, waited = s->waited;
        seen.taken = seen.waited = 0;
        nx_sync_lock_since(s, &(struct nx_sync_lock_stats){0}, &(struct nx_sync_lock_stats){0});
        assert(!pthread_create(&r, NULL, reader, NULL));
        for (int i = 0; i < THREADS; i++) assert(!pthread_create(&threads[i], NULL, worker, NULL));
        for (int i = 0; i < THREADS; i++) assert(!pthread_join(threads[i], NULL));
        __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
        assert(!pthread_join(r, NULL));
        assert(s->taken == before + THREADS * ROUNDS && seen.taken == s->taken);
        assert(s->waited > waited && s->waited <= s->taken && seen.waited == s->waited);
    }
    puts("[SYNC] lock counting: waits and their length, holds without sleeps, other locks and uncounted holds "
         "left out, deltas under contention passed");
    return 0;
}
'''


def lock_run(name, text, sanitizer=asan, args=()):
    part = between(text, 'struct nx_sync_lock_stats wine_nx_sync_lock_stats;',
                   COUNTING_END)
    part = part.replace('&horizon_server_objects_mutex.normal', '&horizon_server_objects_mutex')
    return compile_run('lock-' + name, {'horizon_sync_lock.h': lock_h, 'test.c': lock_fixture + part + lock_tests},
                       sanitizer, args)


result = lock_run('original', counting)
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
result = lock_run('tsan', counting, ['-fsanitize=thread'], ['stress'])
assert result.returncode == 0, result.stderr
print('[SYNC] lock counting: 8 threads x 20000 and a reader under ThreadSanitizer passed')
for name, (old, new) in {
    'waits not seen': ('''    if ((pthread_mutex_trylock)( mutex ))
    {
        start = armGetSystemTick();
        if ((ret = (pthread_mutex_lock)( mutex ))) return ret;
        waited = 1;
    }''', '''    if ((ret = (pthread_mutex_lock)( mutex ))) return ret;'''),
    'any mutex counted': ('    if (mutex != &horizon_server_objects_mutex) return (pthread_mutex_lock)( mutex );\n', ''),
    'hold not counted': ('''        nx_sync_lock_held_at( &wine_nx_sync_lock_stats, armGetSystemTick() - horizon_server_lock_since,
                              &horizon_server_lock_site, &ended );
        horizon_server_lock_since = 0;''', '''        (void)ended;
        horizon_server_lock_since = 0;'''),
    'place where taken not kept': ('    horizon_server_lock_site.func = func;\n', '    (void)func;\n'),
    'place where woken not kept': ('    horizon_server_lock_site = here;\n', ''),
    'place where let go not given': ('        struct nx_sync_lock_site ended = { func, line };\n',
                                     '        struct nx_sync_lock_site ended = { func, 0 * line };\n'),
    'hold start kept after release': ('''        horizon_server_lock_since = 0;
    }
    return (pthread_mutex_unlock)( mutex );''', '''    }
    return (pthread_mutex_unlock)( mutex );'''),
    'sleep counted as hold': ('''    rc = (condvarWaitTimeout)( cond, mutex, timeout );
    horizon_server_lock_since = armGetSystemTick();''', '''    rc = (condvarWaitTimeout)( cond, mutex, timeout );'''),
    'lock not counted': ('#define pthread_mutex_lock( mutex ) horizon_server_lock_counted( mutex, __func__, __LINE__ )\n', ''),
    'unlock not counted': ('#define pthread_mutex_unlock( mutex ) horizon_server_unlock_counted( mutex, __func__, __LINE__ )\n', ''),
}.items():
    must_fail('[SYNC] lock, ' + name, lambda: lock_run(re.sub(r'\W+', '-', name), mutate(counting, name, old, new)))

# 3. The lock boost on a mocked kernel.
boost_names = ('wine_nx_lock_boost_configure', 'lock_wait_counted', 'lock_boost_begin', 'lock_boost_end', 'lock_boost_arbitrate_lock',
               'lock_boost_wait_key', 'wine_nx_lock_boost_arbitrate_lock', 'wine_nx_lock_boost_wait_key',
               'offload_claimed_locked', 'offload_thread_locked', 'restore_claimed_locked', 'restore_thread_locked')
# Wrapped where the memory is kept resident (file_pages_native.c, or
# swap_native.c in the SD swap's build), which call these.
assert '__wrap_svcArbitrateLock' not in profile and '__wrap_svcWaitProcessWideKeyAtomic' not in profile
boost_fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "horizon_sync_lock.h"
#define NX_PROF_CORES 4  /* thread_profile.h: a thread's looks at its core, by core */
typedef uint64_t u64;
typedef uint32_t u32, Handle, Result;
typedef int32_t s32;
#define CUR_THREAD_HANDLE 0xffff8000u
#define R_SUCCEEDED(r) (!(r))
#define R_FAILED(r) (!!(r))
#define NX_PROF_MAX_THREADS 4
#define CUR_PROCESS_HANDLE 0xffff8001u
#define InfoType_PriorityMask 1
static u64 allowed = ~0ull;
static Result svcGetInfo(u64 *out, u32 type, Handle h, u64 sub) {
    assert(type == InfoType_PriorityMask && h == CUR_PROCESS_HANDLE && !sub);
    *out = allowed; return 0;
}
static s32 prio[8];
static u64 masks[8] = { 0, 2, 2, 2, 2, 2, 2, 2 };
static s32 cores[8] = { 0, 1, 1, 1, 1, 1, 1, 1 };
static int fail_set, fail_get;
static __thread Handle me = 1;
static s32 seen_priority;
static void (*during)(void);
static char last_line[200];
static Handle resolve(Handle h) { return h == CUR_THREAD_HANDLE ? me : h; }
static volatile int yield_after_read;
static unsigned long long get_calls, set_calls;
static Result svcGetThreadPriority(s32 *p, Handle h) {
    __atomic_add_fetch(&get_calls, 1, __ATOMIC_SEQ_CST);
    if (fail_get) return 1;
    *p = __atomic_load_n(&prio[resolve(h)], __ATOMIC_SEQ_CST);
    /* The waiter between reading its priority and setting it: the balancer's chance. */
    if (yield_after_read && h == CUR_THREAD_HANDLE) for (int i = 0; i < 5; i++) sched_yield();
    return 0;
}
static Result svcSetThreadPriority(Handle h, u32 p) {
    __atomic_add_fetch(&set_calls, 1, __ATOMIC_SEQ_CST);
    if (fail_set) return 1;
    __atomic_store_n(&prio[resolve(h)], (s32)p, __ATOMIC_SEQ_CST); return 0;
}
static Result svcGetThreadCoreMask(s32 *core, u64 *mask, Handle h) {
    *core = __atomic_load_n(&cores[resolve(h)], __ATOMIC_SEQ_CST);
    *mask = __atomic_load_n(&masks[resolve(h)], __ATOMIC_SEQ_CST); return 0;
}
static Result __real_svcSetThreadCoreMask(Handle h, s32 core, u32 mask) {
    __atomic_store_n(&cores[resolve(h)], core, __ATOMIC_SEQ_CST);
    __atomic_store_n(&masks[resolve(h)], mask, __ATOMIC_SEQ_CST); return 0;
}
#define svcSetThreadCoreMask __real_svcSetThreadCoreMask
Result __real_svcArbitrateLock(u32 owner, u32 *addr, u32 self) {
    (void)owner; (void)addr; (void)self;
    seen_priority = __atomic_load_n(&prio[me], __ATOMIC_SEQ_CST);
    if (during) during();
    return 0;
}
Result __real_svcWaitProcessWideKeyAtomic(u32 *key, u32 *tag, u32 self, u64 timeout) {
    (void)key; (void)tag; (void)self; (void)timeout;
    seen_priority = __atomic_load_n(&prio[me], __ATOMIC_SEQ_CST);
    if (during) during();
    return 0xea01;
}
static void wine_nx_runtime_trace(const char *line) { snprintf(last_line, sizeof(last_line), "%s", line); }
void horizon_follow_thread_cores(void *teb, unsigned int mask) __attribute__((weak));
'''
boost_tests = r'''
static struct nx_prof_thread registry[NX_PROF_MAX_THREADS];
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static u32 word;
static unsigned long long waits(void) { return wine_nx_lock_boost_stats.waits; }
static unsigned long long boosted(void) { return wine_nx_lock_boost_stats.boosted; }
static void lock_wait(void) { assert(!wine_nx_lock_boost_arbitrate_lock(2, &word, 1)); }
static void cond_wait(void) { assert(wine_nx_lock_boost_wait_key(&word, &word, 1, 100) == 0xea01); }
static void balancer_moves_it(void) { assert(offload_thread_locked(&registry[0]) == -1); }
static void balancer_restores_it(void) { assert(!restore_thread_locked(&registry[1], 1, 2)); }
static volatile int racing;
static void yield_a_while(void) { for (int i = 0; i < 20; i++) sched_yield(); }
static void *waiter(void *arg) {
    (void)arg;
    me = 1; self_thread = &registry[0];
    while (__atomic_load_n(&racing, __ATOMIC_ACQUIRE)) { lock_wait(); cond_wait(); }
    return NULL;
}
int main(void) {
    me = 1; prio[1] = 59;
    registry[0] = (struct nx_prof_thread){ .handle = 1, .tid = 4, .kind = 'w' };
    self_thread = &registry[0];
    four_cores_enabled = 1;

    /* Off until the settings are read. */
    lock_wait();
    assert(seen_priority == 59 && prio[1] == 59 && waits() == 1 && !boosted());
    /* By priority only once a game runs ([SYNC] wakes). */
    for (int i = 0; i < NX_LOCK_WAIT_BUCKETS; i++) assert(!wine_nx_lock_boost_stats.by_priority[i]);
    wine_nx_lock_boost_configure(1);
    assert(strstr(last_line, "[SYNC] lock boost on"));
    /* At 59: the wait at 58, back to 59, the word free again; both wrappers. */
    lock_wait();
    assert(seen_priority == 58 && prio[1] == 59 && registry[0].boost == NX_LOCK_BOOST_IDLE);
    cond_wait();
    assert(seen_priority == 58 && prio[1] == 59 && registry[0].boost == NX_LOCK_BOOST_IDLE);
    assert(waits() == 3 && boosted() == 2);
    /* Counted under the priority read before the boost: 59, not 58. */
    assert(wine_nx_lock_boost_stats.by_priority[NX_LOCK_WAIT_59] == 2);
    /* Read again only every NX_LOCK_WAIT_PRIORITY_EVERY waits of the thread. */
    prio[1] = 57; lock_wait_reads = 0;
    lock_wait();
    assert(wine_nx_lock_boost_stats.by_priority[NX_LOCK_WAIT_57] == 1);
    prio[1] = 63;
    lock_wait();
    assert(wine_nx_lock_boost_stats.by_priority[NX_LOCK_WAIT_57] == 2 && !wine_nx_lock_boost_stats.by_priority[NX_LOCK_WAIT_63]);
    lock_wait_reads = NX_LOCK_WAIT_PRIORITY_EVERY;
    lock_wait();
    assert(wine_nx_lock_boost_stats.by_priority[NX_LOCK_WAIT_63] == 1);
    prio[1] = 44; lock_wait_reads = 0;
    lock_wait();
    assert(wine_nx_lock_boost_stats.by_priority[NX_LOCK_WAIT_OTHER] == 1 && waits() == 7 && boosted() == 2);
    prio[1] = 59; lock_wait_reads = 0;
    /* Other priorities keep theirs: the server, audio, the profiler, core 3. */
    s32 others[] = { 57, 56, 36, 63, 44, 58 };
    for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        prio[1] = others[i];
        lock_wait();
        assert(seen_priority == others[i] && prio[1] == others[i]);
        cond_wait();
        assert(seen_priority == others[i] && prio[1] == others[i]);
    }
    assert(boosted() == 2);
    prio[1] = 59;
    /* A thread the profiler does not know is boosted too. */
    self_thread = NULL;
    lock_wait();
    assert(seen_priority == 58 && prio[1] == 59 && boosted() == 3);
    self_thread = &registry[0];
    /* A priority that cannot be set or read: the wait as it is, the word free. */
    fail_set = 1; lock_wait(); fail_set = 0;
    assert(seen_priority == 59 && prio[1] == 59 && registry[0].boost == NX_LOCK_BOOST_IDLE && boosted() == 3);
    fail_get = 1; lock_wait(); fail_get = 0;
    assert(seen_priority == 59 && prio[1] == 59 && boosted() == 3);
    /* The balancer setting its priority: the wait is not boosted, the word stays the balancer's. */
    registry[0].boost = NX_LOCK_BOOST_SETTING;
    lock_wait();
    assert(seen_priority == 59 && prio[1] == 59 && registry[0].boost == NX_LOCK_BOOST_SETTING);
    registry[0].boost = NX_LOCK_BOOST_IDLE;
    /* The balancer during a boosted wait: it leaves the thread where it is. */
    snprintf(registry[0].name, sizeof(registry[0].name), "wined3d_cs");
    during = balancer_moves_it;
    lock_wait();
    during = NULL;
    assert(seen_priority == 58 && prio[1] == 59 && masks[1] == 2 && !registry[0].helper);
    /* And moves it after: 63 on core 3, its own 59 to come back to. */
    assert(offload_thread_locked(&registry[0]) == 1);
    assert(prio[1] == 63 && masks[1] == 8 && registry[0].helper && registry[0].app_priority == 59);
    lock_wait();
    assert(seen_priority == 63 && prio[1] == 63);
    assert(restore_thread_locked(&registry[0], 1, 2) && prio[1] == 59 && masks[1] == 2 && !registry[0].helper);
    /* A Wine thread read at 58 or 57 lends it from a waiter: its own is 59. */
    registry[1] = (struct nx_prof_thread){ .handle = 2, .tid = 8, .kind = 'w' };
    prio[2] = 58;
    assert(offload_thread_locked(&registry[1]) == 1 && registry[1].app_priority == 59 && prio[2] == 63);
    /* A helper whose word is taken is not restored now. */
    registry[1].boost = NX_LOCK_BOOST_WAITING;
    balancer_restores_it();
    assert(prio[2] == 63 && masks[2] == 8 && registry[1].helper);
    registry[1].boost = NX_LOCK_BOOST_IDLE;
    assert(restore_thread_locked(&registry[1], 1, 2) && prio[2] == 59);
    /* A server thread (57) is never boosted, so it does not ask its priority
     * on its waits; the wait is still counted. A Wine thread at 59 still is. */
    {
        struct nx_prof_thread *was = self_thread;
        unsigned long long gets = get_calls, sets = set_calls, before = waits(), up = boosted();
        registry[3] = (struct nx_prof_thread){ .handle = 4, .tid = 0, .kind = 's' };
        me = 4; prio[4] = 57; self_thread = &registry[3]; lock_wait_reads = 1;
        for (int i = 0; i < 100; i++) { lock_wait(); cond_wait(); }
        assert(get_calls == gets && set_calls == sets && seen_priority == 57 && prio[4] == 57);
        assert(waits() == before + 200 && boosted() == up && registry[3].boost == NX_LOCK_BOOST_IDLE);
        me = 1; self_thread = was; lock_wait_reads = 1;
        lock_wait();
        assert(get_calls == gets + 1 && seen_priority == 58 && prio[1] == 59 && boosted() == up + 1);
        lock_wait_reads = 0;
    }
    /* The compositor's own priority stays its own. */
    registry[2] = (struct nx_prof_thread){ .handle = 3, .kind = 'c' };
    prio[3] = 57;
    assert(offload_thread_locked(&registry[2]) == 1 && registry[2].app_priority == 57);
    /* Off again. */
    wine_nx_lock_boost_configure(0);
    assert(strstr(last_line, "[SYNC] lock boost off (lock-boost=0)"));
    lock_wait();
    assert(seen_priority == 59 && prio[1] == 59);
    /* A process not allowed 58: never boosted, and the log says why. */
    allowed = ~(1ull << 58);
    wine_nx_lock_boost_configure(1);
    assert(strstr(last_line, "[SYNC] lock boost unavailable"));
    lock_wait();
    assert(seen_priority == 59 && prio[1] == 59);
    allowed = ~0ull;
    wine_nx_lock_boost_configure(1);

    /* Two real threads: the waiter, and the balancer moving it to core 3 and
     * back. Whenever both have stopped, a helper is at 63 and anyone else at 59. */
    during = yield_a_while;
    yield_after_read = 1;
    for (int round = 0; round < 40; round++) {
        pthread_t t;
        __atomic_store_n(&racing, 1, __ATOMIC_RELEASE);
        assert(!pthread_create(&t, NULL, waiter, NULL));
        for (int i = 0; i < 200; i++) {
            pthread_mutex_lock(&registry_mutex);
            if (!registry[0].helper) offload_thread_locked(&registry[0]);
            else restore_thread_locked(&registry[0], 1, 2);
            pthread_mutex_unlock(&registry_mutex);
            sched_yield();
        }
        __atomic_store_n(&racing, 0, __ATOMIC_RELEASE);
        assert(!pthread_join(t, NULL));
        assert(registry[0].boost == NX_LOCK_BOOST_IDLE);
        assert(registry[0].helper ? prio[1] == 63 && masks[1] == 8 : prio[1] == 59 && masks[1] == 2);
    }
    puts("lock boost: 58 for the wait and 59 after in both wrappers, other priorities and failures left alone, "
         "the balancer and the wait in turns, lent priorities not kept passed");
    return 0;
}
'''


def boost_run(name, text):
    shapes = between(text, 'enum nx_shader_affinity', '/* horizon.c:', inclusive=False)
    part = shapes + 'static __thread struct nx_prof_thread *self_thread;\nstatic int four_cores_enabled;\n'
    part += 'static int lock_boost_enabled;\nstruct nx_lock_boost_stats wine_nx_lock_boost_stats;\n'
    part += between(text, 'static int lock_waits_by_priority;', 'static __thread int lock_wait_bucket;\n')
    part += ''.join(function(text, f) for f in boost_names)
    return compile_run('boost-' + name, {'horizon_sync_lock.h': lock_h, 'test.c': boost_fixture + part + boost_tests},
                       asan)


result = boost_run('original', profile)
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new) in {
    'not back to 59': ('    svcSetThreadPriority( CUR_THREAD_HANDLE, NX_LOCK_BOOST_FROM );\n', ''),
    'every priority boosted': ('        !nx_lock_boost_wanted( enabled, priority ) ||\n', ''),
    'boosted when off': ('    if (!enabled) return 0;\n'
                         '    if (thread && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_WAITING )) return 0;\n'
                         '    if (R_FAILED( svcGetThreadPriority( &priority, CUR_THREAD_HANDLE ) ) ||\n'
                         '        !nx_lock_boost_wanted( enabled, priority ) ||\n',
                         '    (void)enabled;\n'
                         '    if (thread && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_WAITING )) return 0;\n'
                         '    if (R_FAILED( svcGetThreadPriority( &priority, CUR_THREAD_HANDLE ) ) ||\n'
                         '        !nx_lock_boost_wanted( 1, priority ) ||\n'),
    'no claim by the waiting thread': ('    if (thread && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_WAITING )) return 0;\n', ''),
    'priority read before the claim': (
        '    if (!enabled) return 0;\n'
        '    if (thread && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_WAITING )) return 0;\n'
        '    if (R_FAILED( svcGetThreadPriority( &priority, CUR_THREAD_HANDLE ) ) ||\n'
        '        !nx_lock_boost_wanted( enabled, priority ) ||\n',
        '    if (!enabled || R_FAILED( svcGetThreadPriority( &priority, CUR_THREAD_HANDLE ) ) ||\n'
        '        !nx_lock_boost_wanted( enabled, priority )) return 0;\n'
        '    if (thread && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_WAITING )) return 0;\n'
        '    if (\n'),
    'word kept after the wait': ('    svcSetThreadPriority( CUR_THREAD_HANDLE, NX_LOCK_BOOST_FROM );\n'
                                 '    if (thread) nx_lock_boost_release( &thread->boost );\n',
                                 '    svcSetThreadPriority( CUR_THREAD_HANDLE, NX_LOCK_BOOST_FROM );\n'
                                 '    (void)thread;\n'),
    'word kept when the priority cannot be set': ('        if (thread) nx_lock_boost_release( &thread->boost );\n'
                                                  '        return 0;\n', '        return 0;\n'),
    'condition variable not boosted': ('    int boosted = lock_boost_begin();\n'
                                       '    Result rc = __real_svcWaitProcessWideKeyAtomic',
                                       '    int boosted = 0;\n    Result rc = __real_svcWaitProcessWideKeyAtomic'),
    'balancer ignores the word': ('    if (!nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_SETTING )) return -1;\n', ''),
    'restore ignores the word': ('    if (helper && !nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_SETTING )) return 0;\n', ''),
    'lent priority kept': ("    if (thread->kind == 'w') thread->app_priority = nx_lock_boost_base( thread->app_priority );\n", ''),
    'server thread asks its priority': ("    if (thread && thread->kind == 's') return 0;\n", ''),
    'Wine thread taken for a server one': ("    if (thread && thread->kind == 's') return 0;\n",
                                           "    if (thread && thread->kind != 'c') return 0;\n"),
    '58 used where not allowed': ('!(priorities & (1ull << NX_LOCK_BOOST_TO))', '!(priorities & 1)'),
    'waits by priority before the game': ('    if (!__atomic_load_n( &lock_waits_by_priority, __ATOMIC_RELAXED )) return;\n', ''),
    'priority never read again': ('if (!(lock_wait_reads++ % NX_LOCK_WAIT_PRIORITY_EVERY))', 'if (!lock_wait_reads++)'),
    'counted under another priority': ('? nx_lock_wait_bucket( priority ) : NX_LOCK_WAIT_OTHER;',
                                 '? nx_lock_wait_bucket( priority - 1 ) : NX_LOCK_WAIT_OTHER;'),
    'never armed': ('    __atomic_store_n( &lock_waits_by_priority, 1, __ATOMIC_RELAXED );\n', ''),
}.items():
    must_fail('lock boost, ' + name, lambda: boost_run(re.sub(r'\W+', '-', name), mutate(profile, name, old, new)))

# 4. The wiring.
def wiring(cmake, swap_native, file_pages_native, profile, profile_h, runtime, launcher, horizon, thread_c):
    always = between(cmake, 'target_link_options(wine-nx-runtime PRIVATE -Wl,--gc-sections -Wl,--wrap=svcCreateThread',
                     ')\n')
    assert '-Wl,--wrap=svcArbitrateLock' in always and '-Wl,--wrap=svcWaitProcessWideKeyAtomic' in always
    swap_list = between(cmake, 'foreach(symbol threadCreate threadClose', 'endforeach()')
    assert 'svcArbitrateLock ' not in swap_list and 'svcWaitProcessWideKeyAtomic' not in swap_list
    assert 'rc = wine_nx_lock_boost_arbitrate_lock( owner, addr, self );' in swap_native
    assert 'rc = wine_nx_lock_boost_wait_key( key, tag, self, timeout );' in swap_native
    assert '__real_svcArbitrateLock' not in swap_native and '__real_svcWaitProcessWideKeyAtomic' not in swap_native
    # Every other build wraps the two in file_pages_native.c, which calls the boost.
    assert 'return wine_nx_lock_boost_arbitrate_lock( owner, addr, self );' in file_pages_native
    assert 'return wine_nx_lock_boost_wait_key( key, tag, self, timeout );' in file_pages_native
    assert '__real_svcArbitrateLock' not in file_pages_native and '__real_svcWaitProcessWideKeyAtomic' not in file_pages_native
    # The profiler keys a lock wait by the wrapper's caller, and goes on from there.
    assert ('if (nx_prof_svc_wrapped( svc ) && count > 1 && callers[0] == ctx->lr) wrapped = 1;' in profile and
            'key = nx_prof_svc_key( svc, (wrapped ? callers[1] : ctx->lr) - runtime_base );' in profile and
            'callers[0] == ctx->lr ? 1 + wrapped : 0' in profile)
    # [SYNC] lock with every report, profiler or not.
    report = function(profile, 'wine_nx_thread_report')
    assert re.search(r'\n    sync_report\( interval \);\n    if \(profiling\) server_report\(\);', report)
    sync = function(profile, 'sync_report')
    assert (' held_max_at=%s:%u held_max_end=%s:%u", lock.held_max_taken.func,' in sync and
            '    if (lock.held_max && lock.held_max_taken.func)\n' in sync)
    # The first call, which prints nothing, starts the counts.
    assert report.index('        sync_report( 0 );') < report.index('    /* tid, w (Wine) or s (server connection)')
    # The setting: on by default, read, handed over after the cores are set up.
    default = runtime.index('        runtime_lock_boost = 1;\n')
    read = runtime.index('            runtime_lock_boost = settings.lock_boost;\n')
    spread = runtime.index('    wine_nx_thread_configure_spread( runtime_thread_spread );\n')
    boost = runtime.index('    wine_nx_lock_boost_configure( runtime_lock_boost );\n')
    assert default < runtime.index('launcher_settings_read( &kv, &settings );', default) < read < spread < boost
    assert 'ADD_ROW( ROW_LOCK_BOOST, SECTION_EMULATION, "Boost lock waits",' in launcher
    assert 'p->settings.lock_boost = action == UI_ACTION_RESET ? 1 : !p->settings.lock_boost;' in launcher
    assert '    p->settings.lock_boost = 1;' in launcher
    # The processor number from the kernel, before any of the server's ways.
    nt = function(thread_c, 'NtGetCurrentProcessorNumber')
    first = nt.index('#ifdef __SWITCH__\n    return horizon_get_current_processor_number();\n#endif\n')
    assert first < nt.index('NtQueryInformationThread( GetCurrentThread(), ThreadAffinityMask')
    number = function(horizon, 'horizon_get_current_processor_number')
    assert 'svcGetCurrentProcessorNumber()' in number and 'horizon_thread_processor_index(' in number
    assert '__atomic_add_fetch( &wine_nx_processor_number_calls, 1, __ATOMIC_RELAXED );' in number
    assert 'extern unsigned long long wine_nx_processor_number_calls __attribute__((weak));' in profile
    assert 'static inline int nx_prof_svc_wrapped( int svc )' in profile_h


sources = dict(cmake=cmake, swap_native=swap_native, file_pages_native=file_pages_native, profile=profile, profile_h=profile_h, runtime=runtime,
               launcher=launcher, horizon=horizon, thread_c=thread_c)
wiring(**sources)
wiring_mutants = {
    'lock not wrapped': ('cmake', '-Wl,--wrap=svcArbitrateLock ', ''),
    'condition variable not wrapped': ('cmake', ' -Wl,--wrap=svcWaitProcessWideKeyAtomic', ''),
    'swap build skips the boost': ('swap_native', 'rc = wine_nx_lock_boost_arbitrate_lock( owner, addr, self );',
                                   'rc = __real_svcArbitrateLock( owner, addr, self );'),
    'file pages build skips the boost': ('file_pages_native', 'return wine_nx_lock_boost_arbitrate_lock( owner, addr, self );',
                                         'return __real_svcArbitrateLock( owner, addr, self );'),
    'profile keyed by the wrapper': ('profile', 'key = nx_prof_svc_key( svc, (wrapped ? callers[1] : ctx->lr) - runtime_base );',
                                     'key = nx_prof_svc_key( svc, ctx->lr - runtime_base );'),
    'line only with the profiler': ('profile', '    sync_report( interval );\n    if (profiling) server_report();',
                                    '    if (profiling) sync_report( interval );\n    if (profiling) server_report();'),
    'place not printed': ('profile', ' held_max_at=%s:%u held_max_end=%s:%u", lock.held_max_taken.func,',
                          ' held_max_end=%s:%u", lock.held_max_taken.func,'),
    'counts from the start': ('profile', '        sync_report( 0 );  /* the first call starts the counts */\n', ''),
    'off by default': ('runtime', '        runtime_lock_boost = 1;\n', '        runtime_lock_boost = 0;\n'),
    'the setting not taken': ('runtime', '            runtime_lock_boost = settings.lock_boost;\n', ''),
    'never handed over': ('runtime', '    wine_nx_lock_boost_configure( runtime_lock_boost );\n', ''),
    'no switch in the launcher': ('launcher', 'ADD_ROW( ROW_LOCK_BOOST, SECTION_EMULATION, "Boost lock waits",',
                                  'ADD_ROW( ROW_LOCK_BOOST, SECTION_EMULATION, "Lock waits",'),
    'processor number from the server': ('thread_c', '    return horizon_get_current_processor_number();\n', ''),
    'processor number not counted': ('horizon', '    __atomic_add_fetch( &wine_nx_processor_number_calls, 1, __ATOMIC_RELAXED );\n', ''),
}
for name, (which, old, new) in wiring_mutants.items():
    changed = dict(sources)
    changed[which] = mutate(sources[which], name, old, new)
    try:
        wiring(**changed)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: wiring, {name}')
        continue
    raise AssertionError(f'mutant survived: wiring, {name}')

# 5. The profiler's rule for the two wrapped calls, and the processor number
# on a mocked kernel, cut out of horizon.c.
def probe(name, threads_text):
    text = r'''
#include <assert.h>
#include <stdio.h>
#include "thread_profile.h"
#include "horizon_threads.h"
typedef unsigned long ULONG_PTR;
static unsigned long long wine_nx_processor_number_calls;
static unsigned int core, cores = 3;
static ULONG_PTR mask = 7;
static unsigned int svcGetCurrentProcessorNumber(void) { return core; }
static ULONG_PTR horizon_get_system_affinity_mask(void) { return mask; }
static unsigned int horizon_get_processor_count(void) { return cores; }
''' + function(horizon, 'horizon_get_current_processor_number').replace(
        'unsigned int horizon_get_current', 'static unsigned int horizon_get_current') + r'''
int main(void) {
    assert(nx_prof_svc_wrapped(0x1a) && nx_prof_svc_wrapped(0x1c));
    assert(!nx_prof_svc_wrapped(0x18) && !nx_prof_svc_wrapped(0x1b) && !nx_prof_svc_wrapped(0x1d) &&
           !nx_prof_svc_wrapped(0x34));
    for (core = 0; core < 3; core++) assert(horizon_get_current_processor_number() == core);
    core = 3;
    assert(horizon_get_current_processor_number() < 3);
    /* Cores 1 and 2 only: processors 0 and 1. */
    mask = 6; cores = 2;
    core = 1; assert(horizon_get_current_processor_number() == 0);
    core = 2; assert(horizon_get_current_processor_number() == 1);
    core = 3; assert(horizon_get_current_processor_number() < 2);
    assert(wine_nx_processor_number_calls == 7);
    puts("profiler rule for wrapped lock waits and processor numbers (core 3 and a mask with a hole) passed");
    return 0;
}
'''
    return compile_run('probe-' + name, {'thread_profile.h': profile_h, 'horizon_threads.h': threads_text,
                                         'test.c': text})


result = probe('original', threads_h)
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new) in {
    'core 3 out of range': ('    return core % count;\n}', '    return core;\n}'),
    'processors not numbered by the mask': ('return (unsigned int)__builtin_popcountll( below );',
                                            'return (unsigned int)(core + 0 * below);'),
}.items():
    must_fail('processor number, ' + name, lambda: probe(re.sub(r'\W+', '-', name), mutate(threads_h, name, old, new)))
print(f'Sync lock check passed; scratch in {work}')
