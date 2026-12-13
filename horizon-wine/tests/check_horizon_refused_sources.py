#!/usr/bin/env python3
"""Run the backing code with a kernel that refuses some heap pages as an alias source,
and with a heap too fragmented for a block of the size asked for.

Megabonk asked for 3.75 MB (0x3c0000) as a Vulkan surface took the screen; the
block malloc gave began with 256 KB the GPU still held (MemAttr_IsDeviceMapped),
svcMapProcessCodeMemory refused it (InvalidCurrentMemory), and every later try,
at any address, got the same block back. The map has to take other pages, keep
the refused ones until the kernel would take them, and say ENOMEM, not EEXIST,
when it runs out of tries. A heap with no free block as large as a mapping
gives it in smaller pieces, down to a page (Carafe 0137). Run against any
revision of horizon.c:
    check_horizon_refused_sources.py [path/to/horizon.c]
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'dlls/ntdll/unix/horizon.c'
s = source.read_text()


def function(name):
    start = s.index(name)
    while ';' in s[start:s.index('{', start)]:  # a declaration
        start = s.index(name, start + 1)
    i = s.index('{', start) + 1
    depth = 1
    while depth:
        depth += (s[i] == '{') - (s[i] == '}')
        i += 1
    return s[start:i] + '\n'


has_quarantine = 'refused_sources[' in s
fixture = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wine/rbtree.h"
/* A fragmented heap: no free block larger than alloc_limit. */
static size_t alloc_limit = (size_t)-1;
static void *limited_aligned_alloc(size_t alignment, size_t size)
{
    if (size > alloc_limit) { errno = ENOMEM; return NULL; }
    return aligned_alloc(alignment, size);
}
#define aligned_alloc limited_aligned_alloc
#include "horizon_pool.h"
#include "horizon_mman.h"
typedef int BOOL;
typedef void VirtmemReservation;
#define TRUE 1
#define FALSE 0
#define WARN(...) ((void)0)
#define horizon_trace(...) ((void)0)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
char *fake_heap_start;
static int virtmem_locked;
static void virtmemLock(void) { assert(!virtmem_locked); virtmem_locked = 1; }
static void virtmemUnlock(void) { assert(virtmem_locked); virtmem_locked = 0; }
static int check_code_memory_syscalls(void) { return 0; }
static int get_effective_horizon_prot(int p) { return p; }
static VirtmemReservation *reserve_fixed_range_locked(void *addr, size_t size)
{ (void)size; return addr; }
static void remove_reservation_locked(VirtmemReservation *r) { (void)r; }
static void remove_reservation(VirtmemReservation *r) { (void)r; }
static int read_fd_at(int fd, void *ptr, size_t size, off_t off)
{ return pread(fd, ptr, size, off) < 0 ? -1 : 0; }
static void write_fd_at(int fd, const void *ptr, size_t size, off_t off)
{ (void)fd; (void)ptr; (void)size; (void)off; }
static int unmap_code_memory_range(void *addr, void *source, size_t size)
{ (void)addr; (void)source; (void)size; return 0; }
static int unmap_range_locked(void *addr, size_t size);
/* File pages are check_file_pages.py's: off here, nothing ever given up. */
#include "horizon_swap_index.h"
static struct horizon_swap_index file_pages_index;
static unsigned long long horizon_file_pages_freed_bytes;
static unsigned long long horizon_memory_refusals;  /* horizon.c, beside create_backing_locked */
static unsigned long long code_maps, code_maps_small, code_unmaps;
struct horizon_backing;
static BOOL file_pages_active(void) { return FALSE; }
static void file_pages_free_kept(struct horizon_backing *b) { (void)b; abort(); }
static void file_pages_pressure_locked(size_t size) { (void)size; abort(); }
static size_t file_pages_reclaim_locked(size_t size, BOOL try_store) { (void)size; (void)try_store; abort(); }
static BOOL file_pages_empty_lately(unsigned long long now) { (void)now; return FALSE; }
/* So is compressed memory (check_cmem.py): off here. */
#define CMEM_SYNC_TRIES 4
static BOOL cmem_active(void) { return FALSE; }
static void cmem_pressure_locked(size_t size) { (void)size; abort(); }
static size_t cmem_reclaim_locked(size_t size, BOOL may_probe) { (void)size; (void)may_probe; abort(); }
static void *cmem_reserve_take_locked(size_t size) { (void)size; abort(); }
static unsigned long long armGetSystemTick(void) { return 0; }
extern void wine_nx_native_ballast_keep(int keep) __attribute__((weak));

/* The kernel: pages lent to the GPU are not plain heap. */
static uintptr_t device_lo, device_hi;
static int refuse_first, refuse_all, refuse_destination, map_calls, fail_map_at = -1;
static void *last_source;
static int overlaps_device(const void *addr, size_t size)
{
    return (uintptr_t)addr < device_hi && (uintptr_t)addr + size > device_lo;
}
static __attribute__((unused)) BOOL backing_source_usable(const void *addr, size_t size)
{
    return !overlaps_device(addr, size);
}
static int map_code_memory_range(void *addr, void *source, size_t size, int prot, int map_errno)
{
    (void)addr; (void)prot; (void)map_errno;
    if (map_calls++ == fail_map_at)
    {
        errno = EACCES;
        return -1;
    }
    if (refuse_first)
    {
        /* The first 256 KB of the block malloc gave, as in the log: the
         * GPU's block ran from 3.5 MB below it into it. */
        refuse_first = 0;
        device_lo = (uintptr_t)source;
        device_hi = (uintptr_t)source + 0x40000;
    }
    if (refuse_all)
    {
        if (!device_lo || (uintptr_t)source < device_lo) device_lo = (uintptr_t)source;
        if ((uintptr_t)source + size > device_hi) device_hi = (uintptr_t)source + size;
    }
    if (refuse_destination || overlaps_device(source, size))
    {
        errno = EEXIST;  /* KernelError_InvalidMemoryState */
        return -1;
    }
    last_source = source;
    return 0;
}
'''
for name in ['horizon_backing', 'horizon_mapping']:
    fixture += re.search(r'^struct ' + name + r'\n\{.*?^\};', s, re.M | re.S).group(0) + '\n'
a = s.index('static struct horizon_backing backing_slots[')
b = s.index('void horizon_memory_pool_stats(', a)
fixture += s[a:b]
fixture += re.search(r'^struct horizon_file_source\n\{.*?^\};', s, re.M | re.S).group(0) + '\n'
for name in ['static void file_source_release(', 'static void free_mapping(']:
    fixture += function(name)
fixture += function('static int compare_mapping(')
fixture += re.search(r'^static struct rb_tree mappings = .*?;', s, re.M).group(0) + '\n'
names = ['static void list_add_mapping(', 'static void list_remove_mapping(',
         'static struct horizon_mapping *find_overlap_mapping(', 'static void free_backing(',
         'static void release_backing(', 'static void destroy_backing(',
         'static struct horizon_mapping *alloc_mapping(']
if has_quarantine:
    fixture += re.search(r'^#define HORIZON_SOURCE_TRIES .*$', s, re.M).group(0) + '\n'
    names += ['static void free_backing_pages(', 'static void release_refused_sources_locked(',
              'static BOOL keep_refused_source_locked(']
fixture += '\n'.join(re.findall(r'^#define HORIZON_ANONYMOUS_BACKING_(?:MIN|UNIT) .*$', s, re.M)) + '\n'
names += ['static struct horizon_backing *create_backing_locked(', 'static int map_backing_at_locked(',
          'static int map_backing_at(', 'static int map_anonymous_backings(']
for name in names:
    fixture += function(name)
fixture += r'''
#ifndef HORIZON_SOURCE_TRIES
#define HORIZON_SOURCE_TRIES 0
#endif
#if HAVE_QUARANTINE
#define HELD() refused_source_count
#else
#define HELD() 0u
#endif
static int unmap_range_locked(void *addr, size_t size)
{
    struct horizon_mapping *m;
    while ((m = find_overlap_mapping(addr, size)))
    {
        assert((char *)m->addr >= (char *)addr && (char *)m->addr + m->size <= (char *)addr + size);
        list_remove_mapping(m);
        release_backing(m->backing);
        free_mapping(m);
    }
    return 0;
}

/* The range is mapped whole, in pieces of at most limit bytes, zero filled. */
static size_t check_pieces(char *addr, size_t size, size_t limit)
{
    size_t pieces = 0, i;
    char *cursor = addr;
    while (cursor < addr + size)
    {
        struct horizon_mapping *m = find_overlap_mapping(cursor, 1);
        assert(m && m->addr == cursor && m->size <= limit && m->backing && m->backing->size == m->size);
        for (i = 0; i < m->size; i++) assert(!((unsigned char *)m->backing->heap_addr)[i]);
        cursor += m->size;
        pieces++;
    }
    assert(cursor == addr + size);
    return pieces;
}

static void unmap_all(void)
{
    struct horizon_mapping *m;
    while (mappings.root)
    {
        m = RB_ENTRY_VALUE(mappings.root, struct horizon_mapping, entry);
        list_remove_mapping(m);
        release_backing(m->backing);
        free_mapping(m);
    }
}

int main(void)
{
    const size_t request = 0x3c0000;
    void *addr = (void *)0xe6010000;
    struct horizon_mapping *m;
    void *refused;
    int ret;

    /* Megabonk: the first source has GPU pages in it; another one is taken. */
    refuse_first = 1;
    ret = map_anonymous_backings(addr, request, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, EINVAL);
    if (ret)
    {
        fprintf(stderr, "FAIL 0x3c0000 with a source the kernel refuses: errno=%d after %d map calls\n",
                errno, map_calls);
        return 1;
    }
    m = find_overlap_mapping(addr, request);
    assert(m && m->addr == addr && m->size == request && m->backing);
    assert(!overlaps_device(m->backing->heap_addr, request) && map_calls == 2);
    /* The refused pages stay out of malloc's reach while the GPU has them. */
    assert(HELD() == 1);
    refused = (void *)device_lo;
    unmap_all();

    /* Still lent: the next map of the same size does not get them back. */
    map_calls = 0;
    assert(!map_backing_at(addr, request, PROT_READ|PROT_WRITE, -1, 0, MAP_PRIVATE|MAP_ANON, EINVAL));
    assert(map_calls == 1 && last_source != refused && HELD() == 1);
    unmap_all();

    /* Once the GPU lets them go, the next map gives them back. */
    device_lo = device_hi = 0;
    assert(!map_backing_at(addr, 0x10000, PROT_READ|PROT_WRITE, -1, 0, MAP_PRIVATE|MAP_ANON, EINVAL));
    assert(HELD() == 0);
    unmap_all();

    /* A kernel that refuses every source: a bounded number of tries, then
     * ENOMEM -- out of memory, not an address in the way -- and nothing mapped. */
    refuse_all = 1;
    map_calls = 0;
    ret = map_backing_at(addr, request, PROT_READ|PROT_WRITE, -1, 0, MAP_PRIVATE|MAP_ANON, EINVAL);
    assert(ret == -1 && errno == ENOMEM && !mappings.root);
    assert(map_calls == HORIZON_SOURCE_TRIES && HELD() == HORIZON_SOURCE_TRIES);
    refuse_all = 0;
    device_lo = device_hi = 0;
    assert(!map_backing_at(addr, 0x10000, PROT_READ|PROT_WRITE, -1, 0, MAP_PRIVATE|MAP_ANON, EINVAL));
    assert(HELD() == 0);
    unmap_all();

    /* A refusal with a plain source is the destination's: EEXIST, no retry. */
    refuse_destination = 1;
    map_calls = 0;
    ret = map_backing_at(addr, request, PROT_READ|PROT_WRITE, -1, 0, MAP_PRIVATE|MAP_ANON, EINVAL);
    assert(ret == -1 && errno == EEXIST && map_calls == 1 && HELD() == 0 && !mappings.root);
    refuse_destination = 0;

    /* The heap has no free block above 512 KB: 2 MB + 64 KB comes in pieces. */
    horizon_pages_trim(&backing_pages);
    alloc_limit = 0x80000;
    ret = map_anonymous_backings(addr, 0x210000, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, EINVAL);
    if (ret)
    {
        fprintf(stderr, "FAIL 2 MB + 64 KB with no free block above 512 KB: errno=%d\n", errno);
        return 1;
    }
    assert(check_pieces(addr, 0x210000, 0x80000) > 1);
    unmap_all();
    /* No free block above 64 KB: pieces of 64 KB. */
    alloc_limit = 0x10000;
    assert(!map_anonymous_backings(addr, 0x210000, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, EINVAL));
    assert(check_pieces(addr, 0x210000, 0x10000) == 0x210000 / 0x10000);
    unmap_all();
    /* Nothing above a page: pieces of a page. */
    alloc_limit = 0x1000;
    assert(!map_anonymous_backings(addr, 0x10000, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, EINVAL));
    assert(check_pieces(addr, 0x10000, 0x1000) == 0x10 && !find_overlap_mapping((char *)addr + 0x10000, 1));
    unmap_all();
    /* A piece the kernel refuses for another reason undoes the pieces before it. */
    alloc_limit = 0x80000;
    map_calls = 0;
    fail_map_at = 2;
    ret = map_anonymous_backings(addr, 0x210000, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, EINVAL);
    assert(ret == -1 && errno == EACCES && !mappings.root);
    fail_map_at = -1;
    alloc_limit = (size_t)-1;
    puts("Backing sources: Megabonk's 0x3c0000 with GPU pages, kept until free, bounded retries, ENOMEM; "
         "fragmented heap in 512 KB, 64 KB and 4 KB pieces, rollback passed");
    horizon_pages_trim(&backing_pages);
    return 0;
}
'''
fixture = fixture.replace('#if HAVE_QUARANTINE', '#if ' + ('1' if has_quarantine else '0'))
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'refused_sources.c'
    c.write_text(fixture)
    exe = Path(tmp) / 'refused_sources'
    subprocess.run([sys.argv[2] if len(sys.argv) > 2 else 'cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                    '-Wno-unused-variable', '-Wno-unused-function', '-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer', '-I' + str(root / 'include'), '-I' + str(root / 'dlls/ntdll/unix'),
                    str(c), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([str(exe)]).returncode)
