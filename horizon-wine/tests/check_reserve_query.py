#!/usr/bin/env python3
"""VirtualQuery of a SEC_RESERVE view the Horizon server keeps no committed
ranges for (dlls/ntdll/unix/virtual.c: get_committed_size).

The Horizon server answers get_mapping_committed_range only for the views of
sections without a file (horizon.c, horizon_server_handle_get_mapping_committed_range)
and refuses the others; get_committed_size then gave 0, VirtualQuery a
RegionSize of 0, and a program walking memory by RegionSize asked about the
same place for ever (Malie's wrapper, Carafe 0206). Windows never answers an
empty region.

The test runs the real get_committed_size over a 16-page SEC_RESERVE view
whose first 4 pages are committed, with a page table and a server stubbed:
the server refusing, the region is the run of pages alike from the address
asked, within the view and the size asked; the server answering, its range
as before; a view without SEC_RESERVE as before; the line in the log once.
Each mutant must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
virtual0 = (root / 'dlls/ntdll/unix/virtual.c').read_text(errors='surrogateescape')


def function(source, head):
    start = source.index(head)
    brace = source.index('{', start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


FIXTURE = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef unsigned char BYTE;
typedef size_t SIZE_T;
#define SEC_RESERVE 0x04000000
#define VPROT_READ 0x01
#define VPROT_WRITE 0x02
#define VPROT_COMMITTED 0x20
#define VPROT_WRITEWATCH 0x40
#define PAGE 0x1000
#define page_mask (PAGE - 1)
#define ROUND_ADDR( addr, mask ) ((void *)((size_t)(addr) & ~(size_t)(mask)))
#ifndef min
#define min( a, b ) ((a) < (b) ? (a) : (b))
#endif
struct file_view { void *base; size_t size; unsigned int protect; };

static char memory[16 * PAGE] __attribute__((aligned(PAGE)));
static BYTE pages[16];
static BYTE *page( const void *addr ) { size_t i = ((const char *)addr - memory) / PAGE; assert( i < 16 ); return &pages[i]; }
static BYTE get_page_vprot( const void *addr ) { return *page( addr ); }
static void set_page_vprot_bits( const void *addr, size_t size, BYTE set, BYTE clear )
{
    size_t i;
    for (i = 0; i < size / PAGE; i++) { BYTE *p = page( (const char *)addr + i * PAGE ); *p = (*p & ~clear) | set; }
}
/* The run of pages alike under mask from base, at most size bytes. */
static SIZE_T get_vprot_range_size( char *base, SIZE_T size, BYTE mask, BYTE *vprot )
{
    SIZE_T done = 0;
    *vprot = *page( base );
    while (done < size && !((*page( base + done ) ^ *vprot) & mask)) done += PAGE;
    return done;
}

/* The server: refusing (NOT_MAPPED_VIEW), or a range of its own. */
static int server_refuses, server_committed;
static size_t server_size;
struct get_mapping_committed_range_request { void *base; size_t offset; };
struct get_mapping_committed_range_reply { size_t size; int committed; };
#define wine_server_client_ptr( p ) (p)
#define SERVER_START_REQ( name ) { struct name##_request request, *req = &request; \
                                   struct name##_reply response = { server_size, server_committed }, *reply = &response;
#define SERVER_END_REQ }
static unsigned int wine_server_call( void *req ) { (void)req; return server_refuses ? 0xc0000019u : 0; }
static int traces;
void wine_nx_runtime_trace( const char *msg );
void wine_nx_runtime_trace( const char *msg ) { traces++; printf( "%s\n", msg ); }

@FUNCTION@

int main( void )
{
    struct file_view view = { memory, sizeof(memory), SEC_RESERVE };
    BYTE vprot;
    int i;

    for (i = 0; i < 4; i++) pages[i] = VPROT_READ | VPROT_WRITE | VPROT_COMMITTED;
    for (i = 4; i < 16; i++) pages[i] = VPROT_READ | VPROT_WRITE;

    /* The server refusing: the pages tell. */
    server_refuses = 1;
    assert( get_committed_size( &view, memory, ~(size_t)0, &vprot, ~VPROT_WRITEWATCH ) == 4 * PAGE );
    assert( vprot & VPROT_COMMITTED );
    assert( get_committed_size( &view, memory + 2 * PAGE + 5, ~(size_t)0, &vprot, ~VPROT_WRITEWATCH ) == 2 * PAGE );
    assert( get_committed_size( &view, memory + 6 * PAGE, ~(size_t)0, &vprot, ~VPROT_WRITEWATCH ) == 10 * PAGE );
    assert( !(vprot & VPROT_COMMITTED) );
    assert( get_committed_size( &view, memory + 6 * PAGE, 3 * PAGE, &vprot, ~VPROT_WRITEWATCH ) == 3 * PAGE );
    assert( get_committed_size( &view, memory + 15 * PAGE, ~(size_t)0, &vprot, VPROT_COMMITTED ) == PAGE );
    assert( traces == 1 );

    /* The server answering: its range, as before. */
    server_refuses = 0;
    server_size = 2 * PAGE;
    server_committed = 0;
    assert( get_committed_size( &view, memory + 6 * PAGE, ~(size_t)0, &vprot, VPROT_COMMITTED ) == 2 * PAGE );
    server_committed = 1;
    assert( get_committed_size( &view, memory + 8 * PAGE, ~(size_t)0, &vprot, VPROT_COMMITTED ) == 2 * PAGE );
    assert( (vprot & VPROT_COMMITTED) && (pages[8] & VPROT_COMMITTED) && (pages[9] & VPROT_COMMITTED) &&
            !(pages[10] & VPROT_COMMITTED) );

    /* Not SEC_RESERVE: the pages, as before. */
    view.protect = 0;
    assert( get_committed_size( &view, memory + 10 * PAGE, ~(size_t)0, &vprot, ~VPROT_WRITEWATCH ) == 6 * PAGE );
    puts( "VirtualQuery of a reserved view: all cases pass" );
    return 0;
}
'''


def run(work, label, virtual):
    body = function(virtual, 'static SIZE_T get_committed_size(')
    c = work / f'{label}.c'
    c.write_text(FIXTURE.replace('@FUNCTION@', body))
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-D__SWITCH__', '-Wall', '-Wno-address', '-Wno-unused-function',
                            '-fsanitize=address,undefined', str(c), '-o', str(work / label)],
                           capture_output=True, text=True)
    if built.returncode:
        return False, built.stderr
    ran = subprocess.run([str(work / label)], capture_output=True, text=True, timeout=60)
    return ran.returncode == 0, ran.stdout + ran.stderr


work = Path(tempfile.mkdtemp(prefix='reserve-query-'))
try:
    passed, output = run(work, 'query', virtual0)
    print(output, end='')
    assert passed, output
    mutants = [
        ('an empty region, as before', '        if (!size && offset < view->size)\n', '        if (0)\n'),
        ('the size asked not kept', '            size = min( view->size - offset, max_size );\n            return get_vprot',
         '            size = view->size - offset;\n            return get_vprot'),
        ('past the view', '            size = min( view->size - offset, max_size );\n            return get_vprot',
         '            size = min( view->size, max_size );\n            return get_vprot'),
        ('the view as one region', '            return get_vprot_range_size( base, size, vprot_mask, vprot );\n'
         '        }\n#endif', '            return size;\n        }\n#endif'),
        ('traced every time', '            if (!__atomic_exchange_n( &reported, 1, __ATOMIC_RELAXED ) && &wine_nx_runtime_trace)',
         '            if (&wine_nx_runtime_trace)'),
    ]
    for label, old, new in mutants:
        assert virtual0.count(old) == 1, label
        passed, output = run(work, 'mutant', virtual0.replace(old, new))
        assert not passed, f'mutant passes: {label}'
        print(f'mutant fails as it should: {label}')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('VirtualQuery never answers an empty region on Horizon: all cases and mutants pass')
