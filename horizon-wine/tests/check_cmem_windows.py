#!/usr/bin/env python3
"""Compressed memory in 2 MB windows (dlls/ntdll/unix/horizon_cmem.h,
cm_window_plan; horizon.c, cmem_probe_locked; virtual.c, map_view).

The kernel maps a 2 MB window whose program address and source line up with
one entry and pays a page table on each side for a window a mapping splits
a window taken out whole leaves its source block all given up,
which goes back to the pool or the heap in one piece. So a window that can
go whole is taken whole or passed over, in part only every other sweep or
when memory runs out now; and a 64-bit program's views of 2 MB and more
placed above 4 GB start on a 2 MB boundary, so that their windows can go
whole (Carafe's 0078).

Three parts, with mutants that must fail:
 1. The real cmem_probe_locked and cmem_window_end of horizon.c, built on the
    host with the real header, over a made-up 64-bit game's memory: views of
    every size, backed in pieces of up to 16 MB as map_anonymous_backings
    does, sources of 2 MB and more on a 2 MB boundary as
    horizon_pages_alloc_dedicated gives them, smaller ones in 2 MB arenas;
    chunks cold, touched or incompressible. Four runs -- views on 64 KB or
    on 2 MB, windows off or on -- take the same amount out; what they leave
    is measured: windows split, source blocks given up whole, calls. And a
    mapping beginning inside the last window of the one before, which a
    whole sweep passes over: its part of that window is taken in the same
    sweep.
 2. horizon_large_view_aligned of virtual.c on the host: only a 64-bit
    program's view of 2 MB and more that Wine places, and only when on; and
    in map_view only in the free space above 4 GB, back to 64 KB when there
    is no room (part 3).
 3. The wiring: the switches, the [INIT] lines, [MEMDETAIL]'s counts, the
    fallback in map_view, and this check in check-runtime-console.sh."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
horizon = (unix / 'horizon.c').read_text(encoding='utf-8')
virtual = (unix / 'virtual.c').read_text(encoding='utf-8')
header = (unix / 'horizon_cmem.h').read_text(encoding='utf-8')
fp_header = (unix / 'horizon_file_pages.h').read_text(encoding='utf-8')
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
console = (root / 'horizon-wine/check-runtime-console.sh').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='cmem-windows.', dir=os.environ.get('TMPDIR')))
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))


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


def define(text, name):
    line = re.search(r'^#define ' + name + r'\b.*$', text, re.M)
    assert line, name
    return line.group(0) + '\n'


def build_run(name, files, args=()):
    tree = work / name
    tree.mkdir()
    for file, text in files.items():
        (tree / file).write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer', f'-I{tree}',
                            f'-I{root / "include"}', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return subprocess.CompletedProcess([], 2, '', 'does not build:\n' + built.stderr[-3000:])
    try:
        # records of one run are let go with its store by memset: not leaks to look for here
        return subprocess.run([str(tree / 'test'), *args], capture_output=True, text=True, timeout=600,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 1, '', 'timed out')


# ---- 1. The probe over a made-up 64-bit game ----
SIM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define max(a, b) ((a) > (b) ? (a) : (b))
#define min(a, b) ((a) < (b) ? (a) : (b))
#include "horizon_cmem.h"
@DEFINES@
struct backing { char *heap_addr; u64 born; };
struct horizon_mapping { void *addr; size_t size; struct backing *backing; size_t source_offset; };

static struct cm_store *cmem;
static struct cm_policy cmem_policy;
static struct { unsigned long long young_bytes, skip_raw, skip_hot, skip_reg_raw, skip_reg_hot, busy; } cmem_profile;
static uintptr_t cmem_cursor;
static int page_out_marks_lost;
static void page_out_drain_marks_locked( void ) {}
static u64 armGetSystemTick( void ) { return 1000; }
static u64 armNsToTicks( u64 ns ) { return ns; }
static BOOL cmem_usable( const struct horizon_mapping *mapping ) { (void)mapping; return TRUE; }

/* The game: views from BASE, chunk by chunk. */
#define BASE        ((uintptr_t)0x1000010000ull)   /* 64 KB past a 2 MB boundary, as Wine's next view may be */
#define SPACE       ((uintptr_t)3 << 30)
#define CHUNKS      (SPACE / CM_CHUNK)
#define SOURCE      ((uintptr_t)0x8000000000ull)
#define MAX_MAPS    8192
enum { NONE, COLD, HOT, RAW };
static unsigned char kind[CHUNKS], taken[CHUNKS];
static uintptr_t source_of[CHUNKS];
static struct horizon_mapping maps[MAX_MAPS];
static struct backing backings[MAX_MAPS];
static unsigned int map_count;
static unsigned long long calls, samples;
static uint64_t now = UINT64_C(1000) * CM_SECOND_NS;
static uint64_t rng;

static uint64_t rnd( void )
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return rng;
}

static size_t index_of( uintptr_t addr ) { return (addr - BASE) / CM_CHUNK; }

static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    unsigned int lo = 0, hi = map_count;
    (void)size;
    while (lo < hi)   /* the first that ends past addr */
    {
        unsigned int mid = (lo + hi) / 2;
        if ((uintptr_t)maps[mid].addr + maps[mid].size <= (uintptr_t)addr) lo = mid + 1;
        else hi = mid;
    }
    return lo < map_count ? &maps[lo] : NULL;
}

/* Reads the chunk: the cost a window passed over should not pay. */
static int cmem_sample_raw_locked( uintptr_t addr ) { samples++; return kind[index_of( addr )] == RAW; }
static void cmem_raw_verify_locked( uintptr_t addr ) { (void)addr; }

static size_t cmem_take_out_locked( struct horizon_mapping *mapping, char *start, size_t size, uint64_t when )
{
    size_t at;

    assert( (uintptr_t)start >= (uintptr_t)mapping->addr &&
            (uintptr_t)start + size <= (uintptr_t)mapping->addr + mapping->size );
    calls++;
    for (at = 0; at < size; at += CM_CHUNK)
    {
        size_t i = index_of( (uintptr_t)start + at );
        assert( kind[i] == COLD && !taken[i] );
        taken[i] = 1;
        cm_probe_note( cmem, (uintptr_t)start + at, when );
    }
    return size;
}

@FUNCTIONS@

/* Arenas of the pool for pieces under 2 MB, blocks on a 2 MB boundary for
 * the rest (horizon_pages_alloc_dedicated). */
static uintptr_t source_next = SOURCE, arena_at, arena_end;

static uintptr_t source_take( size_t size )
{
    uintptr_t at;

    if (size >= CMEM_WINDOW)
    {
        at = (source_next + CMEM_WINDOW - 1) & ~(CMEM_WINDOW - 1);
        source_next = at + ((size + CMEM_WINDOW - 1) & ~(CMEM_WINDOW - 1));
        return at;
    }
    if (arena_end - arena_at < size)
    {
        arena_at = (source_next + CMEM_WINDOW - 1) & ~(CMEM_WINDOW - 1);
        arena_end = arena_at + CMEM_WINDOW;
        source_next = arena_end;
    }
    at = arena_at;
    arena_at += size;
    return at;
}

static size_t view_size( void )
{
    unsigned int pick = rnd() % 100;

    if (pick < 55) return (1 + rnd() % 16) * CM_CHUNK;                    /* 64 KB to 1 MB */
    if (pick < 85) return ((size_t)2 << 20) + (rnd() % 224) * CM_CHUNK;   /* 2 to 16 MB, any 64 KB */
    return (size_t)(32 + 32 * (rnd() % 2)) << 20;                         /* pools of 32 and 64 MB */
}

static void layout( int aligned, uint64_t seed )
{
    uintptr_t cursor = BASE, end = BASE + SPACE - ((size_t)80 << 20);
    size_t i;

    rng = seed;
    memset( kind, NONE, sizeof(kind) );
    memset( taken, 0, sizeof(taken) );
    map_count = 0;
    source_next = SOURCE;
    arena_at = arena_end = 0;
    while (cursor < end && map_count + 8 < MAX_MAPS)
    {
        size_t size = view_size(), at;
        uintptr_t view = aligned && size >= CMEM_WINDOW ? (cursor + CMEM_WINDOW - 1) & ~(CMEM_WINDOW - 1) : cursor;
        unsigned int temper = rnd() % 100;

        /* Its backing in pieces of up to 16 MB from its start (map_anonymous_backings). */
        for (at = 0; at < size; )
        {
            size_t piece = size - at < ((size_t)16 << 20) ? size - at : (size_t)16 << 20;
            struct horizon_mapping *mapping = &maps[map_count];
            uintptr_t source = source_take( piece );

            backings[map_count].heap_addr = (char *)source;
            mapping->addr = (void *)(view + at);
            mapping->size = piece;
            mapping->backing = &backings[map_count++];
            mapping->source_offset = 0;
            for (i = 0; i < piece / CM_CHUNK; i++) source_of[index_of( view + at ) + i] = source + i * CM_CHUNK;
            at += piece;
        }
        /* Half cold, a fifth touched, one in twenty does not compress (packed
         * textures), the rest cold and touched in runs of 64 KB to 1 MB; and
         * 1 % of cold chunks alone does not compress. */
        for (i = index_of( view ); i < index_of( view + size ); )
        {
            size_t run = temper >= 75 ? 1 + rnd() % 16 : size / CM_CHUNK, j;
            unsigned char what = temper < 50 ? COLD : temper < 70 ? HOT : temper < 75 ? RAW :
                                 rnd() % 2 ? COLD : HOT;

            for (j = 0; j < run && i < index_of( view + size ); j++, i++)
                kind[i] = what == COLD && rnd() % 100 < 1 ? RAW : what;
        }
        cursor = view + size;
        if (rnd() % 4 == 0) cursor += (1 + rnd() % 8) * CM_CHUNK;   /* a freed view left a gap */
    }
    for (i = 0; i < CHUNKS; i++)
        if (kind[i] == HOT) cm_keep( cmem, cm_record( cmem, BASE + i * CM_CHUNK ), now + (UINT64_C(1) << 50) );
}

struct result { unsigned long long taken_mb, calls, samples, split_dest, split_source, whole_source, whole_dest; };

static void count( struct result *r )
{
    size_t w, i, per = CMEM_WINDOW / CM_CHUNK;
    uintptr_t window, addr;
    static unsigned char block_taken[SPACE / CM_CHUNK], block_all[SPACE / CM_CHUNK];

    memset( r, 0, sizeof(*r) );
    r->calls = calls;
    r->samples = samples;
    memset( block_taken, 0, sizeof(block_taken) );
    memset( block_all, 0, sizeof(block_all) );
    /* Windows by address: the first begins before BASE. */
    for (window = BASE & ~(CMEM_WINDOW - 1); window < BASE + SPACE; window += CMEM_WINDOW)
    {
        unsigned int mapped = 0, out = 0;

        for (addr = window; addr < window + CMEM_WINDOW; addr += CM_CHUNK)
        {
            if (addr < BASE || addr >= BASE + SPACE) continue;
            i = index_of( addr );
            mapped += kind[i] != NONE;
            out += taken[i];
            if (kind[i] != NONE)
            {
                size_t block = (source_of[i] - SOURCE) / CMEM_WINDOW;
                block_all[block]++;
                block_taken[block] += taken[i];
            }
        }
        r->taken_mb += out;
        if (out && out < mapped) r->split_dest++;
        if (out && out == per) r->whole_dest++;
    }
    for (w = 0; w < sizeof(block_all); w++)
    {
        if (block_taken[w] && block_taken[w] < block_all[w]) r->split_source++;
        if (block_taken[w] && block_taken[w] == block_all[w] && block_all[w] == per) r->whole_source++;
    }
    r->taken_mb = r->taken_mb * CM_CHUNK >> 20;
}

/* Takes need bytes out, budget at a time as the background does, or all
 * there is when need is 0; acute as memory running out now. */
static void sweep( size_t need, size_t budget, int acute, struct result *r )
{
    size_t total = 0, got;
    unsigned int idle = 0;

    cmem->acute = acute;
    while ((!need || total < need) && idle < 2)
    {
        got = cmem_probe_locked( budget, 0, now, ~(u64)0 );
        total += got;
        idle = got ? 0 : idle + 1;
    }
    count( r );
}

static void run( int aligned, int windows, size_t need, size_t budget, int acute, struct result *r )
{
    static struct cm_store store;

    cm_store_init( &store, NULL, NULL );
    store.hold_ns = UINT64_C(1) << 50;
    cmem = &store;
    cmem_cursor = 0;
    calls = samples = 0;
    store.windows = windows;
    layout( aligned, 0x9e3779b97f4a7c15ull );
    sweep( need, budget, acute, r );
}

/* A mapping beginning inside the last window of the one before it (one split
 * by a put back, a neighbouring view). A whole sweep passes that window over
 * for the first, as it ends inside it; for the second the window begins
 * before it, so its part is taken as before, in the same sweep. */
static void beside( void )
{
    static struct cm_store store;
    uintptr_t x = (BASE + CMEM_WINDOW - 1) & ~(CMEM_WINDOW - 1), mb = (uintptr_t)1 << 20;
    size_t i;

    cm_store_init( &store, NULL, NULL );
    store.hold_ns = UINT64_C(1) << 50;
    store.windows = 1;
    cmem = &store;
    cmem_cursor = 0;
    calls = samples = 0;
    memset( kind, NONE, sizeof(kind) );
    memset( taken, 0, sizeof(taken) );
    /* [x, x + 3 MB) and [x + 3 MB, x + 5 MB): one backing on 2 MB, split in two. */
    map_count = 2;
    backings[0].heap_addr = (char *)SOURCE;
    backings[0].born = 0;
    for (i = 0; i < 2; i++)
    {
        maps[i].addr = (void *)(x + i * 3 * mb);
        maps[i].size = (3 - i) * mb;
        maps[i].backing = &backings[0];
        maps[i].source_offset = i * 3 * mb;
    }
    for (i = index_of( x ); i < index_of( x + 5 * mb ); i++) kind[i] = COLD;
    assert( !store.window_part );
    cmem_probe_locked( (size_t)64 << 20, 0, now, ~(u64)0 );
    /* A whole sweep: the first window whole, the first mapping's last one passed over, */
    for (i = index_of( x ); i < index_of( x + 2 * mb ); i++) assert( taken[i] );
    for (i = index_of( x + 2 * mb ); i < index_of( x + 3 * mb ); i++) assert( !taken[i] );
    /* the second's part of it taken all the same, and its own last one passed over. */
    for (i = index_of( x + 3 * mb ); i < index_of( x + 4 * mb ); i++) assert( taken[i] );
    for (i = index_of( x + 4 * mb ); i < index_of( x + 5 * mb ); i++) assert( !taken[i] );
    assert( store.st.windows_skipped == 2 && store.window_part );
    puts( "a mapping inside the window passed over for the one before: its part taken in the same sweep" );
}

int main( void )
{
    static const char *names[4] = { "64K views, windows off", "64K views, windows on",
                                    "2M views, windows off", "2M views, windows on" };
    struct result r[4], all[4], acute, acute_off, small;
    unsigned long long skipped;
    size_t need = (size_t)512 << 20;
    int k;

    setvbuf( stdout, NULL, _IONBF, 0 );   /* what was measured, before an assert stops it */
    beside();
    /* The same 512 MB out, 8 MB a call (min( 2 * budget, CMEM_PROBE_BYTES )). */
    for (k = 0; k < 4; k++)
    {
        run( k >= 2, k & 1, need, (size_t)8 << 20, 0, &r[k] );
        printf( "%-24s taken_mb=%llu calls=%llu samples=%llu split_windows=%llu split_sources=%llu whole_windows=%llu "
                "whole_sources=%llu (%llu MB given back in 2 MB blocks)\n", names[k], r[k].taken_mb, r[k].calls, r[k].samples,
                r[k].split_dest, r[k].split_source, r[k].whole_dest, r[k].whole_source, r[k].whole_source * 2 );
    }
    /* All of it: nothing is lost to the windows, two sweeps at most more. */
    for (k = 0; k < 4; k++) run( k >= 2, k & 1, 0, (size_t)8 << 20, 0, &all[k] );
    printf( "all there is: %llu/%llu/%llu/%llu MB\n", all[0].taken_mb, all[1].taken_mb, all[2].taken_mb,
            all[3].taken_mb );
    for (k = 0; k < 4; k++) assert( r[k].taken_mb >= need >> 20 && r[k].taken_mb <= (need >> 20) + 64 );
    assert( all[0].taken_mb == all[1].taken_mb && all[2].taken_mb == all[3].taken_mb );
    /* With windows on, the same memory comes out in whole blocks and splits fewer;
     * views on 64 KB line up by chance at most, and lose nothing. */
    assert( r[1].whole_source >= r[0].whole_source && r[3].whole_source > r[2].whole_source );
    assert( r[1].split_dest <= r[0].split_dest && r[3].split_dest < r[2].split_dest );
    /* A window passed over costs the reads of its chunks before the one that stopped
     * it, once, and a mapping beside it its own part of the window: 16 % more at most
     * (15.4 %; 13.5 % in an earlier build, when the part beside was passed over too; 18.6 %
     * when a touched one is found only by reading up to it). */
    assert( r[3].samples * 50 <= r[0].samples * 58 );
    /* Views on 2 MB give whole windows where 64 KB views gave none to take. */
    assert( r[3].whole_source > r[1].whole_source && r[3].whole_dest > r[1].whole_dest );
    assert( r[3].split_dest < r[1].split_dest && r[3].calls < r[0].calls );
    /* Whole first, then the rest: nine tenths in whole blocks, a quarter of the splits
     * (94.6 % and 29 of 129; 96.5 % and 14 in an earlier build, which passed over the part beside too
     * a mapping's last window taken in a whole sweep, 85 % and 49). */
    assert( r[3].whole_source * 2 * 10 >= r[3].taken_mb * 9 && r[3].split_dest * 4 <= r[0].split_dest );
    /* Memory running out now: windows in part as readily, the same as off. */
    run( 1, 1, need, (size_t)8 << 20, 1, &acute );
    skipped = cmem->st.windows_skipped;
    run( 1, 0, need, (size_t)8 << 20, 1, &acute_off );
    printf( "acute: %llu split windows, %llu without windows, %llu passed over\n", acute.split_dest,
            acute_off.split_dest, skipped );
    /* nothing waits; a window's run past the budget moves the calls' ends a little */
    assert( !skipped && acute.split_dest * 10 <= acute_off.split_dest * 11 &&
            acute_off.split_dest * 10 <= acute.split_dest * 11 );
    /* A budget under a window still takes a whole one. */
    run( 1, 1, (size_t)64 << 20, (size_t)256 << 10, 0, &small );
    printf( "256 KB a call: %llu whole windows, %llu calls\n", small.whole_dest, small.calls );
    assert( small.whole_dest >= 16 );
    printf( "the probe takes windows whole first: %llu of %llu MB given back in 2 MB blocks (was %llu), "
            "%llu windows split (was %llu), %llu calls (was %llu)\n", r[3].whole_source * 2, r[3].taken_mb,
            r[0].whole_source * 2, r[3].split_dest, r[0].split_dest, r[3].calls, r[0].calls );
    return 0;
}
'''


def sim(text_horizon, text_header):
    functions = function(text_horizon, 'static uintptr_t cmem_window_end(') + '\n' + \
        function(text_horizon, 'static size_t cmem_probe_locked(') + '\n'
    defines = define(text_horizon, 'CMEM_PROBE_RUN') + define(text_horizon, 'CMEM_WINDOW')
    return {'test.c': SIM.replace('@DEFINES@', defines).replace('@FUNCTIONS@', functions),
            'horizon_cmem.h': text_header, 'horizon_file_pages.h': fp_header}


original = build_run('original', sim(horizon, header))
print(original.stdout, end='')
assert original.returncode == 0, original.stdout + original.stderr
sim_mutants = {
    # a window that can go whole taken in part in every sweep
    'never passed over': (('horizon', '            if (plan == CM_WINDOW_SKIP)\n',
                           '            if (0 && plan == CM_WINDOW_SKIP)\n'),
                          ('horizon', '        if (plan == CM_WINDOW_WHOLE && run - at < CMEM_WINDOW && !cm_window_part_ok( cmem ))',
                           '        if (0)')),
    # the sweeps never take windows in part: memory left out for good
    'never in part': [('header', '    return store->window_part || store->acute;', '    return store->acute;')],
    # memory running out now still waits for whole windows
    'acute ignored': [('header', '    return store->window_part || store->acute;', '    return store->window_part;')],
    # the sweep never changes
    'sweeps alike': [('horizon', '            cm_window_sweep_end( cmem );\n', '')],
    # a source off the boundary taken for one that can go whole
    'source ignored': [('header', ' || (source & (CM_WINDOW - 1)))', ' || (source & 0))')],
    # a mapping's last window, cut short by its end, taken in part in a whole sweep
    'tails first': [('header', '    if (!store->windows || window < map_start || (source & (CM_WINDOW - 1))) return CM_WINDOW_ANY;',
                     '    if (!store->windows || window < map_start || (source & (CM_WINDOW - 1)) ||\n'
                     '        map_end - window < CM_WINDOW) return CM_WINDOW_ANY;')],
    # a window with a chunk touched taken for whole
    'a touched chunk ignored': [('header', '        for (i = 1; i < CM_WINDOW_CHUNKS && cm_candidate( store, window + i * CM_CHUNK, now ); i++) {}',
                                 '        i = CM_WINDOW_CHUNKS;')],
    # the budget cuts a whole window short
    'budget cuts a window': [('horizon', '        if (plan == CM_WINDOW_WHOLE && room < CMEM_WINDOW) room = CMEM_WINDOW;\n', '')],
    # a window passed over to its end, past the start of a mapping beside
    'passed over to the window\'s end': [('horizon', '                cmem_cursor = min( window + CMEM_WINDOW, map_end );\n',
                                         '                cmem_cursor = window + CMEM_WINDOW;\n')],
    # off: the switch not obeyed
    'switch ignored': [('header', '    if (!store->windows || window < map_start', '    if (window < map_start')],
}


def sim_mutant(name, changes):
    texts = {'horizon': horizon, 'header': header}
    for where, old, new in changes:
        assert texts[where].count(old) == 1, name
        texts[where] = texts[where].replace(old, new)
    return build_run('sim-' + re.sub(r'\W+', '-', name), sim(texts['horizon'], texts['header']))


for name, result in [(name, future.result()) for name, future in
                     [(name, pool.submit(sim_mutant, name, changes)) for name, changes in sim_mutants.items()]]:
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}'
    assert 'does not build' not in result.stderr, f'mutant does not build: {name}\n{result.stderr}'
    print(f'mutant fails as it should: {name}')


# ---- 2. Which views go on 2 MB ----
aligned = function(virtual, 'static inline BOOL horizon_large_view_aligned(')
PLACE = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
static int win64 = 1, wow64;
#define is_win64 win64
static BOOL is_wow64( void ) { return wow64; }
@DEFINES@
int wine_nx_large_views_2mb;
@FUNCTION@
int main( void )
{
    static char here;
    wine_nx_large_views_2mb = 1;
    assert( horizon_large_view_aligned( NULL, (size_t)2 << 20, 0 ) );
    assert( horizon_large_view_aligned( NULL, (size_t)64 << 20, 0 ) );
    assert( !horizon_large_view_aligned( NULL, ((size_t)2 << 20) - 4096, 0 ) );   /* under 2 MB */
    assert( !horizon_large_view_aligned( &here, (size_t)64 << 20, 0 ) );           /* placed by the program */
    assert( !horizon_large_view_aligned( NULL, (size_t)64 << 20, 0xffff ) );       /* its own alignment */
    wow64 = 1;
    assert( !horizon_large_view_aligned( NULL, (size_t)64 << 20, 0 ) );           /* a 32-bit program */
    wow64 = 0;
    wine_nx_large_views_2mb = 0;
    assert( !horizon_large_view_aligned( NULL, (size_t)64 << 20, 0 ) );           /* off */
    puts( "views on 2 MB: a 64-bit program's of 2 MB and more that Wine places, only when on" );
    return 0;
}
'''


def place(text):
    return {'test.c': PLACE.replace('@DEFINES@', define(virtual, 'HORIZON_LARGE_VIEW')).replace('@FUNCTION@', text)}


result = build_run('place', place(aligned))
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
place_mutants = {
    'a 32-bit program too': ('    return is_win64 && !is_wow64();', '    return is_win64;'),
    'small views too': ('|| size < HORIZON_LARGE_VIEW)', ')'),
    'switch ignored': ('    if (!__atomic_load_n( &wine_nx_large_views_2mb, __ATOMIC_RELAXED )) return FALSE;\n', ''),
    'a placed view moved': ('    if (base || align_mask', '    if (align_mask'),
    'its own alignment overridden': ('    if (base || align_mask || size', '    if (base || size'),
}
for name, result in [(name, future.result()) for name, future in
                     [(name, pool.submit(lambda n, o, w: build_run('place-' + re.sub(r'\W+', '-', n),
                                                                     place(aligned.replace(o, w, 1))), name, old, new))
                      for name, (old, new) in place_mutants.items()]]:
    assert aligned.count(place_mutants[name][0]) == 1, name
    assert result.returncode != 0, f'mutant survived: {name}'
    assert 'does not build' not in result.stderr, f'mutant does not build: {name}\n{result.stderr}'
    print(f'mutant fails as it should: {name}')


# ---- 3. The wiring ----
def wiring_error(horizon_text, virtual_text, runtime_text, console_text):
    view = function(virtual_text, 'static NTSTATUS map_view(')
    first = view[view.index('{') + 1:]
    # asked of the program's own alignment, before Wine's 64 KB stands in for none
    if first.index('BOOL large = horizon_large_view_aligned( base, size, align_mask );') > first.index(
            'if (!align_mask) align_mask = granularity_mask;'):
        return 'map_view asks after its 64 KB stand in'
    if 'free_mask = HORIZON_LARGE_VIEW - 1;\n            view_size = host_size + free_mask + 1;' not in view:
        return 'no 2 MB in the free space'
    # the area below 4 GB and a search within limits stay on 64 KB
    if 'if (!high && (ptr = map_reserved_area( start, end, host_size, top_down, unix_prot, align_mask )))' not in view \
            or 'if (!(ptr = map_free_area( start, end, host_size, top_down, unix_prot, align_mask )))' not in view:
        return 'views on 2 MB below 4 GB or within limits'
    if 'free_mask = align_mask;\n                    view_size = host_size + align_mask + 1;\n                    continue;' \
            not in view:
        return 'no fallback to 64 KB'
    if 'ptr = unmap_extra_space( ptr, view_size, host_size, free_mask );' not in view:
        return 'a view on 2 MB trimmed to 64 KB'
    probe = function(horizon_text, 'static size_t cmem_probe_locked(')
    if 'cm_window_plan( cmem, at,' not in probe or 'cm_window_sweep_end( cmem );' not in probe:
        return 'the probe does not plan windows'
    configure = function(horizon_text, 'int horizon_cmem_configure(')
    if 'cmem->windows = !wine_nx_cmem_no_windows;' not in configure or ' windows=%d' not in configure:
        return 'the windows switch not set or not said'
    report = function(horizon_text, 'int horizon_memory_map_report(')
    if 'windows=%llu/%llu/%llu views_2mb=%u/%u' not in report or 'windows_skipped = cmem->st.windows_skipped;' \
            not in report:
        return '[MEMDETAIL] does not count windows'
    if '"%.*sno-cmem-windows.txt"' not in runtime_text or \
            'wine_nx_cmem_no_windows = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );' \
            not in runtime_text:
        return 'no-cmem-windows.txt not read'
    if '"%.*sno-large-views-2mb.txt"' not in runtime_text or \
            '__atomic_store_n( &wine_nx_large_views_2mb, runtime_large_views_2mb, __ATOMIC_RELAXED );' not in runtime_text:
        return 'no-large-views-2mb.txt not read or not set'
    if 'static int runtime_large_views_2mb = 1;' not in runtime_text:
        return 'views on 2 MB off by default'
    if 'log_line( "[INIT] large views on 2 MB (large-views-2mb): %s",' not in runtime_text:
        return 'no [INIT] line for views on 2 MB'
    # set for the game, after the launcher's views: with the packing above 4 GB
    if runtime_text.index('__atomic_store_n( &wine_nx_large_views_2mb') < runtime_text.index(
            'armed = horizon_virtmem_pack_arm( runtime_va_pack );'):
        return 'views on 2 MB set before the game'
    if 'python3 "$root/horizon-wine/tests/check_cmem_windows.py"' not in console_text:
        return 'not in check-runtime-console.sh'
    return None


def wiring(*texts):
    try:
        return wiring_error(*texts)
    except ValueError as error:
        return f'missing: {error}'


assert wiring(horizon, virtual, runtime, console) is None, wiring(horizon, virtual, runtime, console)
texts = (horizon, virtual, runtime, console)
wiring_mutants = {
    'no fallback': (1, '                    continue;\n                }\n#endif\n', '                }\n#endif\n'),
    'below 4 GB too': (1, 'if (!high && (ptr = map_reserved_area( start, end, host_size, top_down, unix_prot, align_mask )))',
                       'if (!high && (ptr = map_reserved_area( start, end, host_size, top_down, unix_prot, free_mask )))'),
    'trimmed on 64 KB': (1, 'ptr = unmap_extra_space( ptr, view_size, host_size, free_mask );',
                         'ptr = unmap_extra_space( ptr, view_size, host_size, align_mask );'),
    'off by default': (2, 'static int runtime_large_views_2mb = 1;', 'static int runtime_large_views_2mb = 0;'),
    'windows switch not read': (2, '"%.*sno-cmem-windows.txt"', '"%.*sno-cmem-window.txt"'),
    'windows not set': (0, '        cmem->windows = !wine_nx_cmem_no_windows;\n', ''),
    'sweep never ends': (0, '            cm_window_sweep_end( cmem );\n', ''),
    'not counted': (0, '        windows_skipped = cmem->st.windows_skipped;\n', ''),
}
for name, (where, old, new) in wiring_mutants.items():
    assert texts[where].count(old) == 1, name
    changed = list(texts)
    changed[where] = changed[where].replace(old, new)
    assert wiring(*changed) is not None, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print('wiring: views on 2 MB in the free space above 4 GB only, back to 64 KB when there is no room, switches read, [INIT] and [MEMDETAIL] say it '
      f'({len(wiring_mutants)} mutants caught)')
