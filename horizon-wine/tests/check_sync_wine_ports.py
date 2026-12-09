#!/usr/bin/env python3
"""Wine fixes after 11.18 carried into dlls/ntdll/unix/sync.c by meaning, run on
the host with the function cut out of sync.c and stubs around it.

1. NtReleaseSemaphore (Wine 3e182735ea, Wine bug 60241): a count of zero or
   below is STATUS_INVALID_PARAMETER at once, as on Windows, before the handle
   is looked at and without a server request; the previous count is left
   alone. This tree keeps 11.18's ULONG count, so -1 arrives as 0xffffffff and
   must count as below zero (the Horizon server alone said
   SEMAPHORE_LIMIT_EXCEEDED for it). A count of 1 still goes to the server.
2. NtDelayExecution on Horizon (Wine 48d67d3367, wine-11.23, by meaning, as the
   Switch branch sleeps with wine_nx_stop_sleep and not select()): only a zero
   timeout yields (svcSleepThread(-1) through NtYieldExecution); a timed sleep
   does not yield first. A relative sleep is counted on the monotonic counter,
   so a wall clock set back an hour meanwhile changes nothing, and a sleep cut
   short (a pause, wine_nx_stop_sleep returning early) sleeps the rest. An
   absolute one still goes by the wall clock. sleep-without-yield false
   (wine_nx_sleep_without_yield = 0, runtime.c) is the 11.18 way: yield, then
   sleep to a wall-clock end. On by default.

Each mutant must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
sync = (root / 'dlls/ntdll/unix/sync.c').read_text(encoding='utf-8')
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-function',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all']


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos]


common = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef void *HANDLE;
typedef unsigned int ULONG, NTSTATUS, obj_handle_t;
typedef int LONG;
typedef unsigned char BOOLEAN;
typedef long long timeout_t;
typedef union { long long QuadPart; } LARGE_INTEGER;
#define WINAPI
#define TRACE(...) do {} while (0)
#define STATUS_SUCCESS 0
#define STATUS_TIMEOUT 0x102
#define STATUS_NOT_IMPLEMENTED 0xc0000002
#define STATUS_INVALID_PARAMETER 0xc000000d
#define STATUS_INVALID_HANDLE 0xc0000008
#define STATUS_SEMAPHORE_LIMIT_EXCEEDED 0xc0000047
'''

semaphore_stubs = r'''
struct release_semaphore_request { obj_handle_t handle; ULONG count; };
struct release_semaphore_reply { ULONG prev_count; };
static int requests, inproc_calls;
static NTSTATUS server_status;
#define SERVER_START_REQ(type) do { struct type##_request req_[1] = {{0}}, *req = req_; \
                                    struct type##_reply reply_[1] = {{0}}, *reply = reply_; requests++;
#define SERVER_END_REQ } while (0)
#define wine_server_obj_handle(h) ((obj_handle_t)(uintptr_t)(h))
static NTSTATUS wine_server_call_( struct release_semaphore_request *req, struct release_semaphore_reply *reply )
{
    assert( req->handle == 0x40 );
    if (!server_status) reply->prev_count = 7;
    return server_status;
}
#define wine_server_call(req) wine_server_call_( req, reply )
static NTSTATUS inproc_release_semaphore( HANDLE handle, ULONG count, ULONG *previous )
{
    inproc_calls++;
    return STATUS_NOT_IMPLEMENTED;
}
'''

semaphore_main = r'''
int main(void)
{
    ULONG previous = 123;
    HANDLE semaphore = (HANDLE)0x40;

    assert( NtReleaseSemaphore( semaphore, 0, &previous ) == STATUS_INVALID_PARAMETER && previous == 123 );
    assert( NtReleaseSemaphore( semaphore, (ULONG)-1, &previous ) == STATUS_INVALID_PARAMETER && previous == 123 );
    assert( NtReleaseSemaphore( semaphore, 0x80000000u, &previous ) == STATUS_INVALID_PARAMETER );
    /* Before the handle: an invalid one with a bad count is a bad count. */
    server_status = STATUS_INVALID_HANDLE;
    assert( NtReleaseSemaphore( (HANDLE)0x44, 0, &previous ) == STATUS_INVALID_PARAMETER );
    assert( !requests && !inproc_calls );
    server_status = 0;
    assert( NtReleaseSemaphore( semaphore, 1, &previous ) == STATUS_SUCCESS && previous == 7 );
    assert( NtReleaseSemaphore( semaphore, 0x7fffffff, NULL ) == STATUS_SUCCESS );
    assert( requests == 2 && inproc_calls == 2 );
    puts( "NtReleaseSemaphore: a count of zero or below is refused at once; 1 reaches the server" );
    return 0;
}
'''

release = function(sync, 'NTSTATUS WINAPI NtReleaseSemaphore')
assert '(LONG)count <= 0' in release


def run(work, name, source):
    src = work / f'{name}.c'
    src.write_text(source)
    exe = work / name
    built = subprocess.run([cc, *flags, str(src), '-o', str(exe)], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


cases = [
    ('semaphore', common + semaphore_stubs, release, semaphore_main, {
        'no check (11.18)': release.replace('if ((LONG)count <= 0)\n        return STATUS_INVALID_PARAMETER;\n', ''),
        'unsigned check: -1 passes': release.replace('(LONG)count <= 0', 'count == 0'),
        'checked after the in-process try':
            release.replace('if ((LONG)count <= 0)\n        return STATUS_INVALID_PARAMETER;\n', '').replace(
                'return ret;\n', 'return ret;\n    if ((LONG)count <= 0) return STATUS_INVALID_PARAMETER;\n', 1),
    }),
]

delay_stubs = r'''
typedef unsigned long long ULONGLONG;
#define TIMEOUT_INFINITE ((timeout_t)0x7fffffffffffffffLL)
#define SELECT_ALERTABLE 1
#define SELECT_INTERRUPTIBLE 2
int wine_nx_sleep_without_yield = 1;
static long long wall = 133000000000000000LL, mono = 5000000000LL;   /* 100 ns */
static long long slept_ns, wall_jump;
static int yields, sleeps, queries, stop_points, short_first;
static NTSTATUS server_wait( const void *op, unsigned int size, unsigned int flags, const LARGE_INTEGER *timeout )
{
    assert( !"no server wait: not alertable, nothing ready" );
    return 0;
}
int horizon_async_any_ready( void ) { return 0; }
static NTSTATUS NtYieldExecution( void ) { yields++; return STATUS_SUCCESS; }
static NTSTATUS NtQuerySystemTime( LARGE_INTEGER *time )
{
    queries++;
    time->QuadPart = wall;
    wall += wall_jump;  /* the network clock sets it while the thread sleeps */
    return STATUS_SUCCESS;
}
static ULONGLONG monotonic_counter( void ) { return mono; }
static void wine_nx_stop_sleep( int64_t ns )
{
    assert( ns > 0 );
    if (short_first) { ns = ns * 3 / 10; short_first = 0; }  /* woken early by a pause */
    sleeps++;
    slept_ns += ns;
    mono += ns / 100;
    wall += ns / 100;
}
static void wine_nx_stop_point( void ) { stop_points++; }
'''

delay_main = r'''
static void reset( void ) { yields = sleeps = queries = stop_points = short_first = 0; slept_ns = wall_jump = 0; }

int main(void)
{
    LARGE_INTEGER t;

    /* Sleep(0) yields and sleeps not. */
    reset(); t.QuadPart = 0;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS && yields == 1 && !sleeps );
    /* Sleep(1): no yield, 1 ms on the monotonic counter, the wall clock not read. */
    reset(); t.QuadPart = -10000;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS );
    assert( !yields && sleeps == 1 && slept_ns == 1000000 && !queries && stop_points == 1 );
    /* The wall clock set back an hour at every look: the sleep is still 16 ms. */
    reset(); t.QuadPart = -160000; wall_jump = -36000000000LL;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS && slept_ns == 16000000 && !yields );
    /* Woken early: the rest is slept, and no more. */
    reset(); t.QuadPart = -10000; short_first = 1;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS && sleeps == 2 && slept_ns == 1000000 && !yields );
    /* An absolute end 5 ms ahead goes by the wall clock, without a yield. */
    reset(); t.QuadPart = wall + 50000;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS && !yields && slept_ns == 5000000 && queries >= 2 );
    /* An absolute end already past: back at once. */
    reset(); t.QuadPart = wall - 50000;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS && !yields && !sleeps );
    /* Switched off: the 11.18 way, a yield and a wall-clock end. */
    wine_nx_sleep_without_yield = 0;
    reset(); t.QuadPart = -10000;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS && yields == 1 && queries >= 2 && slept_ns == 1000000 );
    reset(); t.QuadPart = 0;
    assert( NtDelayExecution( 0, &t ) == STATUS_SUCCESS && yields == 1 && !sleeps );
    puts( "NtDelayExecution: only Sleep(0) yields; Sleep(n) sleeps n ms on the monotonic counter; off is the old way" );
    return 0;
}
'''

assert '\nint wine_nx_sleep_without_yield = 1;\n' in sync
# The switch: read from settings.json, on unless set false, and said in the log.
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
assert 'extern int wine_nx_sleep_without_yield __attribute__((weak));' in runtime
assert 'wine_nx_sleep_without_yield = wine_nx_config_bool( &runtime_config, "sleep-without-yield", 1 );' in runtime
assert runtime.index('"sleep-without-yield", 1 );') < runtime.index('"[INIT] a timed sleep %s (sleep-without-yield)"')
delay = function(sync, 'static NTSTATUS horizon_delay_relative') + function(sync, 'NTSTATUS WINAPI NtDelayExecution')
cases.append(('delay', '#define __SWITCH__ 1\n' + common + delay_stubs, delay, delay_main, {
    'a yield before every sleep (11.18)':
        delay.replace('        if (!wine_nx_sleep_without_yield || !when)\n', ''),
    'Sleep(0) does not yield': delay.replace('if (!wine_nx_sleep_without_yield || !when)',
                                             'if (!wine_nx_sleep_without_yield)'),
    'a relative sleep on the wall clock':
        delay.replace('if (wine_nx_sleep_without_yield) return horizon_delay_relative( 0 - (ULONGLONG)when );', ''),
    'a sleep cut short is not slept on':
        delay.replace('while ((now = monotonic_counter()) < end)', 'if ((now = monotonic_counter()) < end)'),
    'the switch ignored':
        delay.replace('if (wine_nx_sleep_without_yield) return horizon_delay_relative(',
                      'return horizon_delay_relative('),
}))

work = Path(tempfile.mkdtemp(prefix='sync-wine-ports-', dir=os.environ.get('TMPDIR')))
failed = []
try:
    for name, prelude, body, main, mutants in cases:
        good = run(work, name, prelude + body + main)
        if good.returncode:
            sys.exit(f'FAIL {name}:\n{good.stdout}{good.stderr}')
        print(good.stdout.strip())
        for what, mutant in mutants.items():
            assert mutant != body, what
            result = run(work, name + '-mutant', prelude + mutant + main)
            if result.returncode:
                print(f'caught: {name}: {what}')
            else:
                print(f'MISSED: {name}: {what}')
                failed.append(what)
    if failed:
        sys.exit(f'FAIL sync Wine ports: mutants missed: {", ".join(failed)}')
    print('PASS sync Wine ports')
finally:
    shutil.rmtree(work, ignore_errors=True)
