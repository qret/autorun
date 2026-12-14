#!/usr/bin/env python3
"""A range given up with no room to come back (dlls/ntdll/unix/horizon.c,
page_out_backing_again_locked, page_out_refill_locked).

create_backing_locked compresses nothing for a range coming back
(page_out_refilling) and leaves file pages alone for 100 ms after a reclaim
that found none, so a compressed chunk the program touched while memory was
short failed to come back, and the fault ended the run. Now more is given up
-- file pages at once, compression with packing allowed -- and the backing is
asked for again, a few times, before the restore fails.

1. Host: the real page_out_backing_again_locked over stubs of what it calls.
   A retry that compression rescues; one nothing rescues; no compression on a
   thread holding a lock it takes; the switch; the line said; one refusal
   counted for one request. Mutants must fail.
2. Static: page_out_refill_locked asks again before it fails, while the range
   is still marked as coming back; the switch is read before compression is
   set up and said in [INIT]; the test runs with the rest."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='refill-retry.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    """The definition of the function head names, prototypes skipped."""
    start = text.index(head)
    while ';' in text[start:text.index('{', start)]:
        start = text.index(head, start + 1)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def define(name):
    line = next(l for l in horizon.split('\n') if l.startswith('#define ' + name + ' '))
    return line + '\n'


again = function(horizon, 'static struct horizon_backing *page_out_backing_again_locked(')
host = r'''
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define MAP_PRIVATE 2
struct horizon_backing { size_t size; };
static struct horizon_backing made;
static int page_out_refilling, wine_nx_page_out_no_retry, files_on, cmem_on = 1, refused;
static struct { int pages; } file_pages = { 1 };
static unsigned long long horizon_memory_refusals;
static size_t room, cmem_gives, files_give;
static unsigned int creates, cmem_calls, file_calls, lines;
static char last_line[256];
static BOOL file_pages_active( void ) { return files_on; }
static BOOL cmem_active( void ) { return cmem_on; }
static BOOL native_reclaim_refused( void ) { return refused; }
/* As the real ones: compression gives nothing while a range comes back. */
static size_t cmem_reclaim_locked( size_t size, BOOL may_probe )
{
    assert( size >= 65536 && may_probe );
    cmem_calls++;
    if (page_out_refilling) return 0;
    room += cmem_gives;
    return cmem_gives;
}
static size_t file_pages_reclaim_locked( size_t size, BOOL try_store )
{
    assert( size >= 65536 && !try_store );
    file_calls++;
    room += files_give;
    return files_give;
}
static struct horizon_backing *create_backing_locked( size_t size, int prot, int fd, long offset, int flags )
{
    assert( prot == 3 && fd == -1 && !offset && flags == MAP_PRIVATE && page_out_refilling == 1 );
    creates++;
    if (room < size)
    {
        horizon_memory_refusals++;
        return NULL;
    }
    room -= size;
    made.size = size;
    return &made;
}
static void wine_nx_runtime_trace( const char *message )
{
    lines++;
    snprintf( last_line, sizeof(last_line), "%s", message );
}
''' + define('PAGE_OUT_RETRIES') + define('PAGE_OUT_RETRY_GIVE') + \
    'static unsigned long long page_out_retried, page_out_rescued;\n' + again + r'''
static struct horizon_backing *try_again( void )
{
    struct horizon_backing *backing;

    /* As page_out_refill_locked: the first try failed and counted its refusal. */
    page_out_refilling = 1;
    horizon_memory_refusals++;
    backing = page_out_backing_again_locked( (char *)0x50000000, 65536, 3 );
    assert( page_out_refilling == 1 );
    page_out_refilling = 0;
    return backing;
}
int main( void )
{
    char *start = (char *)0x50000000;

    /* Compression has chunks to pack: the range comes back on the first retry. */
    cmem_gives = 1048576;
    assert( try_again() == &made && creates == 1 && cmem_calls == 1 && file_calls == 0 );
    assert( horizon_memory_refusals == 1 && lines == 1 && strstr( last_line, "it came back" ) );
    assert( strstr( last_line, "1 tries" ) && strstr( last_line, "1024 KB given up" ) && strstr( last_line, "(1 of 1" ) );
    /* File pages too, when they are on. */
    files_on = 1;
    files_give = 65536;
    cmem_gives = 0;
    room = 0;
    assert( try_again() == &made && file_calls == 1 && cmem_calls == 2 );
    /* Nothing to give: refused after every try, one refusal for the request. */
    files_give = 0;
    room = 0;
    creates = 0;
    assert( !try_again() && creates == 3 && horizon_memory_refusals == 3 );
    assert( strstr( last_line, "3 tries" ) && strstr( last_line, "it did not" ) && strstr( last_line, "(2 of 3" ) );
    /* A thread holding a lock compression takes: file pages alone. */
    refused = 1;
    cmem_gives = 1048576;
    cmem_calls = 0;
    assert( !try_again() && !cmem_calls );
    refused = 0;
    /* The switch: nothing tried, nothing said. */
    wine_nx_page_out_no_retry = 1;
    creates = file_calls = cmem_calls = 0;
    lines = 0;
    assert( !try_again() && !creates && !file_calls && !cmem_calls && !lines );
    wine_nx_page_out_no_retry = 0;
    /* A run of them: the first 16 said, then at powers of two. */
    lines = 0;
    for (unsigned int i = 0; i < 100; i++)
    {
        room = 0;
        try_again();
    }
    assert( page_out_retried == 104 && lines == 16 - 4 + 2 );   /* 5..16, 32, 64 */
    (void)start;
    puts( "a range with no room to come back: more given up, asked again, said, one refusal" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-unused-but-set-variable', '-Wno-unused-variable',
                            '-fsanitize=address,undefined', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


result = run('original', host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
mutants = {
    'compression still off while it comes back': ('            page_out_refilling = 0;\n', ''),
    'the refilling mark lost': ('            page_out_refilling = refilling;\n', '            page_out_refilling = 0;\n'),
    'asked once more only': ('round < PAGE_OUT_RETRIES && !backing', 'round < 1 && !backing'),
    'a refusal for every try': ('    __atomic_store_n( &horizon_memory_refusals, refusals, __ATOMIC_RELAXED );\n', ''),
    'compression under a lock it takes': ('if (cmem_active() && !native_reclaim_refused())', 'if (cmem_active())'),
    'the switch ignored': ('    if (wine_nx_page_out_no_retry) return NULL;\n', ''),
    'file pages not asked': ('            given += file_pages_reclaim_locked( PAGE_OUT_RETRY_GIVE, FALSE );\n', ''),
    'every retry said': ('    if (retried <= 16 || !(retried & (retried - 1)))', '    if (1)'),
}
for name, (old, new) in mutants.items():
    assert host.count(old) == 1, name
    result = run(name.replace(' ', '-'), host.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- 2. Static -----------------------------------------------------------
def static_error(h, rt):
    refill = function(h, 'static int page_out_refill_locked(')
    first = refill.index('backing = create_backing_locked( size, piece->prot, -1, 0, MAP_PRIVATE );')
    if 'if (!backing) backing = page_out_backing_again_locked( start, size, piece->prot );' not in refill:
        return 'no retry'
    retry = refill.index('page_out_backing_again_locked(')
    if not refill.index('page_out_refilling++;') < first < retry < refill.index('page_out_refilling--;'):
        return 'the retry outside the refill'
    if 'if (!backing)' not in refill[retry:]:
        return 'the failure not after the retry'
    if '"%.*sno-refill-retry.txt"' not in rt or \
            'wine_nx_page_out_no_retry = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );' \
            not in rt or rt.index('"%.*sno-refill-retry.txt"') > rt.index('horizon_cmem_configure( runtime_compress_memory'):
        return 'the switch not read before compression is set up'
    init = function(h, 'int horizon_cmem_configure(')
    if 'refill_retry=%d' not in init or '!wine_nx_page_out_no_retry );' not in init:
        return 'the switch not said in [INIT]'
    return None


assert static_error(horizon, runtime) is None, static_error(horizon, runtime)
static_mutants = {
    'no retry': (horizon.replace('    if (!backing) backing = page_out_backing_again_locked( start, size, piece->prot );\n', '', 1),
                 runtime),
    'retry after the mark': (horizon.replace(
        '    if (!backing) backing = page_out_backing_again_locked( start, size, piece->prot );\n    page_out_refilling--;\n',
        '    page_out_refilling--;\n    if (!backing) backing = page_out_backing_again_locked( start, size, piece->prot );\n', 1),
        runtime),
    'switch not read': (horizon, runtime.replace('"%.*sno-refill-retry.txt"', '"%.*sno-refill.txt"', 1)),
    'switch not said': (horizon.replace(' refill_retry=%d:', ':', 1), runtime),
}
for name, args in static_mutants.items():
    assert args != (horizon, runtime), 'mutant did not apply: ' + name
    assert static_error(*args) is not None, 'mutant survived: ' + name
print('static: the retry before the failure, inside the refill; the switch read and said (%d mutants caught)'
      % len(static_mutants))
assert 'python3 "$root/horizon-wine/tests/check_refill_retry.py"' in console
print(f'Refill retry check passed; scratch in {work}')
