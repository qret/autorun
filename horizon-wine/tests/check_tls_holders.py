#!/usr/bin/env python3
"""The placeholder threads that hold thread-local pages (horizon-wine/source/
runtime.c, hold_thread_local_pages, tls_placeholder and
release_thread_local_pages) on the host: they wait on a word each with
svcWaitForAddress, a Linux futex here, rather than on libnx UEvents, whose
waiter nodes on the waiters' stacks once faulted in _waiterNodeRemove at the
stack of a placeholder that had ended (carafe-nx 0035). The code is taken from
the source as it is; threads are pthreads, eight to a thread-local page as on
the console, and as many as the kernel would give (96, or fewer). A 32-bit
program keeps one placeholder a page until the process goes; a 64-bit one
with no page below 4 GB has them all go at once. Each case runs fifty times,
and a wait that never ends fails. Then makes sure a few mutants fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
# Another revision of the file (a mutant) can be given in WINE_NX_RUNTIME_C.
source = Path(os.environ.get('WINE_NX_RUNTIME_C', root / 'horizon-wine/source/runtime.c')).read_text()
work = Path(tempfile.mkdtemp(prefix='tls-holders-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def holders(text):
    start = text.index('#define TLS_PLACEHOLDERS_MAX')
    end = text.index('{', text.index('static void release_thread_local_pages( void )\n{')) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


fixture = r'''
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define CHECK( cond ) do { if (!(cond)) { fprintf( stderr, "line %d: %s\n", __LINE__, #cond ); exit( 1 ); } } while (0)

typedef uint32_t Result;
typedef uint32_t u32;
typedef int32_t s32;
typedef int64_t s64;
#define R_FAILED(rc) ((rc) != 0)
enum { ArbitrationType_WaitIfEqual = 1 };
enum { SignalType_Signal = 0 };

static Result svcWaitForAddress( void *address, u32 type, s32 value, s64 timeout )
{
    (void)type; (void)timeout;
    syscall( SYS_futex, address, FUTEX_WAIT_PRIVATE, value, NULL, NULL, 0 );
    return 0;
}
static Result svcSignalToAddress( void *address, u32 type, s32 value, s32 count )
{
    (void)type; (void)value;
    syscall( SYS_futex, address, FUTEX_WAKE_PRIVATE, count <= 0 ? INT_MAX : count, NULL, NULL, 0 );
    return 0;
}
static void svcSleepThread( s64 ns )
{
    struct timespec t = { ns / 1000000000, ns % 1000000000 };
    nanosleep( &t, NULL );
}

/* Threads: the kernel gives thread_limit of them, and each takes the next
 * slot of a thread-local page, eight to a page. */
typedef void (*ThreadFunc)( void * );
typedef struct { pthread_t thread; ThreadFunc entry; void *arg; unsigned int slot; } Thread;
static unsigned int thread_limit, threads_made, threads_ended;
static __thread unsigned long long thread_tls;
static void *armGetTls( void ) { return (void *)(uintptr_t)thread_tls; }
static void *thread_main( void *arg )
{
    Thread *t = arg;
    thread_tls = 0x80000000ull + (t->slot / 8) * 0x1000ull + (t->slot % 8) * 0x200ull;
    t->entry( t->arg );
    __atomic_add_fetch( &threads_ended, 1, __ATOMIC_SEQ_CST );
    return NULL;
}
static Result threadCreate( Thread *t, ThreadFunc entry, void *arg, void *stack, size_t size, int prio, int core )
{
    (void)stack; (void)size; (void)prio; (void)core;
    if (threads_made >= thread_limit) return 0xd401;
    t->entry = entry;
    t->arg = arg;
    t->slot = threads_made++;
    return 0;
}
static Result threadStart( Thread *t ) { return pthread_create( &t->thread, NULL, thread_main, t ) ? 1 : 0; }
static Result threadWaitForExit( Thread *t ) { pthread_join( t->thread, NULL ); return 0; }
static Result threadClose( Thread *t ) { (void)t; return 0; }

static char last_line[512];
static void log_line( const char *format, ... )
{
    va_list args;
    va_start( args, format );
    vsnprintf( last_line, sizeof(last_line), format, args );
    va_end( args );
}

/* No page below 4 GB unless a case says so. */
static unsigned int pages_found;
unsigned int horizon_drop_thread_local_pages( unsigned int *found )
{
    *found = pages_found;
    return 0;
}
'''

test = r'''
/* hold_thread_local_pages runs once a process; the host runs it again and
 * again, so what it left in its arrays goes first. */
static void hold( int program_64bit, unsigned int limit, unsigned int found )
{
    memset( tls_page, 0, sizeof(tls_page) );
    memset( tls_keep, 0, sizeof(tls_keep) );
    thread_limit = limit;
    threads_made = threads_ended = 0;
    pages_found = found;
    hold_thread_local_pages( program_64bit );
}

int main( void )
{
    unsigned int run;

    for (run = 0; run < 50; run++)
    {
        /* A 32-bit program: one placeholder a page stays, the others end. */
        hold( 0, 96, 0 );
        CHECK( tls_count == 96 && __atomic_load_n( &threads_ended, __ATOMIC_SEQ_CST ) == 84 );
        CHECK( strstr( last_line, "96 placeholder threads" ) && strstr( last_line, "12 kept" ) );
        release_thread_local_pages();
        CHECK( !tls_count && threads_ended == 96 );

        /* A 64-bit program with no page below 4 GB: they all go at once. */
        hold( 1, 96, 0 );
        CHECK( !tls_count && threads_ended == 96 );
        CHECK( strstr( last_line, "64-bit program, no page below 4 GB: the 12 kept placeholder threads released" ) );
        release_thread_local_pages();  /* nothing left to let go */
        CHECK( threads_ended == 96 );

        /* A page below 4 GB: a 64-bit program keeps them too. */
        hold( 1, 96, 1 );
        CHECK( tls_count == 96 && __atomic_load_n( &threads_ended, __ATOMIC_SEQ_CST ) == 84 );
        release_thread_local_pages();
        CHECK( threads_ended == 96 );

        /* Fewer threads than 96 given: as many as there were. */
        hold( 0, 37, 0 );
        CHECK( tls_count == 37 && __atomic_load_n( &threads_ended, __ATOMIC_SEQ_CST ) == 32 );
        release_thread_local_pages();
        CHECK( threads_ended == 37 );
    }
    printf( "thread-local page holders: 32-bit keep one a page until released, 64-bit let go, "
            "fewer threads, 50 runs each\n" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(fixture + holders(text) + test)
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-O1', '-g',
                    '-pthread', str(tree / 'test.c'), '-o', str(tree / 'test')], check=True)
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired as stuck:  # a wait that never ends fails too
        return subprocess.CompletedProcess(stuck.cmd, -1, stuck.stdout or '', 'still waiting after 60 s')


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

body = holders(source)
# No UEvent is left for them to wait on.
assert 'UEvent' not in re.sub(r'/\*.*?\*/', '', body, flags=re.S) and 'waitSingle' not in body
mutants = {
    'one waiter woken': ('svcSignalToAddress( word, SignalType_Signal, 0, -1 );',
                         'svcSignalToAddress( word, SignalType_Signal, 0, 1 );'),
    'the word not set': ('    __atomic_store_n( word, 1, __ATOMIC_RELEASE );\n', ''),
    'the kept ones not let go': ('    tls_wake_word( &tls_released );\n', ''),
    'the dropped ones not let go': ('    tls_wake_word( &tls_trimmed );\n', ''),
    'a 64-bit program keeps them': ('        release_thread_local_pages();\n        log_line( "[TLS] 64-bit', '        log_line( "[TLS] 64-bit'),
    'the words not cleared': ('    __atomic_store_n( &tls_trimmed, 0, __ATOMIC_RELAXED );\n', ''),
}
for name, (old, new) in mutants.items():
    assert body.count(old) == 1, name
    result = run(name.replace(' ', '-'), source.replace(body, body.replace(old, new)))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'TLS holders check passed; scratch in {work}')
