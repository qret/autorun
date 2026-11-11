#!/usr/bin/env python3
"""The [EXC] lines of a fault the program's code takes outside FEX
(dlls/ntdll/unix/horizon.c, __libnx_exception_handler and
horizon_fault_place_count): the first 8 faults at a place (pc and kind of
access) are written in full before they are handled, then one line for every
256 more that virtual_handle_fault lets through; a new place starts again from
the first, and a fault not let through is always written.

Runs that part of the handler as it is in the source, with stand-ins for the
kernel and for virtual_handle_fault, on a storm like Mini Ninjas' under Box64
(2702 write faults, nearly all at two places), then makes sure each of a few
mutants fails it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
work = Path(tempfile.mkdtemp(prefix='exception-fault-lines-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(text, head):
    start = text.index(head)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


def pieces(text):
    start = text.index('#define HORIZON_FAULT_PLACES')
    helpers = text[start:text.index('#ifdef WINE_NX_SWAP_POC', start)]
    handler = function(text, 'void __libnx_exception_handler(')
    part = handler[handler.index('    /* Both lines are made before the fault is handled'):
                   handler.index('#if defined(__aarch64__)\n    /* A fault inside a Wine __TRY block')]
    return helpers, part


fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int BOOL;
typedef unsigned int u32, NTSTATUS;
typedef unsigned long long DWORD64;
typedef unsigned long ULONG_PTR;
#define TRUE 1
#define FALSE 0
#define EXCEPTION_READ_FAULT 0
#define EXCEPTION_WRITE_FAULT 1
#define EXCEPTION_EXECUTE_FAULT 8
#define R_SUCCEEDED(rc) (!(rc))
typedef struct { unsigned long long x; } reg64;
typedef struct
{
    u32 error_desc;
    reg64 cpu_gprs[29], fp, lr, sp, pc;
    u32 esr;
    reg64 far;
} ThreadExceptionDump;
typedef struct { unsigned long long addr, size; u32 type, attr, perm, ipc_refcount, device_refcount; } MemoryInfo;
typedef struct { ULONG_PTR ExceptionInformation[2]; } EXCEPTION_RECORD;

static u32 svcQueryMemory( MemoryInfo *info, u32 *page_info, unsigned long long address )
{
    memset( info, 0, sizeof(*info) );
    info->addr = address & ~0xfffull;
    info->size = 0x1000;
    info->type = 8;
    info->perm = 5;
    *page_info = 0;
    return 0;
}
static void alias_source_report( const void *addr, char *buffer, size_t size )
{
    size_t len = strlen( buffer );
    (void)addr;
    snprintf( buffer + len, size - len, " alias=none" );
}

static NTSTATUS next_status;
static int handled;
static NTSTATUS virtual_handle_fault( void *data, EXCEPTION_RECORD *rec, void *stack )
{
    (void)data; (void)rec; (void)stack;
    handled++;
    return next_status;
}
static void *get_thread_data( void ) { return NULL; }

static int lines, handled_at_start, first_line_before = -1;
static char last[600], first_of_fault[600];
static void wine_nx_runtime_trace( const char *msg )
{
    if (first_line_before == -1) first_line_before = handled == handled_at_start;
    lines++;
    snprintf( last, sizeof(last), "%s", msg );
}
'''

test = r'''
/* One fault through that part of the handler; returns the lines it wrote and
 * whether one of them came before it was handled. */
static int fault( unsigned long long pc, unsigned long long far, int write, NTSTATUS result, int *before )
{
    ThreadExceptionDump dump, *ctx = &dump;
    EXCEPTION_RECORD rec;
    DWORD64 esr;
    NTSTATUS status;
    unsigned int kind_index, fault_count;
    const char *kind;
    char buf[512], regs[160];
    int start = lines;

    memset( &dump, 0, sizeof(dump) );
    dump.pc.x = pc;
    dump.far.x = far;
    dump.esr = write ? 0x9200004f : 0x9200000f;
    esr = dump.esr;
    rec.ExceptionInformation[0] = write ? EXCEPTION_WRITE_FAULT : EXCEPTION_READ_FAULT;
    rec.ExceptionInformation[1] = far;
    next_status = result;
    handled_at_start = handled;
    first_line_before = -1;
#line 1 "handler"
PART
#line 200 "test"
    (void)status;
    assert( handled == handled_at_start + 1 );
    *before = first_line_before == 1;
    if (lines > start) snprintf( first_of_fault, sizeof(first_of_fault), "%s", last );
    return lines - start;
}

int main( void )
{
    const unsigned long long a = 0x26391394, b = 0x26338874;
    int i, n, before, total = 0, summaries = 0;

    /* The first 8 at a place: both lines, before the fault is handled. */
    for (i = 0; i < 8; i++)
    {
        n = fault( a, 0x2979000 + i * 0x20, 1, 0, &before );
        assert( n == 2 && before );
        assert( strstr( last, "[EXC] x0=" ) );
    }
    /* Then nothing, and one line at every 256th, after it was handled. */
    for (i = 8; i < 8 + 256 * 3; i++)
    {
        n = fault( a, 0x2979000 + i * 0x20, 1, 0, &before );
        if (n)
        {
            assert( n == 1 && !before && (i + 1 - 8) % 256 == 0 );
            assert( strstr( last, "[EXC] 256 more write faults at pc=0x26391394 let through" ) );
            summaries++;
        }
    }
    assert( summaries == 3 );
    {
        char want[64];
        snprintf( want, sizeof(want), "%d here in all", 8 + 256 * 3 );
        assert( strstr( last, want ) );
    }

    /* A new place is written from its first, and so is a read at the old pc. */
    n = fault( b, 0x29a0000, 1, 0, &before );
    assert( n == 2 && before && strstr( first_of_fault, "[EXC] x0=" ) );
    n = fault( a, 0x29a0000, 0, 0, &before );
    assert( n == 2 && before );

    /* A fault that is not let through is written whatever its count. */
    for (i = 0; i < 20; i++) fault( b, 0x29a1000, 1, 0, &before );
    n = fault( b, 0x29a2000, 1, 0xc0000005, &before );
    assert( n == 2 && !before );
    printf( "first 8 at a place in full, one line per 256 more, new places and kinds anew, a fault not let through kept\n" );

    /* The first fault at each of 1024 new places is written, whichever slot
     * it takes: those of the places above among them. */
    for (i = 0; i < 1024; i++)
    {
        n = fault( 0x30000000 + (unsigned long long)i * 4, 0x2979000, 1, 0, &before );
        assert( n == 2 && before );
    }

    /* Mini Ninjas: about 1930 at one place, 660 at another, 56 elsewhere. */
    memset( horizon_fault_places, 0, sizeof(horizon_fault_places) );
    for (i = 0; i < 2702; i++)
    {
        unsigned long long pc = i % 4 == 3 ? b : a;
        if (i % 48 == 47) pc = 0x26000000 + (unsigned long long)i * 4;
        total += fault( pc, 0x2979000 + (i * 0x20 % 0x2e000), 1, 0, &before );
    }
    printf( "Mini Ninjas' storm of 2702 faults: %d lines (was 5404)\n", total );
    assert( total < 200 );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    helpers, part = pieces(text)
    (tree / 'test.c').write_text(fixture + helpers + test.replace('PART', part))
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-fsanitize=address,undefined', '-g', str(tree / 'test.c'), '-o', str(tree / 'test')],
                   check=True)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    'every fault written': ('    return count <= HORIZON_FAULT_LINES;', '    return 1;'),
    'no summary': ('(count - HORIZON_FAULT_LINES) % HORIZON_FAULT_EVERY) return FALSE;', '1) return FALSE;'),
    'a new place not started anew': ('        __atomic_store_n( &horizon_fault_places[slot].count, 1, __ATOMIC_RELAXED );\n        return 1;',
                                     '        return __atomic_add_fetch( &horizon_fault_places[slot].count, 1, __ATOMIC_RELAXED );'),
    'the kind left out of the place': ('horizon_fault_place_count( ctx->pc.x | kind_index )',
                                       'horizon_fault_place_count( ctx->pc.x )'),
    'a fault not let through dropped': ('    else if (!horizon_fault_written_in_full( fault_count ))\n    {\n        wine_nx_runtime_trace( buf );\n        wine_nx_runtime_trace( regs );\n    }\n', ''),
    'lines written after handling': ('    if (horizon_fault_written_in_full( fault_count ))\n    {\n        wine_nx_runtime_trace( buf );\n        wine_nx_runtime_trace( regs );\n    }\n\n    status = virtual_handle_fault( get_thread_data(), &rec, (void *)ctx->sp.x );\n',
                                     '    status = virtual_handle_fault( get_thread_data(), &rec, (void *)ctx->sp.x );\n    if (horizon_fault_written_in_full( fault_count ))\n    {\n        wine_nx_runtime_trace( buf );\n        wine_nx_runtime_trace( regs );\n    }\n'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    tree_name = 'mutant-' + re.sub(r'\W+', '-', name)
    result = run(tree_name, source.replace(old, new))
    assert result.returncode != 0, f'mutant passed: {name}\n{result.stdout}'
    print(f'mutant fails: {name}')
print(f'PASS check_exception_fault_lines ({work})')
