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
sets it before the game starts, keeping a value set before it. The counting
code is cut out of the sources and run; mutants of it must fail."""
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


def runtime_memuse(runtime):
    a = runtime.index('        struct mallinfo heap = mallinfo();\n')
    b = runtime.index('        /* read_mb is what the program asked for', a)
    reserve = re.search(r'^static struct\n\{\n    size_t held, largest;\n.*?^\} runtime_reserve;\n',
                        runtime, re.M | re.S).group(0)
    # What a crash report reads back without the heap's lock (wine_nx_native_crash).
    reserve += re.search(r'^static unsigned int runtime_memuse_free_mb, runtime_memuse_largest_mb;\n'
                         r'static int runtime_memuse_seen;\n', runtime, re.M).group(0)
    unit = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct mallinfo { size_t arena, fordblks; };
static struct mallinfo mallinfo(void)
{ return (struct mallinfo){ .arena = 3000ull << 20, .fordblks = 100ull << 20 }; }
char *fake_heap_start = (char *)0x100000000ull, *fake_heap_end = (char *)(0x100000000ull + (3200ull << 20));
__attribute__((weak)) unsigned long long horizon_memory_program_bytes(void) { return 1500ull << 20; }
__attribute__((weak)) unsigned long long wine_nx_vulkan_live_bytes(void) { return 400ull << 20; }
unsigned int wine_nx_sd_cache_mb( void ) { return 64; }
static char line[1024];
#define log_line(...) snprintf( line, sizeof(line), __VA_ARGS__ )
''' + reserve + r'''
static void report(void)
{
''' + runtime[a:b] + r'''
}
int main(void)
{
    /* used: 3200 - (100 + 200) = 2900; known 1500 + 400 + 64 (+ 192 held). */
    report();
    assert( strstr( line, "used_mb=2900 " ) && strstr( line, " rest_mb=936 " ) && strstr( line, "reserve=free" ) );
    assert( runtime_memuse_seen && runtime_memuse_free_mb == 300 && runtime_memuse_largest_mb == 0 );
    runtime_reserve.held = 192ull << 20;
    runtime_reserve.largest = 300ull << 20;
    runtime_reserve.given = 2;
    runtime_reserve.taken = 3;
    report();
    assert( strstr( line, " rest_mb=744 " ) && strstr( line, "largest_free_mb=300 " ) &&
            strstr( line, "reserve=held reserve_given=2 reserve_taken=3 " ) );
    assert( runtime_memuse_largest_mb == 300 );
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
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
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
}.items():
    assert vulkan.count(old) == 1, name
    try:
        vulkan_sites(vulkan.replace(old, new))
    except AssertionError:
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')

memuse_mutants = {
    'reserve in the rest': ('cache + runtime_reserve.held;', 'cache;'),
    'largest not reported': ('runtime_reserve.largest >> 20,', '(size_t)0,'),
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
temporary.cleanup()
