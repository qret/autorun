#!/usr/bin/env python3
"""Three lines for players' logs (carafe-nx 0089, 0091, 0092):

- [SEH]: the first 32 exceptions a program raises (dlls/ntdll/unix/thread.c,
  nx_trace_raised_exception), with the type of a C++ throw read from MSVC's
  ThrowInfo for a 32-bit program (pointers) and a 64-bit one (offsets from
  the module); run on the host as it is in the source.
- [XINPUT]: the game's first read of player 1 and the first press that
  reaches it (horizon-wine/source/xinput_unix.c), through
  tests/xinput_nx_pad.c, which takes the file whole.
- [UNIXLIB]: a builtin DLL that gets no unix calls (dlls/ntdll/unix/
  virtual.c, load_builtin_unixlib), read from the source.

Then makes sure mutants of each fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
thread_c = (root / 'dlls/ntdll/unix/thread.c').read_text()
xinput_c = (root / 'horizon-wine/source/xinput_unix.c').read_text()
virtual_c = (root / 'dlls/ntdll/unix/virtual.c').read_text()
work = Path(tempfile.mkdtemp(prefix='raise-diagnostics-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(text, head):
    start = text.index(head)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


seh_fixture = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef uintptr_t ULONG_PTR;
typedef unsigned int DWORD;
typedef uint64_t DWORD64;
typedef int BOOL;
typedef size_t SIZE_T;
typedef struct
{
    DWORD ExceptionCode, ExceptionFlags;
    void *ExceptionRecord, *ExceptionAddress;
    DWORD NumberParameters;
    ULONG_PTR ExceptionInformation[15];
} EXCEPTION_RECORD;
/* The registers it reads at an access violation (2d9942ec): ARM64EC's
 * x86 ones in the ARM64 context. */
typedef struct { DWORD64 X[29]; DWORD64 Fp, Lr, Sp, Pc; } CONTEXT;
#define STATUS_ACCESS_VIOLATION 0xc0000005
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
/* Where a 32-bit game's x86 code was (ca0f2610): asked only when the runtime
 * has wine_nx_guest_x86_here, which this test leaves out. */
#define NtCurrentTeb() ((void *)0)
#define DBG_PRINTEXCEPTION_C 0x40010006
#define DBG_PRINTEXCEPTION_WIDE_C 0x4001000A
#define GetCurrentThreadId() 0x2a

/* Readable: the two blocks the throws are laid out in. */
static unsigned char *block32, *block64;
static BOOL virtual_check_buffer_for_read( const void *ptr, SIZE_T size )
{
    const unsigned char *p = ptr;
    return (p >= block32 && p + size <= block32 + 4096) || (p >= block64 && p + size <= block64 + 4096);
}
'''

seh_test = r'''
static int lines;
static char last[400];
void wine_nx_runtime_trace( const char *msg )
{
    lines++;
    snprintf( last, sizeof(last), "%s", msg );
}

static void put32( unsigned char *at, unsigned int value ) { memcpy( at, &value, 4 ); }

int main( void )
{
    EXCEPTION_RECORD rec;
    unsigned int base32;
    int i;

    /* A 32-bit program's throw: pointers below 4 GB. ThrowInfo at 0, the
     * catchable type array at 64, the catchable type at 128, the type
     * descriptor at 192: vtable and spare, 4 bytes each, then the name. */
    block32 = mmap( NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0 );
    assert( block32 != MAP_FAILED && (uintptr_t)block32 < 0x100000000ull );
    base32 = (unsigned int)(uintptr_t)block32;
    put32( block32 + 12, base32 + 64 );
    put32( block32 + 64, 1 );
    put32( block32 + 68, base32 + 128 );
    put32( block32 + 132, base32 + 192 );
    strcpy( (char *)block32 + 200, ".?AVbad_alloc@std@@" );
    memset( &rec, 0, sizeof(rec) );
    rec.ExceptionCode = 0xe06d7363;
    rec.ExceptionFlags = 1;
    rec.ExceptionAddress = (void *)0x401000;
    rec.NumberParameters = 3;
    rec.ExceptionInformation[0] = 0x19930520;
    rec.ExceptionInformation[1] = 0x12345678;
    rec.ExceptionInformation[2] = base32;
    nx_trace_raised_exception( &rec, NULL );
    assert( lines == 1 && strstr( last, "[SEH] raised tid=002a code=e06d7363 at 0x401000 flags=1 params=3: 19930520" ) );
    assert( strstr( last, " .?AVbad_alloc@std@@" ) );

    /* A 64-bit program's: offsets from the module in the fourth parameter,
     * and a type descriptor of two pointers before the name. */
    block64 = malloc( 4096 );
    memset( block64, 0, 4096 );
    put32( block64 + 12, 64 );
    put32( block64 + 64, 2 );
    put32( block64 + 68, 128 );
    put32( block64 + 132, 192 );
    strcpy( (char *)block64 + 208, ".?AVexception@std@@" );
    rec.NumberParameters = 4;
    rec.ExceptionInformation[2] = (ULONG_PTR)block64;
    rec.ExceptionInformation[3] = (ULONG_PTR)block64;
    nx_trace_raised_exception( &rec, NULL );
    assert( lines == 2 && strstr( last, " .?AVexception@std@@" ) && strstr( last, "params=4" ) );

    /* What cannot be read leaves the type out; other exceptions have none. */
    put32( block64 + 132, 4090 );
    nx_trace_raised_exception( &rec, NULL );
    assert( lines == 3 && !strstr( last, ".?AV" ) );
    memset( &rec, 0, sizeof(rec) );
    rec.ExceptionCode = 0xc0000005;
    rec.NumberParameters = 2;
    rec.ExceptionInformation[1] = 0x10;
    nx_trace_raised_exception( &rec, NULL );
    assert( lines == 4 && strstr( last, "code=c0000005" ) && strstr( last, "params=2: 0 10 0 " ) );

    /* With its context, an access violation says the x86 registers and what
     * a readable one points at; the line counts as one of the 32. */
    {
        CONTEXT context;
        memset( &context, 0, sizeof(context) );
        context.X[8] = (ULONG_PTR)block32;
        context.X[0] = 0x10;                   /* below 64 KB: not followed */
        context.Sp = 0x7000;
        context.Pc = 0x401234;
        nx_trace_raised_exception( &rec, &context );
        assert( lines == 8 && strstr( last, "[SEH] tid=002a rax=" ) && strstr( last, "never compressed lately" ) );
        lines -= 3;
    }

    /* Debug prints and thread names are left out. */
    rec.ExceptionCode = DBG_PRINTEXCEPTION_C;
    nx_trace_raised_exception( &rec, NULL );
    rec.ExceptionCode = DBG_PRINTEXCEPTION_WIDE_C;
    nx_trace_raised_exception( &rec, NULL );
    rec.ExceptionCode = 0x406d1388;
    nx_trace_raised_exception( &rec, NULL );
    assert( lines == 5 );

    /* The first 32 only. */
    rec.ExceptionCode = 0xc0000094;
    for (i = 0; i < 100; i++) nx_trace_raised_exception( &rec, NULL );
    assert( lines == 32 );
    printf( "[SEH]: 32-bit and 64-bit C++ throw types, unreadable ones left out, prints skipped, 32 at most\n" );
    return 0;
}
'''


def seh_run(name, text):
    tree = work / ('seh-' + name)
    tree.mkdir()
    body = function(text, 'static const char *nx_cxx_type_name(') + function(text, 'static void nx_trace_raised_exception(')
    (tree / 'test.c').write_text(seh_fixture + body + seh_test)
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', str(tree / 'test.c'),
                    '-o', str(tree / 'test')], check=True)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


def xinput_run(name, text):
    tree = work / ('xinput-' + name)
    (tree / 'horizon-wine/source').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir()
    (tree / 'dlls/xinput1_3').mkdir(parents=True)
    (tree / 'horizon-wine/source/xinput_unix.c').write_text(text)
    for path in ('horizon-wine/source/input_profile.h', 'horizon-wine/tests/xinput_nx_pad.c',
                 'dlls/xinput1_3/nx_pad.h', 'dlls/xinput1_3/nx_pad_ask.h'):
        shutil.copy(root / path, tree / path)
    for header in (root / 'horizon-wine/source').glob('*.h'):
        if not (tree / 'horizon-wine/source' / header.name).exists():
            shutil.copy(header, tree / 'horizon-wine/source' / header.name)
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
                    '-I', str(root / 'horizon-wine/tests/xinput-shims'), '-I', str(root / 'include'),
                    str(tree / 'horizon-wine/tests/xinput_nx_pad.c'), str(root / 'horizon-wine/source/input_profile.c'),
                    '-lm', '-o', str(tree / 'test')], check=True)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


def unixlib_checks(text):
    load = function(text, 'static NTSTATUS load_builtin_unixlib(')
    entry = load.index('    if (!status && entry) status = entry();\n')
    switch = load.index('#ifdef __SWITCH__\n    /* A builtin DLL that asked for its unix calls')
    assert entry < switch < load.index('    return status;\n}', switch)
    part = load[switch:load.index('#endif\n', switch)]
    assert '    if (status)\n' in part and '__atomic_add_fetch( &reported, 1, __ATOMIC_RELAXED ) <= 16)' in part
    assert '"[UNIXLIB] %s at %p has no unix calls%s, status %#x"' in part
    assert 'wine_nx_module_export_name( module )' in part and 'wine_nx_runtime_trace( message );' in part


result = seh_run('original', thread_c)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
result = xinput_run('original', xinput_c)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
unixlib_checks(virtual_c)
print('[UNIXLIB]: a builtin DLL with no unix calls logged, 16 at most')
raise_c = function(thread_c, 'NTSTATUS WINAPI NtRaiseException(')
assert raise_c.index('    if (first_chance) nx_trace_raised_exception( rec, context );\n') < raise_c.index('send_debug_event(')

seh = function(thread_c, 'static const char *nx_cxx_type_name(') + function(thread_c, 'static void nx_trace_raised_exception(')
seh_mutants = {
    '64-bit name where a 32-bit one is': ('        name_offset = 16;\n', ''),
    'offsets taken for pointers': ('        base = rec->ExceptionInformation[3];\n', ''),
    'no limit': ('> 32) return;', '> 320) return;'),
    'thread names logged': (' || rec->ExceptionCode == 0x406d1388)', ')'),
    'C++ types only for 64-bit': ('    else if (rec->NumberParameters != 3) return "";\n', '    else return "";\n'),
}
for name, (old, new) in seh_mutants.items():
    assert seh.count(old) == 1 and thread_c.count(old) == 1, name
    result = seh_run(name.replace(' ', '-'), thread_c.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: [SEH], {name}')

# A question whether the pad is there (ask) is noted apart from a read (efd1cc9c).
xinput_mutants = {
    'not noted': ('    nx_xinput_note( params, ask );\n', '    (void)ask;\n'),
    'rumble is a read': ('    nx_xinput_read( &state );\n', '    nx_xinput_read( &state );\n    nx_xinput_note( &state, 0 );\n'),
    'noted every time': ('!__atomic_exchange_n( &read_noted, 1, __ATOMIC_RELAXED )',
                         '!__atomic_exchange_n( &read_noted, 0, __ATOMIC_RELAXED )'),
    'a press without buttons': ('if (!ask && params->connected && params->state.Gamepad.wButtons &&\n',
                                'if (!ask && params->connected &&\n'),
}
for name, (old, new) in xinput_mutants.items():
    assert xinput_c.count(old) == 1, name
    result = xinput_run(name.replace(' ', '-'), xinput_c.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: [XINPUT], {name}')

load = function(virtual_c, 'static NTSTATUS load_builtin_unixlib(')
for name, (old, new) in {
    'no limit': ('<= 16)', '<= 160)'),
    'logged before the entry runs': ('    if (!status && entry) status = entry();\n#ifdef __SWITCH__\n    /* A builtin',
                                     '#ifdef __SWITCH__\n    /* A builtin'),
}.items():
    assert load.count(old) == 1, name
    try:
        unixlib_checks(virtual_c.replace(load, load.replace(old, new)))
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: [UNIXLIB], {name}')
        continue
    raise AssertionError(f'mutant survived: [UNIXLIB], {name}')
print(f'raise diagnostics check passed; scratch in {work}')
