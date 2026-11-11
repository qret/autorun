#!/usr/bin/env python3
"""Exercise Wine's actual bounded mmap probe with native mappings.

Wine's free-range tree can contain libnx stacks/JIT mappings it does not know
about. Wine must exhaustively search its bounded guest address space for a
usable aligned gap and stop immediately on errors other than EEXIST.

The kernel's heap and alias regions above 4 GB, which virtual_init keeps out
of the free ranges, are stepped over in one move (horizon_free_area_skip), not
probed 64 KB at a time; then a few mutants of that must fail.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/virtual.c').read_text()


def block(text, marker):
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


fixture = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __SWITCH__ 1
typedef int BOOL;
typedef uintptr_t UINT_PTR;
typedef uintptr_t ULONG_PTR;
#define TRUE 1
#define FALSE 0
#define MAP_FAILED ((void *)-1)
#define STATUS_NO_MEMORY 1
#define TRACE(...) ((void)0)
#define WARN(...) ((void)0)
#define ERR(...) ((void)0)
#define min(a,b) ((size_t)(a)<(size_t)(b)?(a):(b))
struct range_entry { void *base; void *end; };
static struct range_entry horizon_free_range_exclusions[2];
static unsigned int horizon_free_range_exclusion_count;
static const uintptr_t granularity_mask = 0xffff;
static uintptr_t gap_start, gap_end;
static int probes, fail_errno;
static int refused_in_region(uintptr_t addr, size_t size)
{
    unsigned int i;
    for (i = 0; i < horizon_free_range_exclusion_count; i++)
        if (addr < (uintptr_t)horizon_free_range_exclusions[i].end &&
            addr + size > (uintptr_t)horizon_free_range_exclusions[i].base)
            return 1;
    return 0;
}
static void *anon_mmap_tryfixed(void *ptr, size_t size, int prot, int flags)
{
    uintptr_t addr = (uintptr_t)ptr;
    (void)prot; (void)flags;
    probes++;
    /* MapProcessCodeMemory refuses the kernel's regions; Wine sees EEXIST. */
    if (!fail_errno && !refused_in_region(addr, size) && addr >= gap_start && addr <= gap_end &&
        size <= gap_end - addr)
        return ptr;
    errno = fail_errno ? fail_errno : EEXIST;
    return MAP_FAILED;
}
'''
tail = r'''
static int traced;
void wine_nx_runtime_trace(const char *msg)
{
    (void)msg;
    traced++;
}
/* Simulate one Wine-free range containing mappings owned by libnx. The real
 * probe below discovers the occupied addresses through mmap's EEXIST result. */
static void *search(void *base, void *end, size_t size, BOOL top_down)
{
    ptrdiff_t step = granularity_mask + 1;
    void *start = (void *)(((uintptr_t)base + granularity_mask) & ~granularity_mask);
    if (top_down)
    {
        step = -step;
        start = (void *)(((uintptr_t)end - size) & ~granularity_mask);
    }
    return try_map_free_area(base, end, step, start, size, 0);
}
int main(void)
{
    const size_t request = 60032u * 1024; /* race-load reservation from the log */
    const uintptr_t alias = 0x1000000000ull, alias_end = 0x2000000000ull; /* 64 GB at 64 GB */
    void *out;
    int i;
    /* Only a bounded 64 MiB gap accepts the request. */
    gap_start = 0x05000000;
    gap_end = gap_start + 0x04000000;
    out = search((void *)0x10000, (void *)0x40000000, request, FALSE);
    assert((uintptr_t)out == gap_start && probes > 1);
    probes = 0;
    out = search((void *)0x10000, (void *)0x40000000, request, TRUE);
    assert((uintptr_t)out >= gap_start && (uintptr_t)out + request <= gap_end);
    assert(probes > 1);
    /* The search must obey the caller's bounds and must not fabricate memory
     * when the remaining gap is too small or mmap fails for another reason. */
    probes = 0;
    assert(!search((void *)0x10000, (void *)gap_start, request, FALSE));
    gap_end = gap_start + request - 0x1000;
    assert(!search((void *)0x10000, (void *)0x10000000, request, FALSE));
    fail_errno = ENOMEM;
    probes = 0;
    assert(!search((void *)0x10000, (void *)0x10000000, request, FALSE));
    assert(probes == 1);
    /* Fast path: a directly available range needs one probe. */
    fail_errno = 0;
    gap_end = gap_start + request;
    probes = 0;
    assert(search((void *)gap_start, (void *)gap_end, request, FALSE) == (void *)gap_start);
    assert(probes == 1);
    puts("Horizon VA search: exhaustive aligned gap search, bounds and ENOMEM termination passed");

    /* The alias region: everything else free. A top-down search that starts
     * in it lands just below it with one probe, an unaligned size aligned
     * down; a bottom-up one just above it. */
    horizon_free_range_exclusions[0].base = (void *)alias;
    horizon_free_range_exclusions[0].end = (void *)alias_end;
    horizon_free_range_exclusion_count = 1;
    gap_start = 0x100000000ull;
    gap_end = 0x8000000000ull;
    probes = 0;
    out = search((void *)gap_start, (void *)alias_end, request + 0x1000, TRUE);
    assert((uintptr_t)out == ((alias - request - 0x1000) & ~granularity_mask) && probes == 1);
    assert(!((uintptr_t)out & granularity_mask));
    probes = 0;
    out = search((void *)(alias + 0x10000), (void *)gap_end, request, FALSE);
    assert((uintptr_t)out == alias_end && probes == 1);
    /* Below the caller's base or with no step there is nowhere to go: none
     * probed. */
    probes = 0;
    assert(!search((void *)(alias + 0x10000), (void *)alias_end, request, TRUE) && !probes);
    probes = 0;
    assert(!try_map_free_area((void *)gap_start, (void *)alias_end, 0, (void *)(alias + 0x10000), request, 0));
    assert(!probes);
    /* A probe that only reaches 64 KB into the region is moved too. */
    probes = 0;
    out = search((void *)gap_start, (void *)(alias + 0x11000), 0x20000, TRUE);
    assert((uintptr_t)out == alias - 0x20000 && probes == 1);
    /* Two regions back to back, the heap's under the alias one: both stepped
     * over. */
    horizon_free_range_exclusions[1].base = (void *)(alias - 0x40000000);
    horizon_free_range_exclusions[1].end = (void *)alias;
    horizon_free_range_exclusion_count = 2;
    probes = 0;
    out = search((void *)gap_start, (void *)alias_end, request, TRUE);
    assert((uintptr_t)out == ((alias - 0x40000000 - request) & ~granularity_mask) && probes == 1);
    /* Clear of them, nothing changes. */
    probes = 0;
    assert(search((void *)alias_end, (void *)(alias_end + request), request, TRUE) == (void *)alias_end);
    assert(probes == 1);
    /* The log has the first eight steps over a region. */
    for (i = 0; i < 20; i++) search((void *)gap_start, (void *)alias_end, request, TRUE);
    assert(traced == 8);
    puts("Horizon VA search: the kernel's regions stepped over in one move, aligned, either way, logged 8 times");
}
'''


def run(name, text):
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / 'va_search.c'
        exe = Path(tmp) / 'va_search'
        c.write_text(fixture + block(text, 'static void *horizon_free_area_skip(') + '\n' +
                     block(text, 'static void* try_map_free_area(') + '\n' + tail)
        subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                        '-fsanitize=address,undefined', '-fno-omit-frame-pointer', str(c), '-o', str(exe)],
                       check=True)
        env = os.environ.copy()
        env['ASAN_OPTIONS'] = 'halt_on_error=1'
        env['UBSAN_OPTIONS'] = 'halt_on_error=1'
        try:
            return subprocess.run([str(exe)], capture_output=True, text=True, env=env, timeout=60)
        except subprocess.TimeoutExpired as stuck:
            return subprocess.CompletedProcess(stuck.cmd, -1, stuck.stdout or '', 'still searching after 60 s')


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

skip = block(source, 'static void *horizon_free_area_skip(')
search = block(source, 'static void* try_map_free_area(')
mutants = {
    'no step over the region': (search, '''#ifdef __SWITCH__
        void *next = horizon_free_area_skip( start, size, step );

        if (next != start)
        {
            start = next;
            continue;
        }
#endif
''', ''),
    'top-down not aligned': (skip, '(((UINT_PTR)region - size) & ~((UINT_PTR)-step - 1))', '((UINT_PTR)region - size)'),
    'top-down into the region': (skip, '(UINT_PTR)region - size', '(UINT_PTR)region - size + 0x10000'),
    'bottom-up not past the end': (skip, '(UINT_PTR)region_end + step - 1', '(UINT_PTR)region - 1'),
    'a touching probe left alone': (skip, '(char *)start + size <= region', '(char *)start + size <= region + 0x10000'),
    'the log not limited': (skip, '<= 8', '<= 80'),
}
for name, (part, old, new) in mutants.items():
    assert part.count(old) == 1, name
    result = run(name, source.replace(part, part.replace(old, new)))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print('Horizon VA search check passed')
