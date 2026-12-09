#!/usr/bin/env python3
"""Wine fixes after 11.18 carried into dlls/ntdll/unix/sync.c by meaning, run on
the host with the function cut out of sync.c and stubs around it.

1. NtReleaseSemaphore (Wine 3e182735ea, Wine bug 60241): a count of zero or
   below is STATUS_INVALID_PARAMETER at once, as on Windows, before the handle
   is looked at and without a server request; the previous count is left
   alone. This tree keeps 11.18's ULONG count, so -1 arrives as 0xffffffff and
   must count as below zero (the Horizon server alone said
   SEMAPHORE_LIMIT_EXCEEDED for it). A count of 1 still goes to the server.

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
