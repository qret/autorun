#!/usr/bin/env python3
"""[MEMUSE] and the heap's reserve (horizon-wine/source/runtime.c, native_heap.c;
dlls/win32u/vulkan.c). The line splits the heap into the program's pages,
its Vulkan memory, the card cache and the rest: Vulkan memory whose pages are
counted already (Wine's pages imported as host memory, a program's pointer,
a handle on memory allocated here) is left out of vulkan_mb, and the 192 MB
reserve, a block of the heap, out of the rest. The reserve is taken again by
the log flusher every ten seconds, verbose log or not, not by the
non-verbose report alone. mesa-switch reads NOUVEAU_HORIZON_BO_CACHE_MB in MB
when it makes a device (nouveau_horizon_device_bo_cache_init), so the runtime
sets it before the game starts, keeping a value set before it. The rest is
taken apart after the fields the log parsers read: FEX's and
Box64's code memory, the native stacks of the threads the profiler lists
(thread_profile.c) and what is left, then where the reserve last went, then
newlib's own room (free in it, and how far it may still grow). The
counting code is cut out of the sources and run; mutants of it must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
temporary = tempfile.TemporaryDirectory(prefix='memuse-')
work = Path(temporary.name)


def function(source, head):
    start = source.index(head)
    i = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += {'{': 1, '}': -1}.get(source[i], 0)
        i += 1
    return source[start:i] + '\n'


def vulkan_counts(vulkan):
    a = vulkan.index('static LONG nx_memory_allocs,')
    b = vulkan.index('static void nx_memory_note_alloc(', a)
    unit = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef int LONG, BOOL;
typedef long long LONGLONG;
typedef uint64_t VkDeviceSize;
#define nx_vk_trace(...) do { if (0) printf( __VA_ARGS__ ); } while (0)
''' + vulkan[a:b] + function(vulkan, 'static void nx_memory_note_alloc(') + \
        function(vulkan, 'static void nx_memory_note_free(') + \
        function(vulkan, 'unsigned long long wine_nx_vulkan_live_bytes(void)') + r'''
int main(void)
{
    nx_memory_note_alloc( 100 << 20, 0, 0 );
    nx_memory_note_alloc( 50 << 20, 1, 1 );
    nx_memory_note_alloc( 8 << 20, 0, 1 );
    assert( wine_nx_vulkan_live_bytes() == 100 << 20 && nx_memory_imports == 1 );
    nx_memory_note_free( 50 << 20, 1 );
    assert( wine_nx_vulkan_live_bytes() == 100 << 20 );
    nx_memory_note_free( 100 << 20, 0 );
    nx_memory_note_free( 8 << 20, 1 );
    assert( !wine_nx_vulkan_live_bytes() && nx_memory_frees == 3 );
    /* What lives by size, vkd3d-proton's blocks of 16 and 32 MB and
     * scratch of 1 MB apart from the rest; nothing left once all is freed. */
    for (unsigned int c = 0; c < NX_MEMORY_CLASSES; c++)
        assert( !nx_memory_class_count[c] && !nx_memory_class_bytes[c] );
    nx_memory_note_alloc( 1 << 20, 0, 0 );
    nx_memory_note_alloc( 16 << 20, 0, 0 );
    nx_memory_note_alloc( 16 << 20, 0, 0 );
    nx_memory_note_alloc( 32 << 20, 0, 0 );
    nx_memory_note_alloc( (16 << 20) + 65536, 0, 0 );
    nx_memory_note_alloc( 5373952, 0, 0 );
    nx_memory_note_alloc( 65536, 0, 0 );
    nx_memory_note_alloc( 64 << 20, 0, 0 );
    assert( nx_memory_class_count[0] == 1 && nx_memory_class_bytes[0] == 65536 );
    assert( nx_memory_class_count[1] == 1 && nx_memory_class_count[2] == 1 && nx_memory_class_bytes[2] == 5373952 );
    assert( nx_memory_class_count[3] == 2 && nx_memory_class_bytes[3] == 32 << 20 );
    assert( nx_memory_class_count[4] == 1 && nx_memory_class_count[5] == 1 && nx_memory_class_count[6] == 1 );
    nx_memory_note_free( 16 << 20, 0 );
    assert( nx_memory_class_count[3] == 1 && nx_memory_class_bytes[3] == 16 << 20 );
    nx_memory_trace_classes( " as it failed" );
    return 0;
}
'''
    return unit


def vulkan_sites(vulkan):
    alloc = function(vulkan, 'static VkResult win32u_vkAllocateMemory(')
    free = function(vulkan, 'static void win32u_vkFreeMemory(')
    assert '    memory->nx_elsewhere = mapping || pointer_info || import_win32;\n' in alloc
    assert 'nx_memory_note_alloc( memory->size, mapping != NULL, memory->nx_elsewhere );' in alloc
    assert 'nx_memory_note_free( memory->size, memory->nx_elsewhere );' in free
    failed = alloc[alloc.index('failed:\n'):]
    assert failed.index('nx_memory_trace_classes( " as it failed" );') < failed.index('    if (host_device_memory)')


def runtime_memuse(runtime):
    memory = function(runtime, 'static void runtime_report_memory( struct mallinfo *heap_out, unsigned long long *free_out )\n{')
    reserve = re.search(r'^static struct\n\{\n    size_t held, largest;\n.*?^\} runtime_reserve;\n',
                        runtime, re.M | re.S).group(0)
    # What a crash report reads back without the heap's lock (wine_nx_native_crash).
    reserve += re.search(r'^static unsigned int runtime_memuse_free_mb, runtime_memuse_largest_mb;\n'
                         r'static int runtime_memuse_seen;\n', runtime, re.M).group(0)
    unit = r'''
#define WINE_NX_FEX
#define WINE_NX_BOX64_DYNAREC
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct mallinfo { size_t arena, fordblks; };
static struct mallinfo mallinfo(void)
{ return (struct mallinfo){ .arena = 3000ull << 20, .fordblks = 100ull << 20 }; }
char *fake_heap_start = (char *)0x100000000ull, *fake_heap_end = (char *)(0x100000000ull + (3200ull << 20));
__attribute__((weak)) unsigned long long horizon_memory_program_bytes(void) { return 1500ull << 20; }
__attribute__((weak)) unsigned long long wine_nx_vulkan_live_bytes(void) { return 400ull << 20; }
unsigned int wine_nx_sd_cache_mb( void ) { return 64; }
/* The rest taken apart: FEX's arenas 112 MB (40 handed out), Box64's 16, stacks. */
static unsigned long long stack_total = 50ull << 20;
size_t wine_nx_fex_code_bytes( size_t *mapped, unsigned int *arenas_held )
{ *mapped = 40ull << 20; *arenas_held = 3; return 112ull << 20; }
size_t wine_nx_thread_stack_bytes( unsigned int *threads ) { *threads = 50; return stack_total; }
void wine_nx_native_ballast_info( size_t *last_request, unsigned int *kept ) { *last_request = 4608ull << 10; *kept = 2; }
void wine_nx_native_spill_stats( unsigned int *slabs, unsigned long long *allocations ) { *slabs = 12; *allocations = 4779; }
/* newlib's own room: 300 KB free in it, 3 MB before the aligned storage. */
void wine_nx_native_small_room( size_t *small_free, size_t *gap ) { *small_free = 300ull << 10; *gap = 3ull << 20; }
/* The page pool's free pages, and the heap's refusals. */
__attribute__((weak)) unsigned long long horizon_memory_pool_free_bytes(void) { return 555ull << 20; }
static unsigned int refusals = 16;
unsigned int wine_nx_native_heap_refusals( size_t *last ) { *last = 9ull << 20; return refusals; }
/* Aligned blocks tried in newlib's free room, and taken there. */
void wine_nx_native_aligned_small_stats( unsigned int *tried, unsigned int *taken ) { *tried = 5; *taken = 3; }
uint64_t wine_nx_box64_arena_bytes = 16ull << 20;
/* FEX's code reserve (native_heap.c), 16 MB of the 192, out of the rest
 * while held, and FEX's code memory refused (fex_jit.c). */
static int code_state;
int wine_nx_native_code_reserve_state( size_t *held, unsigned int *given )
{ *held = code_state == 1 ? 16ull << 20 : 0; *given = 4; return code_state; }
unsigned int wine_nx_fex_code_refusals( void ) { return 3; }
/* [FILEPAGE], written after [MEMUSE], is check_file_pages.py's. */
static int horizon_file_pages_report( char *text, size_t size ) { (void)text; (void)size; return 0; }
/* [KMAP], the kernel's map, needs the kernel: none here. */
static int runtime_kernel_map( char *line, size_t size ) { (void)line; (void)size; return 0; }
static int horizon_cmem_report( char *text, size_t size ) { (void)text; (void)size; return 0; }
static void runtime_cmem_memory_keep( void ) {}
static char line[1024];
#define log_line(...) snprintf( line, sizeof(line), __VA_ARGS__ )
''' + reserve + memory + r'''
static void report(void)
{
    runtime_report_memory( NULL, NULL );
}
int main(void)
{
    /* used: 3200 - (100 + 200) = 2900; known 1500 + 400 + 64 (+ 192 held). */
    report();
    assert( strstr( line, "used_mb=2900 " ) && strstr( line, " rest_mb=936 " ) && strstr( line, "reserve=free" ) );
    assert( runtime_memuse_seen && runtime_memuse_free_mb == 300 && runtime_memuse_largest_mb == 0 );
    /* What the log parsers read stays first, the rest's parts after. */
    assert( strstr( line, "[MEMUSE] used_mb=2900 program_mb=1500 vulkan_mb=400 sdcache_mb=64 rest_mb=936 free_mb=300 "
                          "largest_free_mb=0 reserve=free reserve_given=0 reserve_taken=0 fex_code_mb=" ) == line );
    assert( strstr( line, " reserve_taken=0 fex_code_mb=112 fex_mapped_mb=40 fex_arenas=3 box64_code_mb=16 "
                          "stacks_mb=50 stack_threads=50 other_mb=758 reserve_last_kb=4608 reserve_kept=2 spill_slabs=12 spill_allocs=4779 "
                          "small_free_kb=300 small_gap_kb=3072 pool_free_mb=555 heap_refusals=16 "
                          "code_reserve=off code_reserve_given=4 fex_code_refusals=3 aligned_in_small=3/5 (" ) );
    assert( strstr( line, "reserve: 192 MB given back when an allocation fails" ) );
    runtime_reserve.held = 192ull << 20;
    runtime_reserve.largest = 300ull << 20;
    runtime_reserve.given = 2;
    runtime_reserve.taken = 3;
    report();
    assert( strstr( line, " rest_mb=744 " ) && strstr( line, "largest_free_mb=300 " ) &&
            strstr( line, "reserve=held reserve_given=2 reserve_taken=3 " ) && strstr( line, " other_mb=566 " ) );
    assert( runtime_memuse_largest_mb == 300 );
    /* Parts counted beyond the rest leave nothing, not a wrapped number. */
    stack_total = 900ull << 20;
    report();
    assert( strstr( line, " stacks_mb=900 " ) && strstr( line, " other_mb=0 " ) );
    refusals = 17;
    report();
    assert( strstr( line, " heap_refusals=17 code_reserve=off " ) );
    /* FEX's code reserve held is out of the rest, as the reserve is. */
    stack_total = 50ull << 20;
    report();
    assert( strstr( line, " rest_mb=744 " ) && strstr( line, " other_mb=566 " ) );
    code_state = 1;
    report();
    assert( strstr( line, " rest_mb=728 " ) && strstr( line, " other_mb=550 " ) &&
            strstr( line, " code_reserve=held code_reserve_given=4 " ) );
    code_state = 2;
    report();
    assert( strstr( line, " rest_mb=744 " ) && strstr( line, " code_reserve=free " ) );
    assert( strstr( line, " fex_code_refusals=3 aligned_in_small=3/5 (" ) );
    puts( line );
    return 0;
}
'''
    return unit


def runtime_sites(runtime):
    flusher = function(runtime, 'static void *log_flusher( void *arg )')
    report = function(runtime, 'static void runtime_report_interpreter(void)\n{')
    tick = flusher.index('runtime_reserve.held = wine_nx_native_ballast_tick( &runtime_reserve.given,')
    assert flusher.index('if (++ticks % 25 == 0)') < flusher.index('if (ticks % 50 == 0)') < tick < \
        flusher.index('            runtime_report_interpreter();')
    assert 'wine_nx_native_ballast_tick' not in report
    cache = runtime.index('    setenv( "NOUVEAU_HORIZON_BO_CACHE_MB", "32", 0 );\n')
    assert cache < runtime.index('    open_game_log( target );\n') < runtime.index(
        '    status = runtime_target_machine( target, &target_machine );\n')


def compiles_and_runs(name, unit):
    c, binary = work / (name + '.c'), work / name
    c.write_text(unit)
    if subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable',
                       '-Wno-pointer-bool-conversion',
                       '-fsanitize=address,undefined', str(c), '-o', str(binary)]).returncode:
        return False
    return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60).returncode == 0


vulkan = (root / 'dlls/win32u/vulkan.c').read_text()
def thread_stacks(profile):
    """stacks_mb: the native stacks libnx allocated for the threads the
    profiler lists (thread_profile.c), noted as each registers."""
    register = function(profile, 'void wine_nx_thread_register( char kind, unsigned int tid, void *teb )')
    assert 'registry[slot].stack = nx_thread_own_stack();' in register
    return r'''
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
typedef unsigned int Handle;
typedef struct { Handle handle; int owns_stack_mem; void *stack_mem; size_t stack_sz; } Thread;
static Thread current;
static Thread *threadGetSelf(void) { return &current; }
#define NX_PROF_MAX_THREADS 4
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct { Handle handle; size_t stack; } registry[NX_PROF_MAX_THREADS];
''' + function(profile, 'static size_t nx_thread_own_stack( void )') + \
        function(profile, 'size_t wine_nx_thread_stack_bytes( unsigned int *threads )') + r'''
int main(void)
{
    unsigned int threads;
    current = (Thread){ .owns_stack_mem = 1, .stack_sz = 1 << 20 };
    registry[0] = (typeof(registry[0])){ 7, nx_thread_own_stack() };
    /* A stack its creator gave was not taken by libnx: not counted. */
    current = (Thread){ .owns_stack_mem = 0, .stack_sz = 4 << 20 };
    registry[2] = (typeof(registry[0])){ 9, nx_thread_own_stack() };
    /* A slot let go keeps its old size; it is not a thread. */
    registry[3] = (typeof(registry[0])){ 0, 1 << 20 };
    assert( wine_nx_thread_stack_bytes( &threads ) == 1 << 20 && threads == 2 );
    return 0;
}
'''


profile = (root / 'horizon-wine/source/thread_profile.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
assert compiles_and_runs('stacks', thread_stacks(profile)), 'thread stacks'
for name, (old, new) in {
    'stack its creator gave counted': ('self && self->owns_stack_mem ? self->stack_sz : 0;', 'self ? self->stack_sz : 0;'),
    'empty slots counted': ('        if (!registry[i].handle) continue;\n        bytes += registry[i].stack;',
                            '        bytes += registry[i].stack;'),
}.items():
    assert profile.count(old) == 1, name
    assert not compiles_and_runs('stacks-mutant', thread_stacks(profile.replace(old, new))), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
try:
    thread_stacks(profile.replace('        registry[slot].stack = nx_thread_own_stack();\n', ''))
except AssertionError:
    print('mutant fails as it should: stack not noted as a thread registers')
else:
    raise AssertionError('mutant survived: stack not noted as a thread registers')
assert compiles_and_runs('vulkan', vulkan_counts(vulkan)), 'Vulkan counts'
vulkan_sites(vulkan)
assert compiles_and_runs('memuse', runtime_memuse(runtime)), '[MEMUSE] line'
runtime_sites(runtime)
print('[MEMUSE]: Vulkan memory counted once, the reserve out of the rest, taken verbose or not; '
      'GPU buffer cache set before the game')

vulkan_mutants = {
    'counted elsewhere still in vulkan_mb': (
        '                    __atomic_load_n( &nx_memory_free_bytes, __ATOMIC_RELAXED ) -\n'
        '                    __atomic_load_n( &nx_memory_elsewhere_bytes, __ATOMIC_RELAXED );',
        '                    __atomic_load_n( &nx_memory_free_bytes, __ATOMIC_RELAXED );'),
    'a free not counted by size': ('    nx_memory_note_class( size, -1 );', '    nx_memory_note_class( size, 0 );'),
    '16 MB not apart': ('    if (size == 16 * mb) return 3;\n', ''),
    'scratch not apart': ('    if (size == mb) return 1;\n', ''),
    'freed import left counted elsewhere': (
        '    if (elsewhere) __atomic_sub_fetch( &nx_memory_elsewhere_bytes', '    if (elsewhere && 0) __atomic_sub_fetch( &nx_memory_elsewhere_bytes'),
}
for name, (old, new) in vulkan_mutants.items():
    assert vulkan.count(old) == 1, name
    assert not compiles_and_runs('vulkan-mutant', vulkan_counts(vulkan.replace(old, new))), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'host imports not marked': ('memory->nx_elsewhere = mapping || pointer_info || import_win32;',
                                'memory->nx_elsewhere = mapping != NULL;'),
    'free not told': ('nx_memory_note_free( memory->size, memory->nx_elsewhere );',
                      'nx_memory_note_free( memory->size, FALSE );'),
    'sizes not logged as it failed': ('        nx_memory_trace_classes( " as it failed" );\n', ''),
}.items():
    assert vulkan.count(old) == 1, name
    try:
        vulkan_sites(vulkan.replace(old, new))
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')

memuse_mutants = {
    'reserve in the rest': ('cache + runtime_reserve.held + code_held;', 'cache + code_held;'),
    'FEX code reserve in the rest': ('cache + runtime_reserve.held + code_held;', 'cache + runtime_reserve.held;'),
    'FEX code reserve held said free': ('code_reserve == 1 ? "held" : code_reserve ? "free" : "off"',
                                        'code_reserve ? "free" : "off"'),
    'FEX code refusals not read': ('        fex_code_refusals = wine_nx_fex_code_refusals();\n', ''),
    'stacks left in other': ('fex_code + box64_code + stacks;', 'fex_code + box64_code;'),
    'Box64 code left in other': ('fex_code + box64_code + stacks;', 'fex_code + stacks;'),
    'other wraps below zero': ('rest > counted ? (rest - counted) >> 20 : 0,', '(rest - counted) >> 20,'),
    'FEX handed out for held': ('fex_code >> 20, (unsigned long long)fex_mapped >> 20,',
                                '(unsigned long long)fex_mapped >> 20, fex_code >> 20,'),
    'largest not reported': ('runtime_reserve.largest >> 20,', '(size_t)0,'),
    'newlib free and gap swapped': ('(unsigned long long)small_free >> 10, (unsigned long long)small_gap >> 10, pool_free',
                                    '(unsigned long long)small_gap >> 10, (unsigned long long)small_free >> 10, pool_free'),
    # the pool's free pages and the heap's refusals beside free_mb=
    'pool free not asked': ('        pool_free = horizon_memory_pool_free_bytes ? horizon_memory_pool_free_bytes() : 0;\n',
                            '        pool_free = 0;\n'),
    'refusals not read again': ('        heap_refusals = wine_nx_native_heap_refusals( &refused_last );\n',
                                '        static unsigned int once;\n'
                                '        heap_refusals = once ? once : (once = wine_nx_native_heap_refusals( &refused_last ));\n'),
    'newlib room not asked': ('        wine_nx_native_small_room( &small_free, &small_gap );\n', ''),
    'aligned blocks in newlib not asked': ('        wine_nx_native_aligned_small_stats( &aligned_small_tried, &aligned_small_taken );\n',
                                           '        aligned_small_tried = aligned_small_taken = 0;\n'),
    'aligned blocks in newlib swapped': ('fex_code_refusals, aligned_small_taken, aligned_small_tried );',
                                         'fex_code_refusals, aligned_small_tried, aligned_small_taken );'),
}
for name, (old, new) in memuse_mutants.items():
    assert runtime.count(old) == 1, name
    assert not compiles_and_runs('memuse-mutant', runtime_memuse(runtime.replace(old, new))), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
site_mutants = {
    'reserve not taken by the flusher': (
        '                runtime_reserve.held = wine_nx_native_ballast_tick(',
        '                runtime_reserve.held = 0 * (size_t)wine_nx_native_ballast_tick('),
    'reserve taken by the non-verbose report': (
        '    if (!wine_nx_runtime_verbose)\n    {\n',
        '    if (!wine_nx_runtime_verbose)\n    {\n        (void)wine_nx_native_ballast_tick;\n'),
    'GPU buffer cache over the user\'s value': ('"NOUVEAU_HORIZON_BO_CACHE_MB", "32", 0 );', '"NOUVEAU_HORIZON_BO_CACHE_MB", "32", 1 );'),
    'GPU buffer cache misnamed': ('setenv( "NOUVEAU_HORIZON_BO_CACHE_MB"', 'setenv( "NOUVEAU_BO_CACHE_MB"'),
}
for name, (old, new) in site_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_sites(runtime.replace(old, new))
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')


def refused_backing(horizon):
    """A refused backing's [HMAP] line says the heap's largest
    piece then, the refusal still told by errno=12 (runtime_memory_report_due),
    and errno is the refusal's, not the look's."""
    start = horizon.index('    if (!(backing = create_backing_locked( size, prot, fd, offset, flags )))\n')
    block = horizon[start:horizon.index('        return -1;\n', start)]
    assert 'int error = errno;' in block and block.rstrip().endswith('errno = error;')
    assert '"[HMAP] create_backing failed addr=%p size=0x%lx prot=0x%x errno=%d heap_largest_kb=%zu"' in block
    assert 'wine_nx_native_heap_largest ? wine_nx_native_heap_largest() >> 10 : (size_t)0' in block


horizon_c = (root / 'dlls/ntdll/unix/horizon.c').read_text()
refused_backing(horizon_c)
for name, (old, new) in {
    'errno of the look': ('        errno = error;\n        return -1;', '        return -1;'),
    'no largest piece': ('errno=%d heap_largest_kb=%zu"', 'errno=%d"'),
}.items():
    assert horizon_c.count(old) == 1, name
    try:
        refused_backing(horizon_c.replace(old, new))
    except AssertionError:
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')
print("[HMAP] a refused backing says the heap's largest piece, errno kept")
temporary.cleanup()
