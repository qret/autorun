#!/usr/bin/env python3
"""FEX's code reserve (horizon-wine/source/native_heap.c, code_reserve;
fex_jit.c, create_code_arena and report_arena; runtime.c, [INIT] and
[MEMUSE]).

An earlier build's Mewgenics stopped entering a level: FEX got no 16 MB in one piece for
its code ("Couldn't allocate ... byte code buffer"), the heap's 192 MB reserve
given to the game in the menu, and nothing of it in the log. Now
16 MB of the 192 are a block only an arena's block of FEX takes, before the
game's 176; taken again first when the heap has room; a refused buffer and the
reserve given are lines, the refusals counted in [MEMUSE].

1. Host: the real native_heap.c (check_native_heap.py's stubs of newlib) and
   the real fex_jit.c, the Switch side with the kernel's calls faked, linked
   together. Off: the 192 MB in one block, as before. On: laid out again as
   176 + 16, the 16 MB 2 MB aligned; the game fills the heap and has the 176
   but never the 16; FEX's 32 MB buffer refused with the reserve still held,
   its 16 MB buffer given the reserve, the next refused; lines and counts; the
   first 16 refusals said, then powers of two; only the 16 MB refusal a
   "[FEXCODE] refused" (a larger one FEX halves is "declined"); the
   line written with neither mapping_lock nor the heap's lock held; taken
   again only with the margin, but laid out again without it;
   FEX's reserve before the game's; a request that could not fit leaves the
   game's reserve. Mutants of both files must fail.
2. Static: the switch is set from runtime_fex after FEX is chosen, said in
   [INIT]; [FEXCODE] refused is a refusal for the memory lines; the test runs
   with the rest."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source_dir = root / 'horizon-wine/source'
heap_source = (source_dir / 'native_heap.c').read_text()
heap_source = heap_source.replace('#include <malloc.h>', '').replace('#include <sys/reent.h>', '')
jit_source = (source_dir / 'fex_jit.c').read_text(encoding='utf-8')
runtime = (source_dir / 'runtime.c').read_text(encoding='utf-8')
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()
native_test = (root / 'horizon-wine/tests/check_native_heap.py').read_text()
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='fex-code-reserve.', dir=os.environ.get('TMPDIR')))

# check_native_heap.py's stubs of newlib and its lock, as they are.
heap_stubs = native_test.split("fixture = r'''", 1)[1].split('/* IMPLEMENTATION */', 1)[0]
spill_switch = '    result = spill_alloc_locked( size, alignment );'
assert heap_source.count(spill_switch) == 1

heap_main = r'''
/* For the FEX side, which has no _REENT of its own. */
void *native_test_memalign( size_t alignment, size_t size ) { return __wrap__memalign_r( _REENT, alignment, size ); }
void *native_test_calloc( size_t count, size_t size ) { return __wrap__calloc_r( _REENT, count, size ); }
void native_test_free( void *pointer ) { __wrap__free_r( _REENT, pointer ); }
int native_test_locked( void ) { return locks != 0; }
extern unsigned int fex_lines, fex_refused_lines;
extern char fex_line[400];
static const size_t mb = 1048576;
static void *game[256];
static unsigned int games;

/* The game's 2 MB blocks until the heap refuses one. */
static void fill( void )
{
    /* Not newlib's free room: posix_memalign here never runs out. */
    wine_nx_native_aligned_small = 0;
    while (games < 256 && (game[games] = __wrap__memalign_r( _REENT, 2 * mb, 2 * mb ))) games++;
    assert( games < 256 );
}
static void empty( unsigned int count )
{
    while (count-- && games) __wrap__free_r( _REENT, game[--games] );
}
static size_t tick( void )
{
    unsigned int given, taken;
    size_t largest;
    return wine_nx_native_ballast_tick( &given, &taken, &largest );
}
static int state( size_t *held )
{
    unsigned int given;
    return wine_nx_native_code_reserve_state( held, &given );
}

int main( void )
{
    pthread_mutexattr_t attributes;
    size_t held, free_bytes;
    void *top, *p;

    assert( !pthread_mutexattr_init( &attributes ) );
    assert( !pthread_mutexattr_settype( &attributes, PTHREAD_MUTEX_RECURSIVE ) );
    assert( !pthread_mutex_init( &mutex, &attributes ) );
    for (unsigned int i = 0; i < 128; i++)
        __malloc_av_[2 * i + 2] = __malloc_av_[2 * i + 3] =
            (struct horizon_heap_chunk *)((char *)&__malloc_av_[2 * i + 2] - 2 * sizeof(size_t));
    /* 64 KB held at the top: a block taken at a free piece's end is 2 MB
     * aligned only if asked so. */
    top = __wrap__memalign_r( _REENT, 65536, 65536 );
    assert( top );

    /* Off, as before: the reserve in one block of 32 MB (192 on the
     * console), no code reserve, FEX's 16 MB refused once the game had it. */
    assert( tick() == 32 * mb && !code_reserve && state( &held ) == 0 && !held );
    fill();
    assert( !ballast && ballast_given == 1 );
    assert( fex_create( 16 * mb ) == ENOMEM && fex_refused_lines == 1 );
    assert( strstr( fex_line, "[FEXCODE] refused FEX 16384 KB of code memory (arena of 16384 KB, at backing" ) == fex_line &&
            strstr( fex_line, "; code reserve off; heap " ) && strstr( fex_line, "; refusal 1" ) );
    empty( 256 );

    /* Taken again in one block; then on: laid out again, 16 + 16 MB (176 +
     * 16 on the console), the code reserve 2 MB aligned. */
    assert( tick() == 32 * mb && ballast && ballast_size == 32 * mb );
    wine_nx_native_code_reserve = 1;
    assert( tick() == 16 * mb && ballast_size == 16 * mb && code_reserve && code_reserve_taken == 1 );
    assert( state( &held ) == 1 && held == 16 * mb && !((uintptr_t)code_reserve % (2 * mb)) );
    /* The game fills the heap: it has the 16 MB reserve, never FEX's. */
    fill();
    assert( !ballast && ballast_given == 2 && code_reserve );
    fail_allocations = 1;
    assert( !__wrap__malloc_r( _REENT, 64 ) && code_reserve );
    fail_allocations = 0;
    assert( !__wrap__memalign_r( _REENT, 2 * mb, 16 * mb ) && code_reserve );
    /* Under use, only a block it holds: not 18 MB, not 4 MB aligned. */
    wine_nx_native_code_reserve_use( 1 );
    assert( !__wrap__memalign_r( _REENT, 2 * mb, 18 * mb ) && code_reserve );
    assert( !__wrap__memalign_r( _REENT, 4 * mb, 16 * mb ) && code_reserve );
    assert( !wine_nx_native_code_reserve_use( 0 ) && !code_reserve_depth );

    /* FEX: 32 MB refused, the reserve held -- FEX asks for half, so a line
     * but no shortage; 16 MB given it; 16 MB more refused. */
    assert( fex_create( 32 * mb ) == ENOMEM && fex_refused_lines == 1 && fex_lines == 2 );
    assert( strstr( fex_line, "[FEXCODE] declined FEX 32768 KB of code memory (arena of 32768 KB, at backing" ) == fex_line &&
            strstr( fex_line, "), FEX asks for half: no shortage yet; code reserve held, for buffers up to 16 MB; heap " ) &&
            strstr( fex_line, "; refusal 2" ) );
    assert( fex_create( 16 * mb ) == 0 && !code_reserve && code_reserve_given == 1 && fex_refused_lines == 1 );
    assert( strstr( fex_line, "[FEXCODE] code reserve given: FEX's 16384 KB code buffer had no room elsewhere" ) == fex_line &&
            strstr( fex_line, "given 1 time(s)" ) );
    assert( state( &held ) == 2 && !held && !code_reserve_depth );
    /* use(0) says only what went meanwhile. */
    wine_nx_native_code_reserve_use( 1 );
    wine_nx_native_code_reserve_use( 1 );
    assert( !wine_nx_native_code_reserve_use( 0 ) && !wine_nx_native_code_reserve_use( 0 ) );
    assert( fex_create( 16 * mb ) == ENOMEM && fex_refused_lines == 2 );
    assert( strstr( fex_line, "[FEXCODE] refused FEX 16384 KB" ) == fex_line &&
            strstr( fex_line, "; code reserve given already, not taken again yet; heap " ) );
    /* Each of the first 16 refusals is a line, then each power of two. */
    for (unsigned int i = 0; i < 17; i++) assert( fex_create( 32 * mb ) == ENOMEM );
    assert( wine_nx_fex_code_refusals() == 20 && fex_lines == 17 && fex_refused_lines == 2 );
    assert( !wine_nx_fex_jit_release() );

    /* Taken again, before the game's, only with the margin beside it (16 MB here). */
    free_bytes = wine_nx_native_heap_free_lower_bound();
    assert( free_bytes < 32 * mb );
    assert( !tick() && !code_reserve );
    while (wine_nx_native_heap_free_lower_bound() < 30 * mb) empty( 1 );
    assert( !tick() && !code_reserve );
    empty( 2 );
    assert( !tick() && code_reserve && code_reserve_taken == 2 );
    empty( 256 );
    assert( tick() == 16 * mb && code_reserve && ballast );

    /* FEX's reserve before the game's: the game's stays held. */
    wine_nx_native_ballast_keep( 1 );
    fill();
    wine_nx_native_ballast_keep( 0 );
    assert( ballast && code_reserve );
    assert( fex_create( 16 * mb ) == 0 && !code_reserve && ballast );
    assert( !wine_nx_fex_jit_release() );
    empty( 256 );
    assert( tick() == 16 * mb && code_reserve && ballast );

    /* A request that could not fit with the game's 16 MB leaves it: 32 MB
     * would let it, and it would still fail. */
    free_bytes = wine_nx_native_heap_free_lower_bound();
    p = __wrap__memalign_r( _REENT, 2 * mb, (free_bytes + 20 * mb) & ~(2 * mb - 1) );
    assert( !p && ballast && code_reserve );

    /* Off again: given up, the game's laid out at 32 MB. */
    wine_nx_native_code_reserve = 0;
    assert( tick() == 32 * mb && !code_reserve && state( &held ) == 0 );

    /* Laid out again with the heap tight, less than the margin free beside
     * the game's reserve: the 32 MB let go hold both blocks (the
     * game's was lost until 304 MB were free on the console). */
    wine_nx_native_ballast_keep( 1 );
    fill();
    wine_nx_native_ballast_keep( 0 );
    assert( ballast && ballast_size == 32 * mb && wine_nx_native_heap_free_lower_bound() < 16 * mb );
    wine_nx_native_code_reserve = 1;
    assert( tick() == 16 * mb && ballast && ballast_size == 16 * mb && code_reserve );
    wine_nx_native_code_reserve = 0;
    empty( 256 );
    __wrap__free_r( _REENT, top );
    puts( "FEX code reserve: off as before; on, the game never has it, FEX's least buffer does, before the "
          "game's reserve; lines, counts, margin and layout" );
    return 0;
}
'''

jit_side = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "switch.h"
void *native_test_memalign( size_t alignment, size_t size );
void *native_test_calloc( size_t count, size_t size );
void native_test_free( void *pointer );
int native_test_locked( void );
#define aligned_alloc native_test_memalign
#define calloc native_test_calloc
#define free native_test_free
#include "fex_jit.c"
#undef aligned_alloc
#undef calloc
#undef free
int envIsSyscallHinted( unsigned int call ) { return call == 0x4b || call == 0x4c; }
void horizon_get_address_space_limits( void **start, void **limit )
{ *start = (void *)0x200000; *limit = (void *)0x8000000000ULL; }
static uintptr_t next_reservation = 0x20000000;
void *horizon_reserve_native_code( size_t size, void **token )
{ void *at = (void *)next_reservation; next_reservation += size; *token = at; return at; }
void horizon_release_native_code( void *token ) { assert( token ); }
static Handle handles;
Result svcCreateCodeMemory( Handle *handle, void *backing, size_t size )
{ assert( backing && size ); *handle = ++handles; return 0; }
Result svcControlCodeMemory( Handle handle, unsigned int op, void *address, size_t size, unsigned int perm )
{ (void)handle; (void)op; (void)address; (void)size; (void)perm; return 0; }
Result svcCloseHandle( Handle handle ) { (void)handle; return 0; }
void armDCacheFlush( void *address, size_t size ) { (void)address; (void)size; }
void armICacheInvalidate( void *address, size_t size ) { (void)address; (void)size; }

unsigned int fex_lines, fex_refused_lines;
char fex_line[400];
/* runtime.c's: neither FEX's lock nor the heap's held while a line is written. */
void wine_nx_runtime_trace( const char *message )
{
    assert( !pthread_mutex_trylock( &mapping_lock ) );
    pthread_mutex_unlock( &mapping_lock );
    assert( !native_test_locked() );
    snprintf( fex_line, sizeof(fex_line), "%s", message );
    fex_lines++;
    if (!strncmp( message, "[FEXCODE] refused", 17 )) fex_refused_lines++;
}
/* FEX asking for a code buffer, as fex_unix.c does. */
int fex_create( size_t size )
{
    void *rx, *rw;
    return wine_nx_fex_jit_create( size, &rx, &rw );
}
'''


def run(name, heap, jit):
    tree = work / name
    tree.mkdir()
    (tree / 'heap.c').write_text(heap_stubs + '#include <errno.h>\n#include "fex_jit.h"\nint fex_create( size_t size );\n' +
                                 heap.replace(spill_switch,
                                              '    result = spill_off ? NULL : spill_alloc_locked( size, alignment );') +
                                 heap_main)
    (tree / 'fex_jit.c').write_text(jit, encoding='utf-8')
    (tree / 'jit.c').write_text(jit_side)
    flags = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-pthread', '-fsanitize=address,undefined',
             '-D__SWITCH__', '-I', str(source_dir), '-I', str(root / 'horizon-wine/tests/fex_horizon'), '-I', str(tree)]
    built = subprocess.run([cc, *flags, str(tree / 'heap.c'), str(tree / 'jit.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=120,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


result = run('original', heap_source, jit_source)
assert result.returncode == 0, result.stdout + result.stderr
print(result.stdout, end='')

heap_mutants = {
    'given without use': ('    if (!code_reserve || !code_reserve_depth || size > WINE_NX_CODE_RESERVE_SIZE ||',
                          '    if (!code_reserve || size > WINE_NX_CODE_RESERVE_SIZE ||'),
    'given to a larger block': ('    if (!code_reserve || !code_reserve_depth || size > WINE_NX_CODE_RESERVE_SIZE ||',
                                '    if (!code_reserve || !code_reserve_depth || size > 2 * WINE_NX_CODE_RESERVE_SIZE ||'),
    'given to a larger alignment': ('        alignment > WINE_NX_CODE_RESERVE_ALIGNMENT) return 0;',
                                    '        alignment > 2 * WINE_NX_CODE_RESERVE_ALIGNMENT) return 0;'),
    'never given': ('    if (!result && heap.blocks && code_reserve_give_locked( size, alignment ))\n',
                    '    if (0 && code_reserve_give_locked( size, alignment ))\n'),
    'the game\'s reserve first': (
        '    if (!result && heap.blocks && code_reserve_give_locked( size, alignment ))\n',
        '    if (!result && heap.blocks && ballast_give_locked( size )) result = backing_alloc( &heap, floor, alignment, size );\n'
        '    if (!result && heap.blocks && code_reserve_give_locked( size, alignment ))\n'),
    'went not said': ('    code_reserve_went = 1;\n', ''),
    'went never cleared': ('        if (!code_reserve_depth++) code_reserve_went = 0;', '        code_reserve_depth++;'),
    'never taken again': ('    if (code && !code_reserve && heap.blocks &&', '    if (0 && code && !code_reserve && heap.blocks &&'),
    'taken again without the margin': ('        free_lower_bound_locked() >= WINE_NX_CODE_RESERVE_SIZE + WINE_NX_BALLAST_MARGIN &&',
                                       '        free_lower_bound_locked() >= WINE_NX_CODE_RESERVE_SIZE &&'),
    'not 2 MB aligned': ('backing_alloc( &heap, floor, WINE_NX_CODE_RESERVE_ALIGNMENT, WINE_NX_CODE_RESERVE_SIZE )',
                         'backing_alloc( &heap, floor, BACKING_UNIT, WINE_NX_CODE_RESERVE_SIZE )'),
    '16 MB on top of the 192': ('    wanted = WINE_NX_BALLAST_SIZE - (code ? WINE_NX_CODE_RESERVE_SIZE : 0);',
                                '    wanted = WINE_NX_BALLAST_SIZE;'),
    'not laid out again': ('    if (ballast && ballast_size != wanted)\n', '    if (0)\n'),
    # the margin asked for when laid out again, the reserve lost
    'laid out again with the margin': ('(relaid || free_lower_bound_locked() >= wanted + WINE_NX_BALLAST_MARGIN)',
                                       '(free_lower_bound_locked() >= wanted + WINE_NX_BALLAST_MARGIN + 0 * relaid)'),
    'kept when off': ('    if (code_reserve && !code)\n', '    if (0)\n'),
    'the game\'s reserve given past what fits': (
        '    if (!ballast || size > free_lower_bound_locked() + ballast_size) return 0;',
        '    if (!ballast || size > free_lower_bound_locked() + WINE_NX_BALLAST_SIZE) return 0;'),
    'held said free': ('    state = !wine_nx_native_code_reserve ? 0 : code_reserve ? 1 : 2;',
                       '    state = !wine_nx_native_code_reserve ? 0 : 2;'),
}
jit_mutants = {
    'asked without use': ('    if (wine_nx_native_code_reserve_use) wine_nx_native_code_reserve_use( 1 );\n', ''),
    'reserve given not seen': ('    if (wine_nx_native_code_reserve_use && wine_nx_native_code_reserve_use( 0 )) *reserve_given = 1;',
                               '    if (wine_nx_native_code_reserve_use && wine_nx_native_code_reserve_use( 0 )) (void)reserve_given;'),
    'refusal not counted': ('    if (refused) n = __atomic_add_fetch( &code_refusals, 1, __ATOMIC_RELAXED );',
                            '    (void)code_refusals;'),
    'every refusal a line': ('(refused && n > 16 && (n & (n - 1)))', '0'),
    'reserve state unsaid': ('                  state == 1 ? "held, for buffers up to 16 MB" :\n', ''),
    'line under the lock': ('    pthread_mutex_unlock( &mapping_lock );\n    if (note.tried && (error || note.reserve_given)) '
                            'report_arena( size, &note, error != 0 );\n',
                            '    if (note.tried && (error || note.reserve_given)) report_arena( size, &note, error != 0 );\n'
                            '    pthread_mutex_unlock( &mapping_lock );\n'),
    'no line for the reserve given': ('    if (note.tried && (error || note.reserve_given))', '    if (note.tried && error)'),
    # a 32 MB buffer refused, which FEX halves, counted a shortage
    'every buffer refused a shortage': ('                  size > FEX_ARENA_FIRST_SIZE ? "declined" : "refused",',
                                        '                  size > 2 * FEX_ARENA_FIRST_SIZE ? "declined" : "refused",'),
    'the least buffer no shortage': ('                  size > FEX_ARENA_FIRST_SIZE ? "declined" : "refused",',
                                     '                  size >= FEX_ARENA_FIRST_SIZE ? "declined" : "refused",'),
}
for name, (old, new) in heap_mutants.items():
    assert heap_source.count(old) == 1, name
    result = run(name.replace(' ', '-').replace('\'', ''), heap_source.replace(old, new), jit_source)
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in jit_mutants.items():
    assert jit_source.count(old) == 1, name
    result = run(name.replace(' ', '-').replace('\'', ''), heap_source, jit_source.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# 2. Static wiring.
def wiring(text):
    """None, or what is wrong with runtime.c's wiring."""
    chosen = text.find('            log_line( "[WINDOW] no " RUNTIME_FEX_WINDOW_DLL " on the card; this game runs through Box64" );')
    switch = text.find('        wine_nx_native_code_reserve = runtime_fex && !off;\n')
    if switch < 0 or chosen < 0 or switch < chosen:
        return 'the code reserve is not set from runtime_fex once FEX is chosen'
    if '"%.*sno-fex-code-reserve.txt"' not in text[switch - 600:switch]:
        return 'no-fex-code-reserve.txt not read'
    if '[INIT] code reserve for FEX (no-fex-code-reserve.txt turns it off): %s' not in text[switch:switch + 600]:
        return 'not said in [INIT]'
    if '           !strncmp( line, "[FEXCODE] refused", 17 ) ||\n' not in text:
        return 'a refused code buffer is no refusal for the memory lines'
    return None


assert wiring(runtime) is None, wiring(runtime)
for name, (old, new) in {
    'set before FEX is chosen': ('        wine_nx_native_code_reserve = runtime_fex && !off;\n', '        (void)off;\n'),
    'marker unread': ('"%.*sno-fex-code-reserve.txt"', '"%.*sno-fex-code.txt"'),
    'unsaid': ('[INIT] code reserve for FEX (no-fex-code-reserve.txt turns it off): %s', '[INIT] %s'),
    'refusal unseen': ('           !strncmp( line, "[FEXCODE] refused", 17 ) ||\n', ''),
}.items():
    assert runtime.count(old) == 1, name
    assert wiring(runtime.replace(old, new)) is not None, f'static mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
assert 'tests/check_fex_code_reserve.py' in console, 'not run with the rest (check-runtime-console.sh)'
print(f'FEX code reserve check passed; scratch in {work}')
