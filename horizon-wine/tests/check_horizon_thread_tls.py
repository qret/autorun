#!/usr/bin/env python3
from pathlib import Path
import os
import subprocess
import re
import sys
import tempfile

# The tree to read: this one, or another (a mutant) given as the first argument.
root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
start = source.index('static Result check_thread_local_range(')
end = source.index('\nstatic void *horizon_mmap_fixed(', start)


def function(signature):
    begin = source.index(signature)
    pos = source.index('{', begin) + 1
    depth = 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[begin:pos] + '\n'


# The places kept for the program's threads (horizon_thread_refused_for_program).
reserve = re.search(r'^#define HORIZON_THREAD_RESERVE .*', source, re.M).group(0) + '\n'
reserve += function('static int horizon_threads_free(') + function('static int horizon_thread_refused_for_program(')
fixture = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wine/rbtree.h"
typedef uint64_t u64;
typedef int64_t s64;
typedef uint32_t u32, Handle, Result;
typedef int32_t s32;
typedef void (*ThreadFunc)(void*);
typedef struct { u64 addr, size; u32 type; } MemoryInfo;
#define R_FAILED(rc) ((rc) != 0)
#define R_SUCCEEDED(rc) ((rc) == 0)
#define Module_Kernel 1
#define KernelError_InvalidMemoryState 106
#define KernelError_OutOfMemory 104
#define MAKERESULT(module, code) ((module) | ((code) << 9))
#define MemType_ThreadLocal 12
#define InfoType_ResourceLimit 9
#define INVALID_HANDLE 0
#define LimitableResource_Threads 1
#define SECTION_HOLE 2
struct horizon_mapping {
  void *addr;
  size_t size;
  void *reservation;
  int section_state;
  struct rb_entry entry;
};
static int compare(const void *key, const struct rb_entry *entry) {
  uintptr_t address = (uintptr_t)RB_ENTRY_VALUE(entry, struct horizon_mapping, entry)->addr;
  return (uintptr_t)key < address ? -1 : (uintptr_t)key > address;
}
static struct rb_tree mappings = {compare, NULL};
static struct { char *start, *end; } anchor_regions[2];
static unsigned int anchor_region_count;
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned creates, closes, live, collisions, query_error, create_error, close_error;
static unsigned resource_info, resource_closes;
static u64 collision_address = 0x2ddf000, tls_address;
static Result svcGetInfo(u64 *value, int type, Handle handle, u64 id) {
  assert(type == InfoType_ResourceLimit && handle == INVALID_HANDLE && id == 0);
  if (!resource_info) return 1;
  *value = 0xf000;
  return 0;
}
static s64 used_threads = 96, used_after_reap = -1;
static Result svcGetResourceLimitCurrentValue(s64 *value, Handle handle, int resource) {
  assert(handle == 0xf000 && resource == LimitableResource_Threads);
  *value = used_threads;
  return 0;
}
static Result svcGetResourceLimitLimitValue(s64 *value, Handle handle, int resource) {
  assert(handle == 0xf000 && resource == LimitableResource_Threads);
  *value = 96;
  return 0;
}
static void wine_nx_runtime_trace(const char *message) {
  assert(strstr(message, "[THREAD] create failed"));
  if (resource_info) assert(strstr(message, "threads=96/96"));
}
static void check_locked(void) { assert(pthread_mutex_trylock(&mapping_mutex) == EBUSY); }
/* A creation at the limit while a program runs waits outside mapping_mutex. */
#define KernelError_OutOfResource 103
static int may_wait, at_limit, reaped, sleeps, waited_calls, waited_placed, refused_calls;
static int horizon_thread_may_wait(void) { return may_wait; }
static __thread int horizon_thread_essential;
static int others_refused;
static long long others_left;
static void horizon_thread_other_refused(long long left) { ++others_refused; others_left = left; }
static int horizon_threads_at_limit(void) { check_locked(); return at_limit > 0 ? (at_limit--, 1) : 0; }
static unsigned int horizon_reap_ended_threads(void) {
  assert(!pthread_mutex_trylock(&mapping_mutex));
  pthread_mutex_unlock(&mapping_mutex);
  if (reaped > 0 && used_after_reap >= 0) used_threads = used_after_reap;
  return reaped > 0 ? (reaped--, 1) : 0;
}
static unsigned long long clock_ns = 1000;
static unsigned long long armGetSystemTick(void) { return clock_ns; }
static unsigned long long armTicksToNs(unsigned long long ticks) { return ticks; }
static void svcSleepThread(long long ns) {
  assert(!pthread_mutex_trylock(&mapping_mutex));
  pthread_mutex_unlock(&mapping_mutex);
  ++sleeps;
  clock_ns += ns;
}
static void horizon_thread_waited(unsigned long long ns, int placed) { (void)ns; ++waited_calls; waited_placed = placed; }
static void horizon_thread_still_waiting(unsigned long long ns, int first) { (void)ns; (void)first; }
static void horizon_thread_refused(void) { ++refused_calls; }
/* A creation waiting for a place asks the server pool's idle workers beyond its spare to end. */
static int trims;
static void horizon_server_pool_trim(void) {
  assert(!pthread_mutex_trylock(&mapping_mutex));
  pthread_mutex_unlock(&mapping_mutex);
  ++trims;
}
static void entry(void *arg) { (void)arg; assert(0); }
Result __real_svcCreateThread(Handle *handle, ThreadFunc fn, void *arg, void *stack, s32 priority, s32 core) {
  check_locked();
  assert(fn == entry && arg == (void *)1 && stack == (void *)2 && priority == 0x3b && core == -2);
  ++creates;
  if (create_error) return create_error;
  *handle = creates;
  ++live;
  tls_address = collisions ? (--collisions, collision_address) : 0x38000000;
  return 0;
}
static Result svcCloseHandle(Handle handle) {
  if (handle == 0xf000) {
    assert(!pthread_mutex_trylock(&mapping_mutex));
    pthread_mutex_unlock(&mapping_mutex);
    ++resource_closes;
    return 0;
  }
  check_locked();
  assert(handle && live);
  if (close_error) return close_error;
  ++closes;
  --live;
  tls_address = 0;
  return 0;
}
static Result svcQueryMemory(MemoryInfo *info, u32 *page_info, u64 cursor) {
  check_locked();
  *page_info = 0;
  if (query_error == 1) return 77;
  if (cursor < tls_address) *info = (MemoryInfo){0, tls_address, 0};
  else if (cursor < tls_address + 4096) *info = (MemoryInfo){tls_address, 4096, MemType_ThreadLocal};
  else *info = (MemoryInfo){tls_address + 4096, UINT64_MAX - tls_address - 4096, 0};
  if (query_error == 2) info->size = 0;
  if (query_error == 3) info->addr = cursor + 4096;
  if (query_error == 4) *info = (MemoryInfo){UINT64_MAX - 1, 4096, 0};
  if (query_error == 5) *info = (MemoryInfo){0, cursor, 0};
  return 0;
}
'''
tests = r'''
static Result create(Handle *handle) {
  return __wrap_svcCreateThread(handle, entry, (void *)1, (void *)2, 0x3b, -2);
}
static void close_thread(Handle handle) {
  assert(!pthread_mutex_lock(&mapping_mutex));
  assert(!svcCloseHandle(handle));
  assert(!pthread_mutex_unlock(&mapping_mutex));
}
int main(void) {
  Handle handle = 0;
  assert(!create(&handle));
  close_thread(handle);
  struct horizon_mapping low = {.addr=(void *)0x2c20000, .size=0x400000, .reservation=(void *)1};
  struct horizon_mapping high = {.addr=(void *)0x800000000ULL, .size=0x400000, .section_state=SECTION_HOLE};
  rb_put(&mappings, low.addr, &low.entry);
  rb_put(&mappings, high.addr, &high.entry);
  anchor_regions[0].start = (void *)0x2010c000;
  anchor_regions[0].end = (void *)0x2210c000;
  anchor_region_count = 1;
  collision_address = 0x214b3000;
  collisions = 1;
  unsigned anchor_creates = creates;
  assert(!create(&handle) && creates == anchor_creates + 2);
  close_thread(handle);
  anchor_regions[1].start = (void *)0x900000000ULL;
  anchor_regions[1].end = (void *)0x902000000ULL;
  anchor_region_count = 2;
  for (unsigned i = 0; i < 2; ++i) {
    collision_address = (uintptr_t)anchor_regions[i].end - 4096;
    collisions = 1;
    anchor_creates = creates;
    assert(!create(&handle) && creates == anchor_creates + 2);
    close_thread(handle);
  }
  anchor_region_count = 0;
  collision_address = 0x2ddf000;
  collisions = 3;
  unsigned before = creates, closed_before = closes;
  assert(!create(&handle));
  assert(creates == before + 4 && closes == closed_before + 3 && live == 1 && tls_address == 0x38000000);
  close_thread(handle);
  collision_address = 0x800003000ULL;
  collisions = 2;
  assert(!create(&handle));
  close_thread(handle);
  low.reservation = NULL;
  collision_address = (uintptr_t)low.addr;
  collisions = 1;
  before = creates;
  assert(!create(&handle) && creates == before + 1);
  close_thread(handle);
  low.reservation = (void *)1;
  for (unsigned i = 0; i < 2; ++i) {
    collision_address = (uintptr_t)low.addr + (i ? low.size - 4096 : 0);
    collisions = 1;
    before = creates;
    assert(!create(&handle) && creates == before + 2);
    close_thread(handle);
  }
  collision_address = (uintptr_t)low.addr + low.size;
  collisions = 1;
  before = creates;
  assert(!create(&handle) && creates == before + 1);
  close_thread(handle);
  handle = 0xfeed;
  create_error = 88;
  assert(create(&handle) == 88 && handle == 0xfeed && !live);
  resource_info = 1;
  assert(create(&handle) == 88 && handle == 0xfeed && !live && resource_closes == 1);
  resource_info = 0;
  create_error = 0;
  for (query_error = 1; query_error <= 5; ++query_error) {
    assert(create(&handle) == (query_error == 1 ? 77 : MAKERESULT(Module_Kernel, KernelError_InvalidMemoryState)));
    assert(handle == 0xfeed && !live);
  }
  query_error = 0;
  collision_address = (uintptr_t)low.addr + 4096;
  collisions = 256;
  before = creates;
  assert(create(&handle) == MAKERESULT(Module_Kernel, KernelError_OutOfMemory));
  assert(creates == before + 256 && !live && creates == closes + 2 && handle == 0xfeed);
  close_error = 99;
  collisions = 1;
  before = creates;
  assert(create(&handle) == 99 && creates == before + 1 && live == 1 && handle == 0xfeed);
  close_error = 0;
  close_thread(creates);
  /* At the limit: refused at once while nothing may wait, with no kernel call... */
  refused_calls = 0;
  before = creates;
  may_wait = 0; at_limit = 1;
  assert(!create(&handle) && creates == before + 1 && at_limit == 1);
  close_thread(handle);
  /* ...a creation that may wait joins ended threads first, then waits, outside the lock. */
  may_wait = 1; at_limit = 3; reaped = 1; sleeps = 0; waited_calls = 0; before = creates;
  horizon_thread_essential = 1;
  assert(!create(&handle) && creates == before + 1 && !at_limit && !reaped && sleeps == 2);
  assert(waited_calls == 1 && waited_placed && !refused_calls);
  close_thread(handle);
  /* ...and gives up after 20 s, refused. */
  at_limit = 1 << 30; sleeps = 0; waited_calls = 0; before = creates; trims = 0;
  assert(create(&handle) == MAKERESULT(Module_Kernel, KernelError_OutOfResource) && creates == before);
  assert(waited_calls == 1 && !waited_placed && refused_calls == 1 && sleeps > 50 && sleeps < 2000);
  assert(trims == sleeps + 1);
  /* Another thread (Mesa's, the profiler's) finding no place is refused
   * at once, without waiting, while the program runs. */
  horizon_thread_essential = 0; at_limit = 1; refused_calls = 0; sleeps = 0; waited_calls = 0; before = creates;
  assert(create(&handle) == MAKERESULT(Module_Kernel, KernelError_OutOfResource) && creates == before);
  assert(!sleeps && !waited_calls && refused_calls == 1 && !others_refused);
  at_limit = 0;
  /* The last HORIZON_THREAD_RESERVE places: another thread is refused before
   * the kernel is asked, the program's own takes one, and so does any thread
   * while the runtime starts (nothing may wait then). */
  resource_info = 1; refused_calls = 0;
  for (s64 used = 92; used <= 96; ++used) {
    used_threads = used; others_refused = 0; before = creates;
    assert(create(&handle) == MAKERESULT(Module_Kernel, KernelError_OutOfResource) && creates == before);
    assert(others_refused == 1 && others_left == 96 - used && !sleeps && !refused_calls);
  }
  used_threads = 91; others_refused = 0;
  assert(!create(&handle) && !others_refused);
  close_thread(handle);
  used_threads = 94;
  horizon_thread_essential = 1;
  assert(!create(&handle) && !others_refused);
  close_thread(handle);
  horizon_thread_essential = 0; may_wait = 0;
  assert(!create(&handle) && !others_refused);
  close_thread(handle);
  /* Ended threads are joined first: a place that comes free that way is taken. */
  may_wait = 1; reaped = 1; used_after_reap = 90;
  assert(!create(&handle) && !others_refused && !reaped);
  close_thread(handle);
  reaped = 1; used_threads = 95; used_after_reap = 93;
  assert(create(&handle) == MAKERESULT(Module_Kernel, KernelError_OutOfResource) && others_refused == 1 && !reaped);
  /* No word from the kernel: as before. */
  resource_info = 0; used_threads = 96; used_after_reap = -1; others_refused = 0;
  assert(!create(&handle) && !others_refused);
  close_thread(handle);
  may_wait = 0; at_limit = 0;
  assert(!pthread_mutex_trylock(&mapping_mutex));
  assert(!pthread_mutex_unlock(&mapping_mutex));
  puts("Horizon thread TLS: guest reservations, unused anchor arenas, section holes, 64-bit addresses, failure cleanup, the wait for a place at the limit and the places kept for the program's threads passed");
}
'''
# Where the places go: a Windows thread (spawn_thread), the server's thread for
# one (new_thread) and the socket poller are created as the program's threads.
thread_c = (root / 'dlls/ntdll/unix/thread.c').read_text()
for text, call in ((thread_c, 'pthread_create( &pthread_id, &attr, (void * (*)(void *))server_init_thread, data );'),
                   (source, 'errno = pthread_create( &thread, NULL, horizon_server_thread, thread_connection );'),
                   (source, 'error = pthread_create( &horizon_sock_poller_thread_id, NULL, horizon_sock_poller_thread, NULL );')):
    at = text.index(call)
    assert text.rindex('horizon_thread_essential++;', 0, at) > at - 200, call
    assert text.index('horizon_thread_essential--;', at) < at + len(call) + 40, call

with tempfile.TemporaryDirectory(prefix='horizon-thread-tls-') as directory:
    path = Path(directory)
    (path / 'tls.c').write_text(fixture + reserve + source[start:end] + tests)
    subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-pthread', '-fsanitize=address,undefined', '-I', str(root / 'include'),
                    str(path / 'tls.c'), '-o', str(path / 'tls')], check=True)
    subprocess.run([str(path / 'tls')], check=True)
