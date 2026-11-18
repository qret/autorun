#!/usr/bin/env python3
"""The server pool of horizon.c (Horizon sync), as it is, on the host: the
request pipes' on_data, the pool's queue, its workers, the count of workers
blocked inside a request and the spare, linger and trim rules, with a stand-in
for the request handlers (horizon_server_serve_one).

Clients send numbered requests and wait for each reply; the checks are that
every request is served once and in order, never by two workers at once, that
two workers serve them all while nothing blocks, that requests which wait
inside the server (the start gate of a suspended thread, another thread's
context) make the pool grow until the one that lets them go is served instead
of standing still, that the extra workers end after their idle slices or at
once when a thread creation asks, that data already in a pipe when its client
joins is served, and that a client that ends is finished once, its pipe
released. Run under ASan and UBSan, then TSan.

An argument names another tree to read (a mutant)."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def block(signature, semicolon=False):
    """The definition that starts with signature, not a declaration of it."""
    start = source.index(signature)
    while source.find(';', start) < source.index('{', start) and not semicolon:
        start = source.index(signature, start + 1)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    if semicolon:
        end = source.index(';', end) + 1
    return source[start:end] + '\n'


def define(name):
    return re.search(r'^#define ' + name + r' .*', source, re.M).group(0) + '\n'


pool_state = re.search(r'^static struct\n\{\n    pthread_mutex_t mutex;\n    pthread_cond_t cond;\n'
                       r'    struct horizon_server_connection \*head.*?^\} horizon_server_pool = [^;]*;',
                       source, re.M | re.S).group(0) + '\n'
pool_locals = '\n'.join(re.findall(r'^static __thread [\w ]+ horizon_server_pool_\w+;', source, re.M)) + '\n'

pipe_types = (define('HORIZON_PIPE_BUFFER_SIZE') + block('struct horizon_pipe\n{', True) +
              block('struct horizon_pipe_file\n{', True))
pieces = (define('HORIZON_SERVER_WAIT_SLICE') + define('HORIZON_SERVER_POOL_SPARE') +
          pool_state + pool_locals + 'static void horizon_server_pool_start_worker( void );\n' +
          'static void horizon_server_pool_blocking_locked( void );\n' +
          block('static void horizon_server_sleep_locked(') +
          block('static void horizon_cond_wait_quit(') +
          block('static int horizon_pipe_close_r(') + block('static ssize_t horizon_pipe_write_r(') +
          block('static ssize_t horizon_pipe_read_r(') +
          block('static void horizon_server_finish_connection(') +
          define('HORIZON_SERVER_POOL_SLICE_NS') + define('HORIZON_SERVER_POOL_LINGER_NS') +
          'static void *horizon_server_pool_thread( void *param );\n' +
          ''.join(block('static ' + name + '(') for name in (
              'int horizon_server_pool_enabled', 'void horizon_server_pool_start_worker',
              'void horizon_server_pool_append_locked', 'int horizon_server_pool_ready',
              'void horizon_server_pool_blocking_locked', 'void horizon_server_pool_trim',
              'int horizon_server_pool_add', 'void horizon_server_pool_wait_locked',
              'void *horizon_server_pool_thread')))
pieces = pieces.replace('&horizon_server_objects_cond.cond', '&horizon_server_objects_cond').replace(
    '&horizon_server_objects_mutex.normal', '&horizon_server_objects_mutex')

fixture = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "horizon_sync_lock.h"
#define min(a, b) ((a) < (b) ? (a) : (b))
typedef uint64_t u64;
struct nx_sync_wake_stats wine_nx_sync_wake_stats;
typedef long LONG;
struct _reent;
static void horizon_set_reent_errno(struct _reent *r, int e) { (void)r; errno = e; }
@PIPES@

struct horizon_server_connection {
    int request_fd, reply_fd, wait_fd;
    unsigned tid;
    void *thread;
    struct horizon_pipe *request_pipe;
    struct horizon_server_connection *pool_next;
    int pooled, pool_queued;
    /* the test's */
    int serving, served;
    unsigned next_seq;
    sem_t reply;
};
static __thread struct horizon_server_connection *horizon_server_current;
static int horizon_fast_sync_enabled = 1;
static __thread int horizon_thread_essential;
static struct { LONG connections; } horizon_lifecycle;
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t horizon_server_objects_cond = PTHREAD_COND_INITIALIZER;
static unsigned int horizon_server_sleepers;
static void (*wine_nx_thread_register)(char, unsigned, void *);
static void (*wine_nx_thread_unregister)(void);
#define CUR_THREAD_HANDLE 0
static void svcSetThreadPriority(int handle, int priority) { (void)handle; (void)priority; }
static int traces;
static void wine_nx_runtime_trace(const char *line) { (void)line; __atomic_add_fetch(&traces, 1, __ATOMIC_RELAXED); }
static unsigned long long armGetSystemTick(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000ull + ts.tv_nsec;
}
static unsigned long long armTicksToNs(unsigned long long ticks) { return ticks; }
/* condvarWaitTimeout as libnx has it: ns. */
static unsigned condvarWaitTimeout(pthread_cond_t *cond, pthread_mutex_t *mutex, u64 ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ns / 1000000000ull; ts.tv_nsec += ns % 1000000000ull;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(cond, mutex, &ts) ? 0xea01 : 0;
}

/* Pipes by fd: the read end of client i is fd 100+i. */
#define CLIENTS 25
static struct horizon_pipe *pipes[CLIENTS];
static struct horizon_pipe *horizon_pipe_from_fd(int fd) {
    return fd >= 100 && fd < 100 + CLIENTS ? pipes[fd - 100] : NULL;
}
static int pipes_released;
static void horizon_pipe_release(struct horizon_pipe *pipe) {
    int gone;
    pthread_mutex_lock(&pipe->mutex);
    gone = !--pipe->refs;
    pthread_mutex_unlock(&pipe->mutex);
    if (!gone) return;
    pthread_mutex_destroy(&pipe->mutex);
    free(pipe);
    __atomic_add_fetch(&pipes_released, 1, __ATOMIC_ACQ_REL);
}
/* The ends of each client's request pipe, the test's own: a connection is
 * freed once finished. */
static struct horizon_pipe_file *read_files[CLIENTS], *write_files[CLIENTS];
static int closes;
static int test_close(int fd);
#define close test_close
static int ended_threads;
static void horizon_server_end_thread_locked(struct horizon_server_connection *c) {
    assert(c->thread); ended_threads++;
}
struct horizon_zombie { struct horizon_zombie *next; pthread_t thread; };
static struct horizon_zombie_list { pthread_mutex_t lock; struct horizon_zombie *head; } horizon_server_zombies =
    { PTHREAD_MUTEX_INITIALIZER, NULL };
static void horizon_zombie_reap(struct horizon_zombie_list *list) { (void)list; }
static void horizon_zombie_push(struct horizon_zombie_list *list, struct horizon_zombie *zombie, pthread_t thread) {
    pthread_mutex_lock(&list->lock);
    zombie->thread = thread; zombie->next = list->head; list->head = zombie;
    pthread_mutex_unlock(&list->lock);
}
static int horizon_server_serve_one(struct horizon_server_connection *connection);
'''

tests = r'''
#undef close
static int test_close(int fd) {
    assert(fd >= 100 && fd < 100 + CLIENTS && read_files[fd - 100]);
    __atomic_add_fetch(&closes, 1, __ATOMIC_RELAXED);
    return horizon_pipe_close_r(NULL, &read_files[fd - 100]);
}

enum { OP_PLAIN, OP_BLOCK, OP_RELEASE };
struct request { unsigned client, seq, op, gate; };
#define GATES 4
static int gates[GATES];
static int peak_workers, served_total, blocked_seen;

static int read_exact(struct horizon_server_connection *c, void *buffer, size_t size) {
    size_t done = 0;
    while (done < size) {
        ssize_t n = horizon_pipe_read_r(NULL, &read_files[c->tid], (char *)buffer + done, size - done);
        if (n <= 0) return 0;
        done += n;
    }
    return 1;
}

/* The handlers' stand-in: one request, in order, by one worker at a time; a
 * blocking one waits like the start gate does, under the objects lock. */
static int horizon_server_serve_one(struct horizon_server_connection *c) {
    struct request r;
    assert(horizon_server_current == c && horizon_server_pool_worker);
    if (!read_exact(c, &r, sizeof(r))) return 0;
    assert(!__atomic_exchange_n(&c->serving, 1, __ATOMIC_ACQ_REL));
    assert(r.client == c->tid && r.seq == c->next_seq);
    c->next_seq++;
    pthread_mutex_lock(&horizon_server_pool.mutex);
    if (horizon_server_pool.workers > (unsigned)peak_workers) peak_workers = horizon_server_pool.workers;
    pthread_mutex_unlock(&horizon_server_pool.mutex);
    if (r.op == OP_BLOCK) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        while (!gates[r.gate]) horizon_server_sleep_locked(HORIZON_SERVER_WAIT_SLICE);
        assert(horizon_server_pool_blocked);
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        __atomic_add_fetch(&blocked_seen, 1, __ATOMIC_RELAXED);
    }
    if (r.op == OP_RELEASE) {
        pthread_mutex_lock(&horizon_server_objects_mutex);
        gates[r.gate] = 1;
        pthread_cond_broadcast(&horizon_server_objects_cond);
        pthread_mutex_unlock(&horizon_server_objects_mutex);
    }
    __atomic_store_n(&c->serving, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&served_total, 1, __ATOMIC_RELAXED);
    c->served++;
    sem_post(&c->reply);
    return 1;
}

static struct horizon_pipe_file *new_end(struct horizon_pipe *pipe, int write_end) {
    struct horizon_pipe_file *file = calloc(1, sizeof(*file));
    file->pipe = pipe; file->write_end = write_end;
    return file;
}

static struct horizon_server_connection *new_client(unsigned i) {
    struct horizon_pipe *pipe = calloc(1, sizeof(*pipe));
    struct horizon_server_connection *c = calloc(1, sizeof(*c));
    pthread_mutex_init(&pipe->mutex, NULL);
    pthread_cond_init(&pipe->can_read, NULL);
    pthread_cond_init(&pipe->can_write, NULL);
    pipe->refs = 2; pipe->read_open = pipe->write_open = 1;
    pipes[i] = pipe;
    c->tid = i; c->request_fd = 100 + i; c->reply_fd = c->wait_fd = -1; c->thread = c;
    read_files[i] = new_end(pipe, 0); write_files[i] = new_end(pipe, 1);
    sem_init(&c->reply, 0, 0);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    horizon_lifecycle.connections++;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    return c;
}

static void send_request(struct horizon_server_connection *c, unsigned seq, unsigned op, unsigned gate) {
    struct request r = { c->tid, seq, op, gate };
    assert(horizon_pipe_write_r(NULL, &write_files[c->tid], (const char *)&r, sizeof(r)) == sizeof(r));
}

static void await_reply(struct horizon_server_connection *c) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 20;
    assert(!sem_timedwait(&c->reply, &ts));  /* a pool that stands still fails here */
}

static void call(struct horizon_server_connection *c, unsigned seq, unsigned op, unsigned gate) {
    send_request(c, seq, op, gate);
    await_reply(c);
}

struct job { struct horizon_server_connection *c; unsigned first, count, op, gate; };
static void *client_thread(void *arg) {
    struct job *job = arg;
    for (unsigned i = 0; i < job->count; i++) call(job->c, job->first + i, i ? OP_PLAIN : job->op, job->gate);
    return NULL;
}

static void end_client(unsigned i) {
    assert(!horizon_pipe_close_r(NULL, &write_files[i]));
}

static unsigned pool_value(unsigned *field) {
    pthread_mutex_lock(&horizon_server_pool.mutex);
    unsigned value = *field;
    pthread_mutex_unlock(&horizon_server_pool.mutex);
    return value;
}

static long long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* Waits until the pool is back to its spare, all idle; returns how long it took. */
static long long settle(int trim) {
    long long start = now_ms();
    while (pool_value(&horizon_server_pool.workers) != HORIZON_SERVER_POOL_SPARE ||
           pool_value(&horizon_server_pool.idle) != HORIZON_SERVER_POOL_SPARE) {
        if (trim) horizon_server_pool_trim();
        assert(now_ms() - start < 10000);
        usleep(2000);
    }
    return now_ms() - start;
}

static int ended_connections(void) {
    pthread_mutex_lock(&horizon_server_objects_mutex);
    int n = ended_threads;
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    return n;
}

static void block_and_release(struct horizon_server_connection **c, pthread_t *threads, struct job *jobs,
                              struct horizon_server_connection *releaser, unsigned gate) {
    unsigned i;
    for (i = 0; i < 6; i++) {
        jobs[i] = (struct job){ c[i], c[i]->next_seq, 3, OP_BLOCK, gate };
        assert(!pthread_create(&threads[i], NULL, client_thread, &jobs[i]));
    }
    while (pool_value(&horizon_server_pool.blocked) < 6) usleep(1000);
    call(releaser, releaser->next_seq, OP_RELEASE, gate);
    for (i = 0; i < 6; i++) assert(!pthread_join(threads[i], NULL));
}

int main(void) {
    struct horizon_server_connection *c[CLIENTS];
    pthread_t threads[CLIENTS];
    struct job jobs[CLIENTS];
    long long start;
    unsigned i;

    alarm(150);
    /* Data already in the pipe when the client joins is served. */
    c[0] = new_client(0);
    send_request(c[0], 0, OP_PLAIN, 0);
    assert(horizon_server_pool_enabled() && horizon_server_pool_add(c[0]));
    assert(c[0]->pooled && __atomic_load_n(&horizon_server_pool.clients, __ATOMIC_RELAXED) == 1);
    await_reply(c[0]);
    settle(0);
    for (i = 1; i < CLIENTS; i++) { c[i] = new_client(i); assert(horizon_server_pool_add(c[i])); }
    printf("PASS a request waiting in the pipe when its client joins is served\n");

    /* 16 clients, 400 requests each, nothing blocks: two workers serve them all. */
    for (i = 0; i < 16; i++) {
        jobs[i] = (struct job){ c[i], c[i]->next_seq, 400, OP_PLAIN, 0 };
        assert(!pthread_create(&threads[i], NULL, client_thread, &jobs[i]));
    }
    for (i = 0; i < 16; i++) assert(!pthread_join(threads[i], NULL));
    assert(peak_workers == HORIZON_SERVER_POOL_SPARE && !blocked_seen);
    for (i = 0; i < 16; i++) assert(c[i]->served == (int)c[i]->next_seq);
    printf("PASS 16 clients x 400 requests in order, one worker at a time, %d workers\n", peak_workers);

    /* Six requests wait inside the server for a seventh: the pool grows past
     * its spare instead of standing still, then shrinks after its idle slices. */
    block_and_release(c, threads, jobs, c[6], 0);
    assert(__atomic_load_n(&blocked_seen, __ATOMIC_RELAXED) == 6 && peak_workers >= 7);
    long long lingered = settle(0);
    printf("PASS 6 requests blocked, the pool grew to %d workers, back to %d after %lld ms\n",
           peak_workers, HORIZON_SERVER_POOL_SPARE, lingered);
    assert(lingered >= (long long)(HORIZON_SERVER_POOL_LINGER_NS / 1000000) - 300);

    /* Again, and a thread creation waiting for a place has them end at once. */
    peak_workers = 0;
    block_and_release(c, threads, jobs, c[6], 1);
    assert(peak_workers >= 7);
    long long trimmed = settle(1);
    assert(trimmed < (long long)(HORIZON_SERVER_POOL_LINGER_NS / 2000000));

    /* An idle pool answers at once, not at its next slice. */
    long long slowest = 0;
    for (i = 0; i < 8; i++) {
        usleep(30000);
        long long before = now_ms();
        call(c[7], c[7]->next_seq, OP_PLAIN, 0);
        if (now_ms() - before > slowest) slowest = now_ms() - before;
    }
    assert(slowest < (long long)(HORIZON_SERVER_POOL_SLICE_NS / 1000000) / 3);
    printf("PASS trimmed to the spare in %lld ms\n", trimmed);
    printf("PASS an idle pool answered in %lld ms at most\n", slowest);

    /* Everything at once: plain requests from 16 clients while 8 more block
     * on two gates that a 25th opens meanwhile. */
    for (i = 0; i < CLIENTS - 1; i++) {
        jobs[i] = (struct job){ c[i], c[i]->next_seq, i < 16 ? 200 : 2, i < 16 ? OP_PLAIN : OP_BLOCK, 2 + (i & 1) };
        assert(!pthread_create(&threads[i], NULL, client_thread, &jobs[i]));
    }
    usleep(50000);
    call(c[CLIENTS - 1], c[CLIENTS - 1]->next_seq, OP_RELEASE, 2);
    call(c[CLIENTS - 1], c[CLIENTS - 1]->next_seq, OP_RELEASE, 3);
    for (i = 0; i < CLIENTS - 1; i++) assert(!pthread_join(threads[i], NULL));
    printf("PASS 24 clients with 8 blocked on two gates opened by a 25th, %d requests served\n",
           __atomic_load_n(&served_total, __ATOMIC_RELAXED));

    /* Clients end: each connection is finished once and its pipe let go. */
    for (i = 0; i < CLIENTS; i++) end_client(i);
    start = now_ms();
    while (ended_connections() < CLIENTS) { assert(now_ms() - start < 10000); usleep(1000); }
    settle(0);
    assert(__atomic_load_n(&closes, __ATOMIC_ACQUIRE) == CLIENTS);
    assert(__atomic_load_n(&pipes_released, __ATOMIC_ACQUIRE) == CLIENTS);
    pthread_mutex_lock(&horizon_server_objects_mutex);
    assert(!horizon_lifecycle.connections && ended_threads == CLIENTS);
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(!__atomic_load_n(&horizon_server_pool.clients, __ATOMIC_RELAXED));
    pthread_mutex_lock(&horizon_server_pool.mutex);
    assert(!horizon_server_pool.head && !horizon_server_pool.blocked);
    pthread_mutex_unlock(&horizon_server_pool.mutex);
    assert(!__atomic_load_n(&traces, __ATOMIC_RELAXED));
    printf("PASS %d clients ended, each finished once, pipes released, the pool at its spare\n", CLIENTS);
    /* The workers that ended queued themselves to be joined. */
    pthread_mutex_lock(&horizon_server_zombies.lock);
    struct horizon_zombie *zombie = horizon_server_zombies.head, *next;
    horizon_server_zombies.head = NULL;
    pthread_mutex_unlock(&horizon_server_zombies.lock);
    for (i = 0; zombie; zombie = next, i++) { next = zombie->next; assert(!pthread_join(zombie->thread, NULL)); free(zombie); }
    printf("PASS %u ended workers joined\n", i);
    return 0;
}
'''

# Where the pool is used: with Horizon sync only, its blocking hook in every
# wait a worker can make inside a request, the trim in the creation's wait.
new_thread = block('static int horizon_server_handle_new_thread(')
assert 'if (horizon_server_pool_enabled())\n        errno = horizon_server_pool_add( thread_connection )' in new_thread
assert 'return horizon_fast_sync_enabled;' in block('static int horizon_server_pool_enabled(')
hook = 'if (horizon_server_pool_worker && !horizon_server_pool_blocked) horizon_server_pool_blocking_locked();'
for name in ('static void horizon_server_sleep_locked(', 'static void horizon_sync_sleep_locked(',
             'static void horizon_server_wait_thread_locked('):
    assert hook in block(name), name
wait_change = block('static void horizon_server_wait_thread_locked(')
assert wait_change.index(hook) < wait_change.index('wine_nx_thread_wait_change( teb')
wrapper = block('Result __wrap_svcCreateThread(')
assert wrapper.index('horizon_reap_ended_threads()') < wrapper.index('horizon_server_pool_trim();') < \
    wrapper.index('svcSleepThread(')
assert 'horizon_thread_essential++;\n    error = pthread_create( &thread, NULL, horizon_server_pool_thread, NULL );' in \
    block('static void horizon_server_pool_start_worker(')
print("PASS the pool only with Horizon sync, its hook in the three waits, its workers the program's, trim in the wait")

with tempfile.TemporaryDirectory(prefix='horizon-server-pool-') as tmp:
    c, exe = Path(tmp) / 'pool.c', Path(tmp) / 'pool'
    c.write_text(fixture.replace('@PIPES@', pipe_types) + pieces + tests)
    for sanitizer in ('address,undefined', 'thread'):
        subprocess.run(['clang', '-std=gnu11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable', '-pthread',
                        '-I' + str(root / 'dlls/ntdll/unix'), '-fsanitize=' + sanitizer, '-fno-sanitize-recover=all', str(c), '-o', str(exe)], check=True)
        env = dict(os.environ, TSAN_OPTIONS='halt_on_error=1', ASAN_OPTIONS='detect_leaks=0')
        subprocess.run([str(exe)], check=True, timeout=200, env=env)
        print('PASS under', sanitizer)
