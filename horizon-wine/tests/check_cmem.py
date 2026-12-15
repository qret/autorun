#!/usr/bin/env python3
"""Compressed memory (dlls/ntdll/unix/horizon_cmem.h, horizon.c): memory the
game has not touched for a while, compressed with zstd at level 1 when memory
is about to run short and unpacked when touched.

Three parts, each with mutants that must fail:
 1. horizon-wine/tests/horizon_cmem.c against the header, with the host's
    libzstd: a chunk is checked as it unpacks, a touch during compression
    wins, nothing works above the mark, what did not compress is tried again
    soon under pressure and at once when its memory is freed or allocated
    again (earlier it was left 300 s), records expired and let go along
    the tree from where they start, the pace on a recorded trace, and a
    random run against a shadow copy of the program's memory reads back
    every byte it wrote.
 2. The wiring in horizon.c, virtual.c, the runtime and the launcher: nothing
    before the game starts, the switch obeyed, only the program's own memory
    taken (no stack, no TEB), nothing above the mark, and a range coming back
    never compresses anything itself.
 3. The real split functions of horizon.c on the host: the mark that says
    "the program allocated this" reaches every piece a reservation is
    committed and split into -- the Wine heap's large blocks among them."""
from pathlib import Path
import os
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
header = (unix / 'horizon_cmem.h').read_text()
fp_header = (unix / 'horizon_file_pages.h').read_text()
test = (root / 'horizon-wine/tests/horizon_cmem.c').read_text()
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='cmem.', dir=os.environ.get('TMPDIR')))
# Mutants build and run side by side, each in a tree of its own; results come back
# in order, so the output reads as it did one by one (CHECK_JOBS=1: one by one).
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))


def mutate(text, name, change):
    for old, new in change if isinstance(change, list) else [change]:
        assert text.count(old) == 1, name
        text = text.replace(old, new)
    return text


def each(items, start):
    futures = [(name, pool.submit(start, name, change)) for name, change in items]
    return [(name, future.result()) for name, future in futures]


def run(name, text, steps):
    tree = work / name
    tree.mkdir()
    (tree / 'horizon_cmem.h').write_text(text)
    (tree / 'horizon_file_pages.h').write_text(fp_header)
    (tree / 'test.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', f'-I{tree}', f'-I{root / "include"}',
                            str(tree / 'test.c'), '-lzstd', '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test'), str(steps)], capture_output=True, text=True, timeout=600,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=1'))
    except subprocess.TimeoutExpired:  # a mutant that never ends fails too
        return subprocess.CompletedProcess([], 1, '', 'timed out')


result = run('original', header, 300000)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    # a chunk packed again only if it is still the one taken, its old bytes let go
    'repack into a chunk unpacked meanwhile': ('    if (!chunk || chunk->state != CM_STORED || chunk->check != job->check ||',
                                               '    if (!chunk || chunk->check != job->check ||'),
    'repack keeps the old bytes live': ('    store->segments[old_segment].live -= cm_slot( old_length );', ''),
    # short of memory, segments up to three quarters full are copied together
    'no compaction past half': ('#define CM_COMPACT_LIVE_SHORT   (CM_SEGMENT * 3 / 4)',
                                '#define CM_COMPACT_LIVE_SHORT   (CM_SEGMENT / 2)'),
    # a game that ran short waits for the pressure to rush
    'rush by pressure alone': ('    policy->rush = policy->u >= CM_RUSH_U || (learned && policy->background);',
                               '    policy->rush = policy->u >= CM_RUSH_U;'),
    # what was learned held for good, Mewgenics' level packed and unpacked 4 GB
    'learned for good': ('              ((!policy->learned_given &&\n', '              (1 || (!policy->learned_given &&\n'),
    # not given in full, what was learned held on a plateau, 80 s of Mewgenics' load
    'learned held on a plateau until given': (
        '                (!policy->first_active_ns || now - policy->first_active_ns < CM_LEARN_FIRST_NS)) ||\n',
        '                1) ||\n'),
    'learned never again on growth': ('    if (policy->g_slow >= CM_LEARN_GROWTH) policy->grew_ns = now;\n', ''),
    'learned off from the start': ('    if (saved >= policy->learned) policy->learned_given = 1;',
                                   '    policy->learned_given = 1;'),
    # a chunk unpacked for the game taken again 5 s later in a rush
    'unpacked chunks short in a rush': ('    if (store->rush && (!chunk->restored || store->acute) && now',
                                        '    if (store->rush && now'),
    'unpacked chunks kept when acute': ('    if (store->rush && (!chunk->restored || store->acute) && now',
                                        '    if (store->rush && !chunk->restored && now'),
    'unpacked mark never set': ('    cm_keep( store, chunk, now + CM_HOT_NS );\n    chunk->restored = 1;',
                                '    cm_keep( store, chunk, now + CM_HOT_NS );'),
    # chunks packed again moments before they come back
    'young chunks packed again': ('        if (now < chunk->since_ns + CM_REPACK_AGE_NS) continue;',
                                  '        if (now < chunk->since_ns + 0 * CM_REPACK_AGE_NS) continue;'),
    # age doubled in a rush despite rush keeping min_age_ns at 1 s
    'age doubled in a rush': ('? 0 : policy->age_shift);', '? policy->age_shift : policy->age_shift);'),
    # presampled raw locks the whole 2 MB region
    'presampled raw locks the region': ('    store->st.presampled++;\n',
                                        '    store->st.presampled++;\n    cm_region_of( store, addr )->raw_ns = now ? now : 1;\n'),
    # in a rush, touched chunks and regions still left alone for long
    'rush ignored for chunks': ('    if (store->rush && (!chunk->restored || store->acute) && now + (CM_HOT_NS - CM_HOT_RUSH_NS) >= chunk->since_ns)\n'
                                '        return 1;\n', ''),
    'rush ignored for regions': ('    if (store->rush && region->pause_ns > CM_REGION_PAUSE_RUSH_NS && until)\n'
                                 '        until -= region->pause_ns - CM_REGION_PAUSE_RUSH_NS;\n', ''),
    # a game that ran short waits as long as any
    'learned wait ignored': ('    if (learned && age > CM_PROBE_AGE_LOW_NS) age = CM_PROBE_AGE_LOW_NS;', ''),
    # an entropy threshold that calls everything raw, or nothing
    'entropy calls all raw': ('    return cm_entropy_bits( src ) >= CM_ENTROPY_RAW;', '    return cm_entropy_bits( src ) >= 0;'),
    'entropy calls none raw': ('    return cm_entropy_bits( src ) >= CM_ENTROPY_RAW;', '    return cm_entropy_bits( src ) < 0;'),
    'entropy miscounted': ('    return 12.0f - sum / (float)CM_SAMPLE;', '    return 11.0f - sum / (float)CM_SAMPLE;'),
    # a clock behind the last look wraps dt to 2^64
    'time going back taken in': ('    if (now <= policy->last_ns) return policy->background;\n', ''),
    # stuck below the floor with no growth, the budget fell to nothing
    'no watermark budget': ('        if (gap > budget) budget = gap;\n    }\n    if (policy->heap_u)',
                            '        (void)gap;\n    }\n    if (policy->heap_u)'),
    # free counts the pool's pages, and the heap at 85 MB left compression stopped
    'the heap alone ignored': ('            if (policy->heap_u > policy->u) policy->u = policy->heap_u;\n',
                               '            policy->heap_u = 0;\n'),
    'the heap does not keep the background on': ('heap_free >= CM_ARENAS_KEEP && !policy->heap_u)',
                                                 'heap_free >= CM_ARENAS_KEEP)'),
    'the heap stops at once above its mark': ('heap_free < (policy->heap_low ? CM_HEAP_OFF : CM_HEAP_LOW)',
                                              'heap_free < CM_HEAP_LOW'),
    # the heap pressing as a rush: what was touched compressed again at once
    'the heap presses in a rush': [('            policy->heap_u = CM_HEAP_U * (double)', '            policy->heap_u = 1 * (double)'),
                                   ('            if (policy->heap_u > CM_HEAP_U) policy->heap_u = CM_HEAP_U;\n', '')],
    # holes freed in arenas still in use, compressed for ever
    'the heap never given up': ('        if (saved - policy->heap_saved_mark >= CM_HEAP_TRY)',
                                '        if (0 && saved - policy->heap_saved_mark >= CM_HEAP_TRY)'),
    'the heap given up for good': ('            policy->heap_off_until_ns = now + CM_HEAP_RETRY_NS;',
                                   '            policy->heap_off_until_ns = ~(uint64_t)0;'),
    # a run that ran short teaches nothing
    'learned ignored': ('    if (free < CM_LOW_MIN + learned)\n', '    if (free < CM_LOW_MIN)\n'),
    # what unpacks is handed on unchecked
    'no check on unpack': ('    if (fp_xxh64( out, CM_CHUNK ) != chunk->check)', '    if (0)'),
    # a chunk of one word comes back as zeros
    'same chunk filled wrong': ('for (i = 0; i < size / sizeof(*word); i++) word[i] = chunk->check;',
                                'for (i = 0; i < size / sizeof(*word); i++) word[i] = 0;'),
    # a chunk that does not fit kept as if it did
    'incompressible stored': ('    packed->kind = packed->length && packed->length <= CM_STORED_MAX ? CM_PACK_DATA : CM_PACK_RAW;',
                              '    packed->kind = CM_PACK_DATA;'),
    # a chunk compressed the moment it is probed
    'young probes packed': ('        if (now - chunk->since_ns < min_age) return NULL;  /* the rest are younger */\n',
                            '        if (now - chunk->since_ns < min_age && 0) return NULL;\n'),
    # a touch while it is compressed does not count
    'touch ignored': ('    if (chunk && (chunk->state == CM_PROBED || chunk->state == CM_PACKING)) cm_keep( store, chunk, now + CM_HOT_NS );\n',
                      '    (void)chunk;\n'),
    # the result of an attempt taken after the chunk changed
    'stale result taken': ('    if (chunk && chunk->state == CM_PACKING && chunk->attempt == attempt) return chunk;',
                           '    if (chunk && (attempt || 1)) return chunk;'),
    # a decommitted range keeps its record
    'forget keeps the record': ('    if (!size || end < addr || !store->records) return 0;', '    if (size) return 0;'),
    # compaction copies, and the chunk still points at the old place
    'compaction loses the handle': ('        chunk->offset = offset;\n', ''),
    # a segment given back with chunks still in it
    'segment freed while live': ('    if (!seg->live && (int)chunk->segment != store->open) cm_segment_release( store, chunk->segment );',
                                 '    if ((int)chunk->segment != store->open) cm_segment_release( store, chunk->segment );'),
    # a chunk taken with nowhere to put it
    'no room held ahead': ('    return store->spare || (store->open >= 0 && store->segments[store->open].used + CM_STORED_MAX <= CM_SEGMENT);',
                           '    return store || 1;'),
    # pages brought back still counted out
    'restored pages stay out': ('    chunk->out &= (uint16_t)~pages;\n    store->st.restores++;',
                                '    chunk->out &= (uint16_t)~(pages & 0);\n    store->st.restores++;'),
    # unpacking floods in and compression goes on
    'no thrash pause': ('    return now < store->thrash_until_ns;', '    return now < store->thrash_until_ns && 0;'),
    # the background compressed 8 MB/s at most
    'a ceiling of 8 MB a second': ('    policy->budget = (unsigned long long)(budget * CM_SAMPLE_NS / CM_SECOND_NS);',
                            '    policy->budget = (unsigned long long)((budget > 8 * 1048576.0 ? 8 * 1048576.0 : budget) *'
                            ' CM_SAMPLE_NS / CM_SECOND_NS);'),
    # in a rush nobody but the background compresses
    'no help from the allocating threads': ('    policy->assist = policy->background && (',
                                            '    policy->assist = 0 && policy->background && ('),
    # demand from free memory alone: compression working hides the need for it, and the background flaps
    'demand without what was saved': (
        '    demand = ((double)policy->last_free - (double)free + (double)saved - (double)policy->last_saved) *',
        '    demand = ((double)policy->last_free - (double)free + 0 * (double)saved) *'),
    # the old probe of 5 s in a rush too
    'a probe of 5 s in a rush': (
        '    age = (double)CM_PROBE_AGE_NS * (1 - policy->u) + (double)CM_PROBE_AGE_LOW_NS * policy->u;',
        '    age = (double)CM_PROBE_AGE_NS + 0 * (double)CM_PROBE_AGE_LOW_NS * policy->u;'),
    # the background at work with no growth at all
    'works without pressure': ('    if (!policy->background && policy->u > 0)', '    if (!policy->background && policy->u >= 0)'),
    # noise compressed whole, every chunk of it
    'no sample': ('    return !compress( ctx, out, CM_SAMPLE * 3 / 4, strip, CM_SAMPLE );',
                  '    return !compress( ctx, out, CM_SAMPLE * 3 / 4, strip, CM_SAMPLE ) && 0;'),
    # a raw chunk noted before its probe is tried again at once
    'noted raw not kept': ('    chunk->raw = 1;\n    chunk->since_ns = now;\n    store->raw_chunks++;\n}',
                           '    chunk->raw = 0;\n    chunk->since_ns = now;\n    store->raw_chunks++;\n}'),
    # a region of noise tried again and again
    'noisy regions tried again': ('            region->raw_ns = now ? now : 1;\n', ''),
    # the background compressed the probe's own pages, which a touch
    # takes away: SIGSEGV in the compressor
    'the source compressed, not the copy': ('    cm_pack( copy, dst, compress, ctx, packed );',
                                            '    cm_pack( job->source, dst, compress, ctx, packed );'),
    # nothing copied under the lock: what is compressed is not the chunk
    'no copy under the lock': ('            memcpy( copy, job->source, CM_CHUNK );\n', '            (void)copy;\n'),
    # ---- what did not compress ----
    # 300 s, pressure or not
    'a hold of 300 s always': ('    policy->hold_ns = policy->u > 0 ? CM_INCOMPRESSIBLE_SHORT_NS : CM_INCOMPRESSIBLE_NS;',
                               '    policy->hold_ns = CM_INCOMPRESSIBLE_NS;'),
    # noise tried over and over with nothing to gain
    'a short hold without pressure': ('    policy->hold_ns = policy->u > 0 ? CM_INCOMPRESSIBLE_SHORT_NS : CM_INCOMPRESSIBLE_NS;',
                                      '    policy->hold_ns = CM_INCOMPRESSIBLE_SHORT_NS;'),
    # a hold set without pressure runs on as long when it comes
    'the hold of when it was set': ('    if (chunk->raw) return !cm_held( store, chunk->since_ns, now );',
                                    '    if (chunk->raw) return now >= chunk->since_ns + 0 * store->hold_ns + CM_INCOMPRESSIBLE_NS;'),
    # memory allocated again keeps the mark
    'the mark kept on allocation': ('    if (!size || addr + size < addr) return 0;\n    cm_unhold_regions( store, addr, size );',
                                    '    if (size) return 0;\n    cm_unhold_regions( store, addr, size );'),
    'the region kept on allocation': ('    cm_unhold_regions( store, addr, size );\n    while (chunk', '    while (chunk'),
    # a region freed is still left alone
    'the region kept when freed': ('    cm_unhold_regions( store, addr, size );\n    if (!size || end < addr || !store->records) return 0;',
                                   '    if (!size || end < addr || !store->records) return 0;'),
    # what did not compress counted as saving nothing, s_est to 0
    's_est by what did not compress': ('    if (raw) return;\n', '    if (raw) saved = 0;\n'),
    # the budget blind to what does not compress
    'the raw share not in the budget': ('    return saved * (1 - raw);', '    return saved + 0 * raw;'),
    # nothing compresses: tried ever faster, for nothing
    'the raw share without a cap': ('    double raw = policy->raw_share < CM_RAW_SHARE_MAX ? policy->raw_share : CM_RAW_SHARE_MAX;',
                                    '    double raw = policy->raw_share;'),
    # the count of chunks held goes wrong
    'held chunks miscounted': ('    if (chunk->state == CM_KEEP && chunk->raw) store->raw_chunks--;\n    rb_remove(', '    rb_remove('),
    # no room anywhere, and segments half empty stay so
    'no move in place': ('            cm_shift_segment( store, best );\n            break;', '            break;'),
    'move in place with memcpy': ('if (chunk->offset != at) memmove(', 'if (chunk->offset != at) memcpy('),
    'move in place leaves the offset': ('        chunk->offset = at;\n        at += cm_slot', '        at += cm_slot'),
    'moved segment never opened': ('        store->open = (int)index;\n    }\n    return gained;', '    }\n    return gained;'),
    'move in place with the switch off': ('if (store->no_shift || !seg->base', 'if (!seg->base'),
    # the old expiry walked from the first record to the cursor every round
    'expiry from the first record': ('    struct cm_chunk *start = cm_first_from( store, *cursor );\n'
                                     '    struct rb_entry *entry = start ? &start->entry : NULL;\n',
                                     '    struct rb_entry *entry = rb_head( store->chunks.root );\n\n'
                                     '    while (entry && RB_ENTRY_VALUE( entry, struct cm_chunk, entry )->addr < *cursor) '
                                     'entry = rb_next( entry );\n'),
    # a lookup for every 64 KB of a range let go
    'forget looks up every chunk': ('    for (chunk = cm_first_from( store, cm_chunk_addr( addr ) ); chunk && chunk->addr < end; chunk = next)\n',
                                    '    { uintptr_t a; for (a = cm_chunk_addr( addr ); a < end; a += CM_CHUNK) '
                                    '(void)cm_find( store, a ); }\n'
                                    '    for (chunk = cm_first_from( store, cm_chunk_addr( addr ) ); chunk && chunk->addr < end; chunk = next)\n'),
    # ... and one that starts past the chunk its first page is in
    'forget skips the chunk it starts in': ('cm_first_from( store, cm_chunk_addr( addr ) ); chunk && chunk->addr < end;',
                                            'cm_first_from( store, addr ); chunk && chunk->addr < end;'),
    # the early rules all together: the loading screen's pictures never compressed
    "early holds": [('    policy->hold_ns = policy->u > 0 ? CM_INCOMPRESSIBLE_SHORT_NS : CM_INCOMPRESSIBLE_NS;',
                     '    policy->hold_ns = CM_INCOMPRESSIBLE_NS;'),
                    ('    if (!size || addr + size < addr) return 0;\n    cm_unhold_regions( store, addr, size );',
                     '    if (size) return 0;\n    cm_unhold_regions( store, addr, size );'),
                    ('    cm_unhold_regions( store, addr, size );\n    if (!size || end < addr || !store->records) return 0;',
                     '    if (!size || end < addr || !store->records) return 0;')],
}
for name, result in each(mutants.items(), lambda name, change: run(
        name.replace(' ', '-').replace("'", ''), mutate(header, name, change), 60000)):
    assert result.returncode != 0, f'mutant survived: {name}'
    if name == "early holds":
        assert 'hold: under pressure, raw data then pictures in one region: 0 of 32' in result.stdout, result.stdout
        print("early holds: raw data then pictures in one region under pressure: 0 of 32 chunks compressed (red)")
    print(f'mutant fails as it should: {name}')


# ---- the wiring ----

horizon = (unix / 'horizon.c').read_text()
virtual = (unix / 'virtual.c').read_text()
heap_c = (root / 'dlls/ntdll/heap.c').read_text()
source_dir = root / 'horizon-wine/source'
runtime = (source_dir / 'runtime.c').read_text()
settings_h = (source_dir / 'launcher_settings.h').read_text()
launcher = (source_dir / 'launcher.c').read_text()
native = (source_dir / 'file_pages_native.c').read_text()
zstd_c = (source_dir / 'cmem_zstd.c').read_text()
cmake = (root / 'horizon-wine/CMakeLists.txt').read_text()
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()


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


def first_statement(body):
    body = body[body.index('{') + 1:].lstrip()
    while body.startswith(('const ', 'char ', 'size_t ', 'u64 ', 'uint64_t ', 'struct ', 'BOOL ')):
        body = body[body.index(';') + 1:].lstrip()
    return body


def wiring_error(t):
    try:
        return wiring_error_of(t)
    except ValueError as error:  # a line the checks look for is gone
        return f'missing: {error}'


def wiring_error_of(t):
    h, v, rt, st, la = t['horizon'], t['virtual'], t['runtime'], t['settings'], t['launcher']
    # the helper unpacks outside mapping_mutex with a context of its own;
    # an earlier build shared the one the locked unpacks use and corrupted it
    repack = function(h, 'static BOOL cmem_repack_one(')
    if 'wine_nx_cmem_decompress_helper( cmem_helper_copy, CM_CHUNK, cmem_repack_in, job.length )' not in repack or \
            'wine_nx_cmem_decompress(' in repack:
        return 'the helper unpacks with the shared context'
    # a chunk written without a fault after its copy is not packed
    end = function(h, 'static size_t cmem_job_end_locked(')
    if 'else if (cmem_written_behind_locked( job, packed ))' not in end or \
            end.index('cmem_written_behind_locked( job, packed )') > end.index('cm_store_packed('):
        return 'a chunk written behind compression packed anyway'
    behind = function(h, 'static BOOL cmem_written_behind_locked(')
    if 'changed = fp_xxh64( job->source, CM_CHUNK ) != packed->check;' not in behind or             'if (++cmem_behind_turn % CMEM_BEHIND_EVERY) return FALSE;' not in behind:
        return 'the written-behind check reads the copy, not the pages'
    # the three checks under the lock, on and cheap -- one
    # chunk in 16 written behind (an earlier build hashed every one), one probe in 64
    # fingerprinted, one raw chunk in 512 compressed whole
    for name, low, high in (('CMEM_BEHIND_EVERY', 16, 16), ('CMEM_PROBE_CHECK_EVERY', 16, 256),
                            ('CMEM_RAW_VERIFY_EVERY', 256, 4096)):
        found = re.search(r'#define ' + name + r' (\d+)\b', h)
        if not found or not low <= int(found.group(1)) <= high:
            return name + ' off or too dear'
    # a permission fault in map_code_memory_range's window is taken again
    handler = function(h, 'void __libnx_exception_handler(')
    closed = function(h, 'static BOOL horizon_permission_fault_closed(')
    if 'if (horizon_permission_fault_closed( ctx->far.x, ctx->esr )) horizon_resume_exception( ctx );' not in handler or \
            '(info.perm & needed) != needed) return FALSE;' not in closed or \
            '!mapping->fp_freed' not in closed:
        return 'a permission fault on a chunk being mapped back reaches the program'
    # compaction short of memory -- in the reclaim path first, and in
    # the round under pressure, several segments up to three quarters full
    reclaim = function(h, 'static size_t cmem_reclaim_locked(')
    if 'freed = cmem_compact_locked( size, TRUE );' not in reclaim or \
            reclaim.index('freed = cmem_compact_locked( size, TRUE );') > reclaim.index('cmem_pack_locked('):
        return 'no compaction before an allocation is refused'
    if 'freed += cmem_compact_locked( 0, cmem_policy.u >= CM_RUSH_U || cmem_policy.assist );' not in function(h, 'static BOOL cmem_round(') or \
            'size_t max_live = short_of_memory ? CM_COMPACT_LIVE_SHORT : CM_SEGMENT / 2;' not in function(h, 'static size_t cmem_compact_locked('):
        return 'compaction not stepped up short of memory'
    # a segment moved down in place goes on to the next one;
    # the switch reaches the store; the pace counts segments, not the bytes in them
    compact = function(h, 'static size_t cmem_compact_locked(')
    if 'if (released) freed += CM_SEGMENT;\n        else if (cmem->st.shifts == shifts) break;' not in compact:
        return 'compaction stops after a move in place'
    if 'cmem->no_shift = wine_nx_cmem_no_shift;' not in function(h, 'int horizon_cmem_configure(') or \
            '"%.*sno-cmem-shift.txt"' not in rt or \
            'wine_nx_cmem_no_shift = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );' not in rt or \
            rt.index('"%.*sno-cmem-shift.txt"') > rt.index('horizon_cmem_configure( runtime_compress_memory'):
        return 'no-cmem-shift.txt ignored'
    if 'cm_pace( &cmem_policy, cmem_profile.free, heap, cmem_saved_locked(), &feedback, now );' not in \
            function(h, 'static BOOL cmem_sample_locked(') or \
            'return cmem->out_bytes > cmem->segment_bytes ? cmem->out_bytes - cmem->segment_bytes : 0;' not in \
            function(h, 'static unsigned long long cmem_saved_locked('):
        return 'the pace counts compressed bytes, not segments'
    # Before the game starts nothing runs: one word tested, first.
    if not first_statement(function(h, 'static void cmem_mark(')).startswith(
            'if (!__atomic_load_n( &cmem_on, __ATOMIC_RELAXED ) || !size) return;'):
        return 'marks taken before the game starts'
    if not first_statement(function(h, 'void horizon_cmem_exclude(')).startswith(
            'if (!__atomic_load_n( &cmem_on, __ATOMIC_RELAXED ) || !size) return;'):
        return 'exclusions made before the game starts'
    if not first_statement(function(h, 'static void cmem_pressure_locked(')).startswith(
            'if (!cmem_active() || page_out_refilling) return;'):
        return 'the allocation path looks before the game starts'
    # The switch first; a thrash pause stops packing after the compaction.
    if not first_statement(function(h, 'static size_t cmem_reclaim_locked(')).startswith(
            'if (!cmem_active()) return 0;') or             'if (page_out_refilling) return freed;' not in function(h, 'static size_t cmem_reclaim_locked(') or \
            'if (freed >= size || cmem_paused( now ))' not in function(h, 'static size_t cmem_reclaim_locked('):
        return 'compression without the switch'
    # a chunk is sampled while mapped, before it is taken out, and
    # a run stays inside one 2 MB window of its destination and its source.
    probe = function(h, 'static size_t cmem_probe_locked(')
    if 'int sample = cmem_sample_raw_locked( run );' not in probe or 'if (!sample) continue;' not in probe or \
            'cm_note_raw( cmem, run, now );' not in probe or \
            'cm_pace_packed( &cmem_policy, 0, TRUE );' not in probe or \
            'if (cm_region_of( cmem, at )->raw_ns) cmem_profile.skip_reg_raw++;' not in probe or \
            'else cmem_profile.skip_reg_hot++;' not in probe or \
            probe.index('cmem_sample_raw_locked( run )') > probe.index('cmem_take_out_locked('):
        return 'taken out before the sample'
    if '#define CMEM_SYSRES_STOP_PCT  80' not in h:
        return 'sysres stop threshold wrong'
    if 'limit = at + CM_CHUNK <= map_end ? cmem_window_end( mapping, at ) : at;' not in probe or \
            'run < limit' not in probe:
        return 'a run across 2 MB windows'
    if 'cmem_cursor = raw ? at + CM_CHUNK : map_end;' not in probe:
        return 'a first chunk raw skips its mapping'
    if 'raw = cm_entropy_raw( (const void *)addr );' not in function(h, 'static int cmem_sample_raw_locked('):
        return 'the sample read from the source'
    # a helper compresses under pressure only, with a context of its
    # own, outside every lock; nothing waits after the probe in a rush
    helper = function(h, 'static void cmem_helper(')
    if 'busy = cmem_policy.background && (cmem_policy.rush || cmem_policy.u >= CMEM_HELPER_U) && !cmem_paused( now );' not in helper or \
            '(void *)(uintptr_t)(CMEM_HELPER | fast), &packed );' not in helper or \
            helper.index('pthread_mutex_unlock( &mapping_mutex );') > helper.index('cm_job_pack('):
        return 'the helper out of its bounds'
    if '&& !cmem_policy.assist && cmem_policy.u < CM_RUSH_U &&' not in function(h, 'static BOOL cmem_paused('):
        return 'the thrash pause under pressure, or none in a learned rush'
    # what the game had unpacked is left a minute, rush or not,
    # but goes again as before when memory runs out now; packed again only
    # short of memory; the log says paused only for a pause that holds.
    if 'cmem->acute = cmem_policy.assist || cmem_profile.free < CM_DIRECT_BELOW;' not in \
            function(h, 'static BOOL cmem_sample_locked('):
        return 'unpacked chunks kept a minute even when memory runs out'
    reclaim = function(h, 'static size_t cmem_reclaim_locked(')
    if '    cmem->acute = 1;\n' not in reclaim or '    cmem->acute = acute;\n' not in reclaim or \
            reclaim.index('cmem->acute = 1;') > reclaim.index('cmem_pack_locked('):
        return 'a thread out of memory spares what was unpacked'
    # learning from growth only leaves rush off on a plateau; a
    # thread out of memory takes what a rush would, and puts rush back after.
    if '    cmem->rush = 1;\n' not in reclaim or '    cmem->rush = rush;\n' not in reclaim or \
            reclaim.index('cmem->rush = 1;') > reclaim.index('cmem_pack_locked('):
        return 'a thread out of memory waits for a rush'
    if 'cmem_policy.background && cmem_policy.u >= CM_RUSH_U &&' not in function(h, 'static BOOL cmem_repack_one('):
        return 'packed again without want of memory'
    if 'paused = cmem_paused( now );' not in function(h, 'int horizon_cmem_report('):
        return 'the log says paused for a pause that does not hold'
    if 'return cmem_fast_ok && (cmem_policy.rush || cmem_policy.assist) ? CMEM_FAST : 0;' not in function(h, 'static int cmem_fast_locked(') or 'cmem_fast_ok = fast && !wine_nx_cmem_decompress(' not in function(h, 'static int cmem_bench(') or             'fast = cmem_fast_locked();' not in helper or 'fast = cmem_fast_locked();' not in function(h, 'static BOOL cmem_round('):
        return 'the fast level not where it is wanted'
    conf_helper = function(h, 'int horizon_cmem_configure(')
    if 'cmem_helper, NULL, NULL, 0x10000, 0x3f, 3 ) )' not in conf_helper or             conf_helper.index('0x3f, 3 ) )') > conf_helper.index('cmem_helper, NULL, NULL, 0x10000, 0x3b, 2 ) )'):
        return 'the helper not on core 3, or no way back to core 2'
    if 'return cmem_policy.assist ? 0 : cmem_policy.rush ? CM_PACK_RUSH_NS : cmem_policy.min_age_ns;' not in \
            function(h, 'static uint64_t cmem_pack_age(') or \
            'cm_job_take( cmem, now, cmem_pack_age(),' not in function(h, 'static BOOL cmem_round(') or \
            'cm_job_take( cmem, now, cmem_pack_age(), cmem_job_begin, NULL, &job, cmem_helper_copy )' not in helper or \
            'cm_job_pack( &job, cmem_helper_copy, ' not in helper:
        return 'packed without the wait outside a rush'
    # the old probe had 4 ms a round whatever the pressure
    if 'start + armNsToTicks( cmem_probe_ns() )' not in function(h, 'static BOOL cmem_round(') or \
            'return CMEM_PROBE_NS + (u64)((CMEM_PROBE_MAX_NS - CMEM_PROBE_NS) * u);' not in \
            function(h, 'static u64 cmem_probe_ns('):
        return 'the probe as short under pressure'
    conf = function(h, 'int horizon_cmem_configure(')
    arm ='    if (on)\n    {\n        __atomic_store_n( &cmem_on, 1, __ATOMIC_RELEASE );\n' \
          '        __atomic_store_n( &horizon_file_pages_armed, 1, __ATOMIC_RELEASE );'
    if arm not in conf or conf.count('__atomic_store_n(') != 2 or 'if (why) on = 0;' not in conf or \
            conf.index('if (why) on = 0;') > conf.index(arm):
        return 'armed without the switch on'
    if conf.index('if (on && !why)') > conf.index('threadCreate( &cmem_thread') or h.count('threadCreate(') != 3:
        return 'the thread made without the switch on'
    if 'calloc( 1, sizeof(*cmem) )' not in conf or conf.index('    if (on && (!wine_nx_cmem_init') > \
            conf.index('calloc( 1, sizeof(*cmem) )'):
        return 'the store made with the switch off'
    create = function(h, 'static struct horizon_backing *create_backing_locked(')
    branch = create[create.index('if (file_pages_active() || cmem_active())'):]
    if 'cmem_pressure_locked( size );' not in branch or create.count('cmem_') != \
            branch.count('cmem_'):
        return 'compression outside its branch in create_backing_locked'
    # The switch: the setting, the file, the launcher.
    if 'runtime_compress_memory = horizon_cmem_configure( runtime_compress_memory, line, sizeof(line) );' not in rt:
        return 'the runtime ignores its switch'
    if 'runtime_compress_memory = settings.compress_memory;' not in rt or \
            '"%.*sno-compress-memory.txt"' not in rt or \
            '!access( marker, F_OK )) runtime_compress_memory = 0;' not in rt:
        return 'the game\'s setting or file ignored'
    if 'settings->compress_memory = launcher_setting_state( kv, "compress-memory" ) != 0;' not in st or \
            'launcher_kv_set( kv, "compress-memory", settings->compress_memory ? NULL : "0" )' not in st:
        return 'the setting not kept'
    if 'p->settings.compress_memory = 1;' not in la or 'ADD_ROW( ROW_COMPRESS_MEMORY, SECTION_EMULATION, "Compress cold memory",' not in la \
            or 'p->settings.compress_memory = action == UI_ACTION_RESET ? 1 : !p->settings.compress_memory;' not in la:
        return 'no switch in the game\'s settings'
    # Only the program's own memory: never a stack, a TEB, a guard page.
    usable = function(h, 'static BOOL cmem_usable(')
    for need in ('if ((mapping->page_out_flags & (PAGE_OUT_PROGRAM | PAGE_OUT_KEEP)) != PAGE_OUT_PROGRAM) return FALSE;',
                 'mapping->reservation', 'mapping->section', 'mapping->fp_freed', '!(mapping->prot & PROT_READ)',
                 '(mapping->prot & PROT_EXEC)', 'backing->fd != -1', 'backing->write_back'):
        if need not in usable:
            return 'compresses what is not the program\'s heap: ' + need
    if 'horizon_cmem_track(' in function(v, 'NTSTATUS virtual_alloc_thread_stack(') or \
            'horizon_cmem_exclude_stack( view->base, view->size );' not in function(v, 'NTSTATUS virtual_alloc_thread_stack('):
        return 'a thread\'s stack may be compressed'
    if 'horizon_cmem_exclude_stack( teb_block, 32 * teb_block_size );' not in function(v, 'NTSTATUS virtual_alloc_teb('):
        return 'a TEB may be compressed'
    # what never compresses, by source, for [MEMDETAIL]; kept all the same
    for head, kind in (('void horizon_cmem_exclude_stack(', 'PAGE_OUT_KEEP_STACK'),
                       ('void horizon_cmem_exclude_device(', 'PAGE_OUT_KEEP_DEVICE')):
        body = function(h, head)
        if not first_statement(body).startswith('if (!__atomic_load_n( &cmem_on, __ATOMIC_RELAXED ) || !size) return;') or \
                'cmem_mark( addr, size, PAGE_OUT_KEEP | ' + kind + ' );' not in body:
            return 'kept memory not said where from: ' + head
    if v.count('horizon_cmem_exclude_stack(') != 6:   # the declaration and five stacks and TEBs
        return 'a stack or TEB not said to be one'
    memmap = function(h, 'int horizon_memory_map_report(')
    if 'if (mapping->page_out_flags & PAGE_OUT_KEEP_DEVICE) keep_device += bytes;' not in memmap or \
            'else if (mapping->page_out_flags & PAGE_OUT_KEEP_STACK) keep_stack += bytes;' not in memmap or \
            '__atomic_store_n( &horizon_memory_detail_ready, 1, __ATOMIC_RELEASE );' not in memmap:
        return '[MEMDETAIL] not made with [MEMMAP]'
    if 'if (horizon_memory_detail_report && horizon_memory_detail_report( map, sizeof(map) ))' not in rt:
        return '[MEMDETAIL] never written'
    verify = function(h, 'static void cmem_raw_verify_locked(')
    if 'cmem_raw_bucket_tested[bucket]++;' not in verify or 'cmem_raw_bucket_fit[bucket]++;' not in verify or \
            not (verify.index('cmem_program_read( 1, &escape );') < verify.index('bits = cm_entropy_bits(') <
                 verify.index('cmem_program_read( -1, NULL );\n    cmem_raw_tested++;')):
        return 'the raw verify not counted by entropy'
    unhandled = h[h.index('unhandled_exception:'):]
    unhandled = unhandled[:unhandled.index('wine_nx_native_crash( (unsigned)status')]
    if 'horizon_trace_history( "far", ctx->far.x );' not in unhandled or \
            'horizon_trace_history( "sp", ctx->sp.x );' not in unhandled:
        return 'a fatal fault without what compression did there'
    if '__atomic_add_fetch( &horizon_locked_read_gave_up, 1, __ATOMIC_RELAXED );' not in \
            function(h, 'static BOOL horizon_locked_read_fault('):
        return 'probe reads given up not counted'
    if v.count('horizon_cmem_track( base, size );') != 1:
        return 'memory marked as the program\'s elsewhere'
    alloc = function(v, 'static NTSTATUS allocate_virtual_memory(')
    track = alloc[alloc.index('#elif defined(__SWITCH__)'):alloc.index('horizon_cmem_track( base, size );')]
    for need in ('(type & (MEM_RESERVE | MEM_COMMIT))', '!(type & MEM_WRITE_WATCH)', 'is_view_valloc( view )',
                 'VPROT_GUARD', '(PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE)', 'MEM_EXTENDED_PARAMETER_EC_CODE'):
        if need not in track:
            return 'tracked without ' + need
    # Both a reservation and a commit reach the mark: the Wine heap reserves
    # its regions and commits them in two calls (heap.c, allocate_region).
    if alloc.index('/* commit the pages */') > alloc.index('horizon_cmem_track( base, size );'):
        return 'the mark only on a reservation'
    # Nothing above the mark: the worker sleeps until the policy says so.
    pressure = function(h, 'static void cmem_pressure_locked(')
    if 'if (cmem_sample_locked( heap, now )) cmem_wake_worker();' not in pressure or \
            pressure.count('cmem_wake_worker()') != 1:
        return 'the background woken above the mark'
    if pressure.index('if (!cmem_policy.assist || cmem_paused( now )) return;') > \
            pressure.index('cmem_reclaim_locked('):
        return 'the allocating thread compresses without a rush'
    worker = function(h, 'static void cmem_worker(')
    if 'while (!cmem_wake) condvarWait( &cmem_wake_cv, &cmem_wake_lock );' not in worker:
        return 'the background works without being woken'
    if '#define CMEM_IDLE_RUSH_NS     500000000ull' not in h:
        return 'rush idle cap constant wrong'
    rnd = function(h, 'static BOOL cmem_round(')
    if 'budget = background && !cmem_paused( now ) ? cmem_policy.budget : 0;' not in rnd or \
            rnd.index('    if (budget)\n') > rnd.index('cmem_probe_locked(') or 'CMEM_ROUND_JOBS' in rnd or \
            'waiting = cmem->probed_bytes != 0;' not in rnd or \
            'idle_max = cmem_policy.rush ? CMEM_IDLE_RUSH_NS : CMEM_IDLE_MAX_NS;' not in rnd or \
            'if (done || probed || waiting) cmem_idle_ns = 0;' not in rnd or \
            '((starved || !done) && (probed || waiting))' not in rnd or \
            'min( 2 * cmem_idle_ns, idle_max )' not in rnd:
        return 'cmem_round must keep a short sleep while probed chunks age and cap idle sleep at 500 ms in a rush'
    # What is compressed outside the lock is the copy made under it.
    if 'cm_job_take( cmem, now, cmem_pack_age(), cmem_job_begin, NULL, &job, cmem_background_copy )' not in rnd or \
            'cm_job_pack( &job, cmem_background_copy, ' not in rnd or 'cm_pack(' in rnd or \
            rnd.index('cm_job_take(') > rnd.index('pthread_mutex_unlock( &mapping_mutex );\n        tick') or \
            rnd.index('pthread_mutex_unlock( &mapping_mutex );\n        tick') > rnd.index('cm_job_pack('):
        return 'the background compresses a chunk\'s own pages outside the lock'
    if 'cm_job_pack( &job, cmem_direct_copy, ' not in function(h, 'static int cmem_pack_locked('):
        return 'the allocating thread compresses a chunk\'s own pages'
    # A range coming back never compresses anything, and may have the reserve.
    refill = function(h, 'static int page_out_refill_locked(')
    if not (refill.index('page_out_refilling++;') < refill.index('create_backing_locked(') <
            refill.index('page_out_refilling--;')):
        return 'a range coming back compresses others'
    if 'if (!cmem_active() || !page_out_refilling || size > CM_CHUNK || !cmem_reserve_count) return NULL;' not in \
            function(h, 'static void *cmem_reserve_take_locked('):
        return 'the reserve taken by anyone'
    # The way back, by kind; and memory used without a fault comes back first.
    back = function(h, 'static int page_out_restore_locked(')
    if 'int ret = cmem_put_back_locked( mapping, start, size, TRUE );' not in back or \
            'case PAGE_OUT_STORE: return cmem_restore_locked( mapping, start, size );' not in back:
        return 'a compressed range has no way back'
    if 'if (cmem_active() && horizon_file_pages_resident( buffer, size )) return;' not in \
            function(h, 'void horizon_file_pages_prepare_read('):
        return 'a read lands in a compressed range'
    if 'return file_pages_active() || cmem_active();' not in function(h, 'int horizon_file_pages_enabled('):
        return 'memory lent to a device not kept'
    excl = function(h, 'int horizon_file_pages_exclude(')
    if excl.index('    horizon_cmem_exclude_device( addr, size );') > excl.index('horizon_file_pages_resident( addr, size )'):
        return 'kept only after it came back'
    if 'cmem_forget_locked( addr, size );' not in function(h, 'static int unmap_range_locked('):
        return 'a decommitted range comes back compressed'
    # What did not compress: tried again at once where the program allocates
    # (a mark put off in the ring too: it is applied by cmem_mark_locked),
    # held as the pace says, and counted apart from what compressing saves.
    mark = function(h, 'static void cmem_mark_locked(')
    if not mark[mark.index('{') + 1:].split(';', 1)[1].lstrip().startswith(
            'if (flag & PAGE_OUT_PROGRAM) cmem_unhold_locked( cursor, end - cursor );'):
        return 'memory allocated again keeps what did not compress there'
    if 'cmem_mark_locked( (char *)mark->addr, (char *)mark->addr + mark->size, mark->flag );' not in \
            function(h, 'static void page_out_drain_marks_locked(') or \
            'cmem_mark_locked( cursor, cursor + size, flag );' not in function(h, 'static void cmem_mark('):
        return 'a mark not made through cmem_mark_locked'
    if 'if (cmem) cm_unhold( cmem, (uintptr_t)addr, size );' not in function(h, 'static void cmem_unhold_locked('):
        return 'nothing let go'
    if 'cmem->hold_ns = cmem_policy.hold_ns;' not in function(h, 'static BOOL cmem_sample_locked('):
        return 'the hold not set by the pace'
    end = function(h, 'static size_t cmem_job_end_locked(')
    if 'cm_pace_packed( &cmem_policy, 0, 1 );' not in end or \
            'packed->kind == CM_PACK_DATA ? CM_CHUNK - packed->length : CM_CHUNK, 0 );' not in end:
        return 'what did not compress counted as saving nothing'
    if '*saved_pct = (unsigned int)(cm_saved_share( &cmem_policy ) * 100 + 0.5);' not in function(h, 'int horizon_cmem_memory('):
        return 'the next run learns what compressing saves, not what trying does'
    # a mark counted before it can be applied
    defer = function(h, 'static void page_out_defer_mark(')
    if defer.index('__atomic_add_fetch( &page_out_marks_pending, 1, __ATOMIC_RELEASE );') > \
            defer.index('__atomic_store_n( &page_out_marks[i].state, 2, __ATOMIC_RELEASE );'):
        return 'a mark applied before it is counted'
    # a probe goes once round, not past where it began
    if 'if (wrapped && cmem_cursor >= origin) break;' not in function(h, 'static size_t cmem_probe_locked(') or \
            'if (wrapped && map_end > origin) map_end = origin;' not in function(h, 'static size_t cmem_probe_locked(') or \
            'uintptr_t origin = cmem_cursor;' not in function(h, 'static size_t cmem_probe_locked('):
        return 'a probe goes round twice'
    if 'cmem_reclaim_locked( min( size - trimmed + FILE_PAGES_CHUNK, FILE_PAGES_BATCH ), FALSE )' not in \
            function(h, 'size_t horizon_file_pages_native_reclaim('):
        return 'the runtime\'s heap probes while refused'
    # a probe's read of the program's memory under mapping_mutex
    # that faults (a file read into it: the kernel's for the call) waits for the
    # page instead of taking mapping_mutex again in the handler
    handler = function(h, 'void __libnx_exception_handler(')
    if 'if (horizon_locked_read_fault( ctx )) horizon_resume_exception( ctx );' not in handler or \
            handler.index('horizon_locked_read_fault( ctx )') > handler.index('horizon_commit_lazy_fault( ctx->far.x'):
        return 'a probe read faulting under mapping_mutex takes it again'
    if 'if (!horizon_program_read_locked) return FALSE;' not in function(h, 'static BOOL horizon_locked_read_fault('):
        return 'every fault waits as a probe read'
    sample = function(h, 'static int cmem_sample_raw_locked(')
    if not (sample.index('cmem_program_read( 1, &escape );') < sample.index('cm_entropy_raw(') <
            sample.rindex('cmem_program_read( -1, NULL );')):
        return 'the probe sample read unmarked'
    verify = function(h, 'static void cmem_raw_verify_locked(')
    if not (verify.index('cmem_program_read( 1, &escape );') < verify.index('wine_nx_cmem_compress(') <
            verify.rindex('cmem_program_read( -1, NULL );')):
        return 'the raw verify read unmarked'
    # a chunk lent to IPC is not read; a page that
    # never comes back is given up where the read said, with a line
    if sample.index('if (!cmem_readable_locked( addr, CM_CHUNK )) return -1;') > sample.index('cm_entropy_raw('):
        return 'the sample reads a chunk lent to IPC'
    for body in (sample, verify):
        if 'if (setjmp( escape ))\n    {\n        cmem_program_read( -1, NULL );' not in body:
            return 'a read under mapping_mutex with nowhere to give up to'
    wait = function(h, 'static BOOL horizon_locked_read_fault(')
    if 'if (++horizon_program_read_waited < HORIZON_READ_GIVE_UP || !horizon_program_read_escape) return TRUE;' not in wait \
            or 'ctx->pc.x = (ULONG_PTR)longjmp;' not in wait or 'gave up after' not in wait:
        return 'a probe read waits for ever'
    # a fault's repeats counted per thread, not for the process
    for head in ('static BOOL horizon_fault_repeats(', 'static BOOL horizon_transient_page_fault('):
        if 'static __thread unsigned int repeats;' not in function(h, head):
            return 'repeats counted for the process: ' + head
    # what the handler writes on the way back puts the TLS back
    if 'horizon_fault_trace( buf );' not in handler[handler.index('if (horizon_transient_page_fault( ctx ))'):] or \
            'horizon_fault_trace( message );' not in function(h, 'static BOOL horizon_permission_fault_closed('):
        return 'a resumed fault writes through the TLS of the code it stopped'
    trace = function(h, 'static void horizon_fault_trace(')
    if not (trace.index('memcpy( saved, armGetTls()') < trace.index('wine_nx_runtime_trace( message );') <
            trace.index('memcpy( armGetTls(), saved')):
        return 'the TLS not put back'
    # a probed chunk fingerprinted out and checked back (cmem_probe_check_*)
    take = function(h, 'static size_t cmem_take_out_locked(')
    if take.index('cm_probe_note( cmem, (uintptr_t)start + at, now );') > \
            take.index('cmem_probe_check_out_locked( (uintptr_t)start + at, heap + at );'):
        return 'the probe fingerprinted before its record says probed'
    back = function(h, 'static int cmem_put_back_locked(')
    if back.index('cmem_probe_check_back_locked( at, heap + (at - (uintptr_t)start) );') > \
            back.index('map_code_memory_range( start, heap'):
        return 'a probed chunk checked after the program has it again'
    if 'horizon_count_fault_slot( ctx );' not in handler:
        return 'faults on threads FEX has not taken not counted'
    # a wild pointer in 0x70..-0x80.. away from the thread's sp gets its registers
    if 'far < ctx->sp.x + 0x100000ull &&\n        far + 0x4000000ull > ctx->sp.x)' not in \
            function(h, 'static void horizon_trace_fault_registers('):
        return 'every fault in 0x70..-0x80.. taken for a stack probe'
    # heap-check.txt turns Wine's heap checks on before the process heap is made
    peb = function(rt, 'static void runtime_init_peb_process(')
    if 'if (runtime_heap_check)' not in peb or 'peb->NtGlobalFlag |= (ULONG)runtime_heap_check;' not in peb:
        return 'the heap checks never set'
    # an empty heap-check.txt sets the three flags; a number in it, only
    # those of the three it names, and nothing else
    if '(FLG_HEAP_ENABLE_TAIL_CHECK | FLG_HEAP_ENABLE_FREE_CHECK | FLG_HEAP_VALIDATE_PARAMETERS)' not in rt or \
            'runtime_heap_check = RUNTIME_HEAP_CHECK_DEFAULT;' not in rt or \
            '!(flags & ~(unsigned long)RUNTIME_HEAP_CHECK_DEFAULT))' not in rt:
        return 'heap-check.txt sets other flags than the three'
    if "if (at[0] == '0' && (at[1] == 'x' || at[1] == 'X') &&" not in rt or 'if (!memcmp( at, "\\xef\\xbb\\xbf", 3 )) at += 3;' not in rt:
        return 'heap-check.txt read as decimal or with Notepad\'s mark'
    if 'runtime_heap_check = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );' not in rt or \
            rt.index('"%.*sheap-check.txt"') > rt.index('runtime_init_peb_process( teb, module, params );'):
        return 'heap-check.txt not read before the PEB is made'
    return None


texts = {'horizon': horizon, 'virtual': virtual, 'runtime': runtime, 'settings': settings_h, 'launcher': launcher}
assert wiring_error(texts) is None, wiring_error(texts)
wiring_mutants = {
    #
    'repack with the shared unpacker': ('horizon', 'wine_nx_cmem_decompress_helper( cmem_helper_copy, CM_CHUNK, cmem_repack_in, job.length )',
                                        'wine_nx_cmem_decompress( cmem_helper_copy, CM_CHUNK, cmem_repack_in, job.length )'),
    # compaction runs while a range comes back; no packing then
    'nothing while a range comes back': ('horizon', '    if (!cmem_active()) return 0;\n    /* Copying segments together',
                                         '    if (!cmem_active() || page_out_refilling) return 0;\n    /* Copying segments together'),
    'packing while a range comes back': ('horizon', '    if (page_out_refilling) return freed;\n', ''),
    # the trap on every chunk, and the checks off
    'trap on every chunk': ('horizon', '#define CMEM_BEHIND_EVERY 16', '#define CMEM_BEHIND_EVERY 1'),
    'trap off': ('horizon', '#define CMEM_BEHIND_EVERY 16', '#define CMEM_BEHIND_EVERY 1000'),
    'probe checks every fourth': ('horizon', '#define CMEM_PROBE_CHECK_EVERY 64', '#define CMEM_PROBE_CHECK_EVERY 4'),
    'raw verify every 128th': ('horizon', '#define CMEM_RAW_VERIFY_EVERY 512', '#define CMEM_RAW_VERIFY_EVERY 128'),
    'permission window to the program': ('horizon', '    if (horizon_permission_fault_closed( ctx->far.x, ctx->esr )) horizon_resume_exception( ctx );\n', ''),
    'permission fault resumed whatever the kernel says': ('horizon', '(info.perm & needed) != needed) return FALSE;', '0) return FALSE;'),
    #
    'written behind ignored': ('horizon', '        else if (cmem_written_behind_locked( job, packed ))' + chr(10) +
                               '            cmem_put_back_locked( mapping, (char *)job->addr, CM_CHUNK, TRUE );' + chr(10), ''),
    'written behind against the copy': ('horizon', 'changed = fp_xxh64( job->source, CM_CHUNK ) != packed->check;',
                                        'changed = 0 * fp_xxh64( job->source, CM_CHUNK ) != packed->check;'),
    #
    'stop after a move in place': ('horizon', '        else if (cmem->st.shifts == shifts) break;\n', '        else break;\n'),
    'shift switch not read': ('runtime', 'wine_nx_cmem_no_shift = length > 0 &&', 'wine_nx_cmem_no_shift = 0 && length > 0 &&'),
    'shift switch not passed': ('horizon', '        cmem->no_shift = wine_nx_cmem_no_shift;\n', ''),
    'saved as bytes in segments': ('horizon', 'cm_pace( &cmem_policy, cmem_profile.free, heap, cmem_saved_locked(),',
                                   'cm_pace( &cmem_policy, cmem_profile.free, heap, cmem->out_bytes - cmem->stored_bytes,'),
    'saved below zero': ('horizon', 'return cmem->out_bytes > cmem->segment_bytes ? cmem->out_bytes - cmem->segment_bytes : 0;',
                         'return cmem->out_bytes - cmem->segment_bytes;'),
    #
    'no compaction in the reclaim path': ('horizon', '    freed = cmem_compact_locked( size, TRUE );\n', '    freed = 0;\n'),
    'compaction in the round never short': ('horizon', 'freed += cmem_compact_locked( 0, cmem_policy.u >= CM_RUSH_U || cmem_policy.assist );',
                                            'freed += cmem_compact_locked( 0, FALSE );'),
    'the helper without pressure': ('horizon', 'busy = cmem_policy.background && (cmem_policy.rush || cmem_policy.u >= CMEM_HELPER_U) && !cmem_paused( now );',
                                    'busy = 1;'),
    'the helper on the background context': ('horizon', '(void *)(uintptr_t)(CMEM_HELPER | fast), &packed );',
                                             '(void *)(uintptr_t)(CMEM_BACKGROUND | fast), &packed );'),
    # the thrash pause under pressure, the fast level never, the helper off core 3
    'thrash pause under pressure': ('horizon', '&& !cmem_policy.assist && cmem_policy.u < CM_RUSH_U &&',
                                    '&& !cmem_policy.assist &&'),
    # no thrash pause in the rush learned from the start
    'no thrash pause in a learned rush': ('horizon', '&& !cmem_policy.assist && cmem_policy.u < CM_RUSH_U &&',
                                          '&& !cmem_policy.assist && !cmem_policy.rush &&'),
    'never the fast level': ('horizon', '    return cmem_fast_ok && (cmem_policy.rush || cmem_policy.assist) ? CMEM_FAST : 0;', '    return 0;'),
    'fast level unchecked': ('horizon', '        cmem_fast_ok = fast && !wine_nx_cmem_decompress(', '        cmem_fast_ok = 1 || !wine_nx_cmem_decompress('),
    'no way back to core 2': ('horizon', 'cmem_helper, NULL, NULL, 0x10000, 0x3b, 2 ) )', 'cmem_helper, NULL, NULL, 0x10000, 0x3b, 9 ) )'),
    'helper not on core 3': ('horizon', 'cmem_helper, NULL, NULL, 0x10000, 0x3f, 3 ) )', 'cmem_helper, NULL, NULL, 0x10000, 0x3b, 2 ) )'),
    'no wait even without a rush': ('horizon', 'return cmem_policy.assist ? 0 : cmem_policy.rush ? CM_PACK_RUSH_NS : cmem_policy.min_age_ns;', 'return 0;'),
    'full wait in a rush': ('horizon', 'cmem_policy.rush ? CM_PACK_RUSH_NS : cmem_policy.min_age_ns', 'cmem_policy.min_age_ns'),
    'presampled raw not in the pace': ('horizon', 'cm_pace_packed( &cmem_policy, 0, TRUE );', 'cm_pace_packed( &cmem_policy, 0, FALSE );'),
    'skipped regions not split': ('horizon', 'if (cm_region_of( cmem, at )->raw_ns) cmem_profile.skip_reg_raw++;', 'if (0) cmem_profile.skip_reg_raw++;'),
    'probed chunks left waiting for 2 s': ('horizon', 'waiting = cmem->probed_bytes != 0;', 'waiting = 0;'),
    'background sleeps 2 s in a rush': ('horizon', 'idle_max = cmem_policy.rush ? CMEM_IDLE_RUSH_NS : CMEM_IDLE_MAX_NS;',
                                        'idle_max = CMEM_IDLE_MAX_NS;'),
    'sysres stop below 80 %': ('horizon', '#define CMEM_SYSRES_STOP_PCT  80', '#define CMEM_SYSRES_STOP_PCT  70'),
    '4 ms probes under pressure': ('horizon', 'start + armNsToTicks( cmem_probe_ns() )',
                                        'start + armNsToTicks( CMEM_PROBE_NS )'),
    'probe time not by pressure': ('horizon', 'return CMEM_PROBE_NS + (u64)((CMEM_PROBE_MAX_NS - CMEM_PROBE_NS) * u);',
                                   'return CMEM_PROBE_NS;'),
    'taken out unsampled': ('horizon', 'int sample = cmem_sample_raw_locked( run );', 'int sample = 0;'),
    'runs across windows': ('horizon', 'run + CM_CHUNK <= map_end && run < limit &&', 'run + CM_CHUNK <= map_end &&'),
    'a raw first chunk skips the mapping': ('horizon', 'cmem_cursor = raw ? at + CM_CHUNK : map_end;', 'cmem_cursor = map_end;'),
    'compressed before the game starts': ('horizon', '    if (!cmem_active() || page_out_refilling) return;\n    if (!cmem_last_sample',
                                          '    if (page_out_refilling) return;\n    if (!cmem_last_sample'),
    'marked before the game starts': ('horizon', 'static void cmem_mark( const void *addr, size_t size, unsigned char flag )\n{\n'
                                      '    char *cursor;\n\n'
                                      '    if (!__atomic_load_n( &cmem_on, __ATOMIC_RELAXED ) || !size) return;',
                                      'static void cmem_mark( const void *addr, size_t size, unsigned char flag )\n{\n'
                                      '    char *cursor;\n\n'
                                      '    if (!size) return;'),
    'armed with the switch off': ('horizon', '    if (why) on = 0;\n', ''),
    'switch ignored': ('runtime', 'runtime_compress_memory = horizon_cmem_configure( runtime_compress_memory, line, sizeof(line) );',
                       'runtime_compress_memory = horizon_cmem_configure( 1, line, sizeof(line) );'),
    'marker file ignored': ('runtime', '!access( marker, F_OK )) runtime_compress_memory = 0;', '!access( marker, F_OK )) {}'),
    'setting not read': ('runtime', 'runtime_compress_memory = settings.compress_memory;', ''),
    'stack compressed': ('horizon', '    if ((mapping->page_out_flags & (PAGE_OUT_PROGRAM | PAGE_OUT_KEEP)) != PAGE_OUT_PROGRAM) return FALSE;\n',
                         '    if (mapping->page_out_flags & PAGE_OUT_KEEP) return FALSE;\n'),
    'thread stack tracked': ('virtual', '#elif defined(__SWITCH__)\n    horizon_cmem_exclude_stack( view->base, view->size );\n'
                             '#endif\n#ifdef VALGRIND_STACK_REGISTER',
                             '#elif defined(__SWITCH__)\n    horizon_cmem_track( view->base, view->size );\n'
                             '#endif\n#ifdef VALGRIND_STACK_REGISTER'),
    'guard pages tracked': ('virtual', "                           VPROT_PLACEHOLDER | VPROT_FREE_PLACEHOLDER | SEC_NOCACHE)) &&\n"
                            "        !(protect & (PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE)) &&\n"
                            "        !(attributes & MEM_EXTENDED_PARAMETER_EC_CODE))\n        horizon_cmem_track",
                            "                           VPROT_PLACEHOLDER | VPROT_FREE_PLACEHOLDER | SEC_NOCACHE)) &&\n"
                            "        !(attributes & MEM_EXTENDED_PARAMETER_EC_CODE))\n        horizon_cmem_track"),
    'works above the mark': ('horizon', '        if (cmem_sample_locked( heap, now )) cmem_wake_worker();',
                             '        cmem_sample_locked( heap, now );\n        cmem_wake_worker();'),
    'allocating thread without a rush': ('horizon', '    if (!cmem_policy.assist || cmem_paused( now )) return;\n', ''),
    'background probes above the mark': ('horizon', 'budget = background && !cmem_paused( now ) ? cmem_policy.budget : 0;',
                                         'budget = cmem_policy.budget;'),
    'restore compresses': ('horizon', '    page_out_refilling++;\n    backing = create_backing_locked(',
                           '    backing = create_backing_locked('),
    'reserve for anyone': ('horizon', '    if (!cmem_active() || !page_out_refilling || size > CM_CHUNK || !cmem_reserve_count) return NULL;',
                           '    if (!cmem_active() || size > CM_CHUNK || !cmem_reserve_count) return NULL;'),
    'read into a compressed range': ('horizon', '    if (cmem_active() && horizon_file_pages_resident( buffer, size )) return;\n', ''),
    'decommit keeps it': ('horizon', '    cmem_forget_locked( addr, size );\n', ''),
    'the background compresses the source': ('horizon', 'cm_job_pack( &job, cmem_background_copy, ',
                                             'cm_job_pack( &job, job.source, '),
    'allocation keeps the hold': ('horizon', '    if (flag & PAGE_OUT_PROGRAM) cmem_unhold_locked( cursor, end - cursor );\n', ''),
    'nothing let go': ('horizon', '    if (cmem) cm_unhold( cmem, (uintptr_t)addr, size );\n', ''),
    'the hold not from the pace': ('horizon', '    cmem->hold_ns = cmem_policy.hold_ns;\n', ''),
    #
    'acute never set': ('horizon', '    cmem->acute = cmem_policy.assist || cmem_profile.free < CM_DIRECT_BELOW;\n', ''),
    'a thread out of memory not acute': ('horizon', '    cmem->acute = 1;\n', ''),
    'a thread out of memory not in a rush': ('horizon', '    cmem->rush = 1;\n', ''),
    'packed again without want': ('horizon', 'cmem_policy.background && cmem_policy.u >= CM_RUSH_U &&\n            cm_can_accept',
                                  'cmem_policy.background &&\n            cm_can_accept'),
    'paused as noted': ('horizon', '        paused = cmem_paused( now );', '        paused = cm_paused( cmem, now );'),
    'raw counted as saving nothing': ('horizon', 'cm_pace_packed( &cmem_policy, 0, 1 );', 'cm_pace_packed( &cmem_policy, 0, 0 );'),
    'the next run learns s_est alone': ('horizon', '*saved_pct = (unsigned int)(cm_saved_share( &cmem_policy ) * 100 + 0.5);',
                                        '*saved_pct = (unsigned int)(cmem_policy.s_est * 100 + 0.5);'),
    'the next run learns the whole raw share': ('horizon', '*saved_pct = (unsigned int)(cm_saved_share( &cmem_policy ) * 100 + 0.5);',
                                                '*saved_pct = (unsigned int)(cmem_policy.s_est * (1 - cmem_policy.raw_share) * 100 + 0.5);'),
    #
    'mark applied before it is counted': ('horizon', '        __atomic_add_fetch( &page_out_marks_pending, 1, __ATOMIC_RELEASE );\n'
                                          '        __atomic_store_n( &page_out_marks[i].state, 2, __ATOMIC_RELEASE );\n',
                                          '        __atomic_store_n( &page_out_marks[i].state, 2, __ATOMIC_RELEASE );\n'
                                          '        __atomic_add_fetch( &page_out_marks_pending, 1, __ATOMIC_RELEASE );\n'),
    #
    'probe goes round twice': ('horizon', '        if (wrapped && cmem_cursor >= origin) break;\n', ''),
    #
    'probe read fault takes mapping_mutex again': ('horizon', '    if (horizon_locked_read_fault( ctx )) horizon_resume_exception( ctx );\n', ''),
    'every fault waits as a probe read': ('horizon', '    if (!horizon_program_read_locked) return FALSE;\n', ''),
    'probe sample unmarked': ('horizon', '    cmem_program_read( 1, &escape );\n    raw = cm_entropy_raw(', '    raw = cm_entropy_raw('),
    'raw verify unmarked': ('horizon', '    cmem_program_read( 1, &escape );\n    bits = cm_entropy_bits(', '    bits = cm_entropy_bits('),
    #
    'device memory kept as other': ('horizon', '    horizon_cmem_exclude_device( addr, size );\n', '    horizon_cmem_exclude( addr, size );\n'),
    'a stack kept as other': ('virtual', '            horizon_cmem_exclude_stack( teb_block, 32 * teb_block_size );',
                              '            horizon_cmem_exclude( teb_block, 32 * teb_block_size );'),
    'stack kept without its kind': ('horizon', 'cmem_mark( addr, size, PAGE_OUT_KEEP | PAGE_OUT_KEEP_STACK );',
                                    'cmem_mark( addr, size, PAGE_OUT_KEEP );'),
    'keep by source not counted': ('horizon', '            if (mapping->page_out_flags & PAGE_OUT_KEEP_DEVICE) keep_device += bytes;\n', ''),
    'raw verify not by entropy': ('horizon', '    cmem_raw_bucket_fit[bucket]++;', ''),
    'the detail never written': ('runtime', '                if (horizon_memory_detail_report && horizon_memory_detail_report( map, sizeof(map) ))\n'
                                 '                    log_line( "%s", map );\n', ''),
    'no history of the stack at a fatal fault': ('horizon', '        horizon_trace_history( "sp", ctx->sp.x );\n', ''),
    'given up uncounted': ('horizon', '    __atomic_add_fetch( &horizon_locked_read_gave_up, 1, __ATOMIC_RELAXED );\n', ''),
    #
    'sample reads a chunk lent to IPC': ('horizon', '    if (!cmem_readable_locked( addr, CM_CHUNK )) return -1;\n', ''),
    'probe read waits for ever': ('horizon', 'if (++horizon_program_read_waited < HORIZON_READ_GIVE_UP || !horizon_program_read_escape) return TRUE;',
                                  'return TRUE;'),
    'repeats for the process': ('horizon', '    static __thread unsigned long long last_page;\n    static __thread unsigned int repeats;',
                                '    static unsigned long long last_page;\n    static unsigned int repeats;'),
    'transient repeats for the process': ('horizon', '    static __thread u64 last_address;\n    static __thread unsigned int repeats;',
                                          '    static u64 last_address;\n    static unsigned int repeats;'),
    'permission line through the stopped TLS': ('horizon', '        horizon_fault_trace( message );\n    }\n    return TRUE;',
                                                '        wine_nx_runtime_trace( message );\n    }\n    return TRUE;'),
    'TLS not put back': ('horizon', '    wine_nx_runtime_trace( message );\n    memcpy( armGetTls(), saved, sizeof(saved) );',
                         '    wine_nx_runtime_trace( message );'),
    'probe checked after the program has it': ('horizon',
        '            cmem_probe_check_back_locked( at, heap + (at - (uintptr_t)start) );\n    if (map_code_memory_range( start, heap, size, piece->prot, ENOMEM ))\n    {\n        cmem_profile.remap_failed++;\n        return -1;\n    }\n',
        '    if (map_code_memory_range( start, heap, size, piece->prot, ENOMEM ))\n    {\n        cmem_profile.remap_failed++;\n        return -1;\n    }\n            cmem_probe_check_back_locked( at, heap + (at - (uintptr_t)start) );\n'),
    'slot faults not counted': ('horizon', '    horizon_count_fault_slot( ctx );\n', ''),
    #
    'the whole range taken for stack probes': ('horizon', ' && far < ctx->sp.x + 0x100000ull &&\n        far + 0x4000000ull > ctx->sp.x)',
                                                     ')'),
    'heap checks never set': ('runtime', '    if (runtime_heap_check)\n    {\n        peb->NtGlobalFlag |=',
                              '    if (0)\n    {\n        peb->NtGlobalFlag |='),
    'heap-check.txt ignored': ('runtime', 'runtime_heap_check = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );',
                               'runtime_heap_check = 0;'),
    'heap-check.txt read without 0x': ('runtime', "if (at[0] == '0' && (at[1] == 'x' || at[1] == 'X') &&", 'if (('),
    'any flags taken from heap-check.txt': ('runtime', '                        !(flags & ~(unsigned long)RUNTIME_HEAP_CHECK_DEFAULT))\n',
                                            '                        1)\n'),
}
for name, (key, old, new) in wiring_mutants.items():
    assert texts[key].count(old) == 1, name
    mutated = dict(texts)
    mutated[key] = texts[key].replace(old, new)
    assert wiring_error(mutated) is not None, 'mutant survived: ' + name
print('compressed memory wired: nothing before the game, the switch obeyed, only the heap, nothing above the mark '
      '(%d mutants caught)' % len(wiring_mutants))

# The Wine heap reserves a large block's region and commits it in two calls.
region = function(heap_c, 'static void *allocate_region(')
assert region.index('MEM_RESERVE') < region.index('MEM_COMMIT')
assert 'allocate_region( heap, flags, &total_size, &total_size )' in function(heap_c, 'static NTSTATUS heap_allocate_large(')
# The rest of the wiring: the log, the crash report, the build, the console script.
assert 'if (horizon_cmem_report( pages, sizeof(pages) )) log_line( "%s", pages );' in runtime
assert runtime.index('horizon_file_pages_report( pages') < runtime.index('horizon_cmem_report( pages')
assert 'if (horizon_cmem_crash_line( pages, sizeof(pages) )) log_line( "%s", pages );' in runtime
assert runtime.index('horizon_file_pages_configure( runtime_file_pages );') < runtime.index('horizon_cmem_configure( runtime_compress_memory')
report = function(horizon, 'int horizon_cmem_report(')
for field in ('[CMEM] on=1', 'active=', 'active_s=', 'first_active_s=', 'free_mb=', 'low_mb=', 'rate_mbs=',
              'probed_mb=', 'out_mb=', 'stored_mb=', 'ratio=', 'comp_mb=', 'comp_ms=', 'bg_ms=', 'direct_ms=',
              'helper_ms=', 'restores=', 'restore_ms=', 'max_restore_ms=', 'soft_faults=', 'thrash=',
              'arenas_free_mb=', 'sysres_used_kb=', 'mismatch=', 'restore_failed=',
              # the pace
              'stale=', 'g_fast_mbs=', 'g_slow_mbs=', 't_s=', 't_hi_s=', 'u=', 'budget_mbs=', 's_est=', 'age_ms=',
              'assist=', 'hot=', 'need_mb=', 'sampled_out=',
              # what did not compress
              'raw_share=', 'hold_s=', 'held_mb=', 'unheld_new=', 'unheld_freed=', 'unheld_regions=',
              # whether what was learned counts
              'learn='):
    assert field in report, field
# [MEMDETAIL] fits its buffer and a log line with every count at its widest
memmap = function(horizon, 'int horizon_memory_map_report(')
# to its last field: windows and views on 2 MB
detail = memmap[memmap.index('"[MEMDETAIL]'):memmap.index('views_2mb=%u/%u"') + len('views_2mb=%u/%u"')]
detail = ''.join(re.findall(r'"([^"]*)"', detail))
widest = detail.replace('%llu', '1' * 20).replace('%u', '1' * 10)
size = int(re.search(r'static char horizon_memory_detail\[(\d+)\];', horizon).group(1))
assert len(widest) < size <= 768 and 'sizeof(horizon_memory_detail)' in memmap, (len(widest), size)
print('[MEMDETAIL] at its widest: %d bytes' % len(widest))
# The way back of a compressed chunk step by step, in [MEMMAP] ([CMEM] is full)
for field in ('restore_steps_ms=%llu/%llu/%llu/%llu fault_wait_ms=%llu', 'page_out_step_ticks[PAGE_OUT_STEP_BACKING]',
              'page_out_step_ticks[PAGE_OUT_STEP_UNPACK]', 'page_out_step_ticks[PAGE_OUT_STEP_MAP]',
              'page_out_step_ticks[PAGE_OUT_STEP_PUT_BACK]', 'page_out_step_ticks[PAGE_OUT_STEP_WAIT]'):
    assert field in memmap, field
refill = function(horizon, 'static int page_out_refill_locked(')
assert refill.index('made = armGetSystemTick();') < refill.index('if (fill( ctx, start, size, backing->heap_addr ))') \
    < refill.index('filled = armGetSystemTick();')
assert 'if (kind == PAGE_OUT_STORE)' in refill
assert 'page_out_fault_wait = armGetSystemTick() - waited;' in function(horizon, 'static BOOL horizon_commit_lazy_fault(')
refault = function(horizon, 'static BOOL file_pages_refault_locked(')
assert refault.index('&page_out_step_ticks[PAGE_OUT_STEP_WAIT], page_out_fault_wait') < \
    refault.index('page_out_restore_locked(')
# first_active_s from the game's start, not the console's (an early build printed ticks since boot)
assert '(pace.first_active_ns - pace.start_ns) / CM_SECOND_NS' in report
# stale=1 unless the numbers were had just now
assert report.index('int stale = 1;') < report.index('if (cmem_report_lock())') < report.index('        stale = 0;')
# The report waits a little for the lock, bounded, never for good
report_lock = function(horizon, 'static BOOL cmem_report_lock(')
assert 'for (tries = 0; tries < CMEM_REPORT_TRIES; tries++)' in report_lock and 'pthread_mutex_lock(' not in report_lock
# The game's memory: read before compression is configured, kept beside [CMEM].
configure_site = runtime[runtime.index('runtime_cmem_memory_path_for( target );'):]
assert configure_site.index('runtime_cmem_memory_load();') < \
    configure_site.index('horizon_cmem_configure( runtime_compress_memory, line, sizeof(line) )')
assert runtime.index('if (horizon_cmem_report( pages, sizeof(pages) ))') < runtime.index('runtime_cmem_memory_keep();\n')
assert '"%.*s.wine-nx-memory.txt"' in function(runtime, 'static void runtime_cmem_memory_path_for(')
assert 'need < runtime_cmem_need_kept + 32' in function(runtime, 'static void runtime_cmem_memory_keep(')
assert 'cm_pace_init( &cmem_policy, file_pages_now(), cmem_learned_t_hi_ns );' in function(horizon, 'int horizon_cmem_configure(')
assert report.index('if (!cmem_active())') < report.index('"[CMEM] on=0"')
assert 'if (cmem_report_lock())' in report  # the log waits 25 ms at most, never for good
init = function(horizon, 'int horizon_cmem_configure(')
for field in ('algo=zstd-1', 'chunk=64K', 'bench_comp_mbs=', 'bench_decomp_mbs='):
    assert field in init, field
assert 'target_sources(wine-nx-runtime PRIVATE source/cmem_zstd.c)' in cmake
assert 'ZSTD_initStaticCCtx' in zstd_c and 'ZSTD_initStaticDCtx' in zstd_c
for head in ('size_t wine_nx_cmem_compress(', 'int wine_nx_cmem_decompress('):
    assert 'alloc' not in function(zstd_c, head), head  # nothing allocated where a fault unpacks
assert 'python3 "$root/horizon-wine/tests/check_cmem.py"' in console
assert 'horizon_file_pages_enabled() && !wine_nx_file_pages_io' in native


# ---- the mark of the program's memory, through the real split functions ----

def maybe_remove_ifdef(text, name):
    """Drops #ifdef name ... #endif blocks (the SD swap's fields)."""
    out, skip = [], 0
    for line in text.split('\n'):
        if line.strip() == f'#ifdef {name}':
            skip += 1
            continue
        if skip and line.strip() == '#endif':
            skip -= 1
            continue
        if not skip:
            out.append(line)
    return '\n'.join(out)


split_text = '\n'.join(maybe_remove_ifdef(function(horizon, head), 'WINE_NX_SWAP_POC') for head in (
    'static void inherit_page_out(', 'static int replace_reservation_mapping(',
    'static struct horizon_mapping *reservation_mapping_piece(',
    'static int protect_reservation_mapping(', 'static struct horizon_mapping *split_backing_mapping_metadata('))
flags_host = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define MAP_PRIVATE 2
#define MAP_ANON 0x20
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PAGE_OUT_PROGRAM 0x01
#define PAGE_OUT_KEEP    0x02
typedef struct { int unused; } VirtmemReservation;
struct horizon_backing { unsigned int refs; };
struct horizon_file_source { int fd; };
struct horizon_mapping
{
    void *addr; size_t size; size_t source_offset; int prot;
    struct horizon_backing *backing; VirtmemReservation *reservation; void *section;
    struct horizon_file_source *file; long file_offset;
    unsigned char fp_freed, page_out_flags, used, live;
};
static struct horizon_mapping maps[64];
static VirtmemReservation reservation_token;
static struct horizon_backing backings[64];
static unsigned int backing_count;

static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    struct horizon_mapping *found = NULL;
    unsigned int i;
    for (i = 0; i < 64; i++)
        if (maps[i].live && (char *)maps[i].addr < (char *)addr + size &&
            (char *)maps[i].addr + maps[i].size > (char *)addr && (!found || maps[i].addr < found->addr))
            found = &maps[i];
    return found;
}
static struct horizon_mapping *alloc_mapping( void *addr, size_t size, struct horizon_backing *backing,
                                              size_t offset, VirtmemReservation *reservation, int prot )
{
    unsigned int i;
    for (i = 0; maps[i].used; i++) assert( i < 63 );
    memset( &maps[i], 0, sizeof(maps[i]) );
    maps[i].used = 1;
    maps[i].addr = addr; maps[i].size = size; maps[i].backing = backing; maps[i].source_offset = offset;
    maps[i].reservation = reservation; maps[i].prot = prot;
    if (backing) backing->refs++;
    return &maps[i];
}
static void list_add_mapping( struct horizon_mapping *m ) { m->live = 1; }
static void list_remove_mapping( struct horizon_mapping *m ) { m->live = 0; }
static void free_mapping( struct horizon_mapping *m ) { if (m) m->used = m->live = 0; }
static void release_backing( struct horizon_backing *b ) { if (b) b->refs--; }
static VirtmemReservation *reserve_fixed_range( void *addr, size_t size ) { (void)addr; (void)size; return &reservation_token; }
static void remove_reservation( VirtmemReservation *r ) { (void)r; }
static void inherit_file_source( struct horizon_mapping *piece, const struct horizon_mapping *from ) { (void)piece; (void)from; }
static int map_backing_at( void *addr, size_t size, int prot, int fd, long offset, int flags, int err )
{ (void)addr; (void)size; (void)prot; (void)fd; (void)offset; (void)flags; (void)err; return -1; }
/* A commit gives fresh mappings of 64 KB backings, as map_anonymous_backings does. */
static int map_anonymous_backings( void *addr, size_t size, int prot, int flags, int err )
{
    size_t at;
    (void)flags; (void)err;
    for (at = 0; at < size; at += 0x10000)
        list_add_mapping( alloc_mapping( (char *)addr + at, size - at < 0x10000 ? size - at : 0x10000,
                                         &backings[backing_count++], 0, NULL, prot ) );
    return 0;
}
''' + split_text + r'''
static unsigned char flags_at( uintptr_t addr )
{
    struct horizon_mapping *m = find_overlap_mapping( (void *)addr, 1 );
    assert( m );
    return m->page_out_flags;
}

int main(void)
{
    struct horizon_mapping *region, *heap_block;
    uintptr_t base = 0x40000000, at;

    /* The heap's MEM_RESERVE: a reservation, marked by horizon_cmem_track. */
    region = alloc_mapping( (void *)base, 0x400000, NULL, 0, &reservation_token, PROT_NONE );
    list_add_mapping( region );
    region->page_out_flags = PAGE_OUT_PROGRAM;
    /* Its MEM_COMMIT of the middle: the pieces left, committed and right are
     * all the program's, as each 64 KB mapping the commit made. */
    assert( !replace_reservation_mapping( region, (char *)base + 0x100000, 0x200000, PROT_READ | PROT_WRITE, TRUE ) );
    for (at = base; at < base + 0x400000; at += 0x10000) assert( flags_at( at ) == PAGE_OUT_PROGRAM );
    assert( find_overlap_mapping( (void *)base, 1 )->reservation );
    assert( find_overlap_mapping( (void *)(base + 0x100000), 1 )->backing );
    /* A piece taken out of a committed mapping (a probe, a protection change). */
    heap_block = find_overlap_mapping( (void *)(base + 0x120000), 1 );
    assert( split_backing_mapping_metadata( heap_block, (char *)base + 0x124000, 0x4000 ) );
    for (at = base + 0x120000; at < base + 0x130000; at += 0x1000) assert( flags_at( at ) == PAGE_OUT_PROGRAM );
    /* A reservation's protection changed in part. */
    assert( !protect_reservation_mapping( find_overlap_mapping( (void *)base, 1 ), (char *)base + 0x40000, 0x10000,
                                          PROT_READ ) );
    for (at = base; at < base + 0x100000; at += 0x10000) assert( flags_at( at ) == PAGE_OUT_PROGRAM );
    /* Kept memory stays kept when committed (a TEB block). */
    region = alloc_mapping( (void *)(base + 0x1000000), 0x100000, NULL, 0, &reservation_token, PROT_NONE );
    list_add_mapping( region );
    region->page_out_flags = PAGE_OUT_PROGRAM | PAGE_OUT_KEEP;
    assert( !replace_reservation_mapping( region, (char *)base + 0x1000000, 0x20000, PROT_READ | PROT_WRITE, TRUE ) );
    assert( flags_at( base + 0x1000000 ) == (PAGE_OUT_PROGRAM | PAGE_OUT_KEEP) );
    assert( flags_at( base + 0x1080000 ) == (PAGE_OUT_PROGRAM | PAGE_OUT_KEEP) );
    /* What nobody marked stays unmarked. */
    region = alloc_mapping( (void *)(base + 0x2000000), 0x100000, NULL, 0, &reservation_token, PROT_NONE );
    list_add_mapping( region );
    assert( !replace_reservation_mapping( region, (char *)base + 0x2010000, 0x20000, PROT_READ | PROT_WRITE, TRUE ) );
    for (at = base + 0x2000000; at < base + 0x2100000; at += 0x10000) assert( !flags_at( at ) );
    puts( "the program's mark reaches every piece of a reservation committed and split" );
    return 0;
}
'''


def run_host(name, text):
    tree = work / ('host-' + name)
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', f'-I{unix}', f'-I{root / "include"}',
                            str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 1, '', 'timed out')


result = run_host('flags', flags_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
flag_mutants = {
    'left piece unmarked': ('        inherit_file_source( left, mapping );\n        inherit_page_out( left, mapping );\n',
                            '        inherit_file_source( left, mapping );\n'),
    'right piece unmarked': ('        inherit_file_source( right, mapping );\n        inherit_page_out( right, mapping );\n',
                             '        inherit_file_source( right, mapping );\n'),
    'committed pieces unmarked': ('            inherit_page_out( mapped, mapping );\n', ''),
    'split pieces unmarked': ('    middle->fp_freed = mapping->fp_freed;\n    inherit_page_out( left, mapping );\n'
                              '    inherit_page_out( right, mapping );\n    inherit_page_out( middle, mapping );\n',
                              '    middle->fp_freed = mapping->fp_freed;\n'),
    'protection pieces unmarked': ('    inherit_page_out( left, mapping );\n    inherit_page_out( middle, mapping );\n'
                                   '    inherit_page_out( right, mapping );\n', ''),
}
for name, result in each(flag_mutants.items(), lambda name, change: run_host('flags-' + name.replace(' ', '-'), 
        mutate(flags_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- The compressor's own check (cmem_bench) with the real zstd ----
# An early build shipped with bench data that zstd-1 packed to 56 KB, past CM_STORED_MAX:
# the check failed on every console and compression never started.
# Built here with cmem_zstd.c and the host's libzstd; the old data must fail it.
bench = function(horizon, 'static int cmem_bench(')
constants = '\n'.join(line for line in header.split('\n') if line.startswith((
    '#define CM_CHUNK ', '#define CM_PAGE ', '#define CM_STORED_MAX ')))
bench_defines = '\n'.join(line for line in horizon.split('\n') if line.startswith((
    '#define CMEM_BENCH_CHUNKS', '#define CMEM_DIRECT ', '#define CMEM_FAST ')))
bench_host = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
''' + constants + '\n' + bench_defines + r'''
static struct { unsigned long long bench_comp_mbs, bench_decomp_mbs, bench_ratio10; } cmem_profile;
static int cmem_fast_ok;
static u64 ticks;
static u64 armGetSystemTick( void ) { return ticks += 1000; }
static u64 armTicksToNs( u64 t ) { return t * 52; }
int wine_nx_cmem_init( size_t *bytes );
size_t wine_nx_cmem_compress( int which, void *dst, size_t capacity, const void *src, size_t size );
int wine_nx_cmem_decompress( void *dst, size_t size, const void *src, size_t length );
''' + bench + r'''
int main( void )
{
    if (wine_nx_cmem_init( NULL )) { printf( "FAIL contexts\n" ); return 1; }
    if (cmem_bench()) { printf( "FAIL the compressor's own check\n" ); return 1; }
    if (!cmem_fast_ok) { printf( "FAIL the fast level did not pass with the real zstd\n" ); return 1; }
    if (cmem_profile.bench_ratio10 < 20) { printf( "FAIL ratio x%llu/10\n", cmem_profile.bench_ratio10 ); return 1; }
    printf( "compressor check: passes with the real zstd, ratio x%llu.%llu\n",
            cmem_profile.bench_ratio10 / 10, cmem_profile.bench_ratio10 % 10 );
    return 0;
}
'''


def run_bench(name, text):
    tree = work / ('bench-' + name)
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    (tree / 'cmem_zstd.c').write_text(zstd_c)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', str(tree / 'test.c'), str(tree / 'cmem_zstd.c'),
                            '-lzstd', '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=120,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


result = run_bench('original', bench_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
bench_data = ('        data[i] = channel == 3 ? ((pixel / 1024) % 4 ? 0xff : 0)\n'
            '                               : (unsigned char)(((pixel % 256) + channel * 40) / 4 * 4 +\n'
            '                                                 (pixel % 4 ? 0 : ((seed >> 16) & 7)));\n')
bench_mutants = {
    # the data it shipped with: packed past CM_STORED_MAX, the check must fail
    'the shipped data, packed past the limit': (bench_data, '        (void)channel; (void)pixel;\n'
        '        data[i] = (unsigned char)(i % 4 == 3 ? 0xff : ((i / 4) % 512) / 2 + ((seed >> 16) & 7));\n'),
    # a chunk that comes back changed must fail the check
    'a changed chunk let through': ('        if (memcmp( back, data + i * CM_CHUNK, CM_CHUNK )) goto done;\n',
                                    '        back[0] ^= 1;\n        if (memcmp( back, data + i * CM_CHUNK, CM_CHUNK )) goto done;\n'),
}
for name, result in each(bench_mutants.items(), lambda name, change: run_bench(name.replace(' ', '-').replace(',', ''), 
        mutate(bench_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- Configuration on the host: the thread the console will make, and what
# a refusal leaves behind ----
# Horizon gives an application's threads on cores 0 to 2 no priority below
# 0x3b (runtime.c, tls_placeholder: build 238 was refused all 96 at 0x3f).
def maybe(text, head):
    return function(text, head) if head in text else ''


def section(text, first, last):
    start = text.index(first)
    return text[start:text.index(last, start) + len(last)]


config_host = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
typedef uint32_t Result;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define R_FAILED( rc ) ((rc) != 0)
#define R_SUCCEEDED( rc ) ((rc) == 0)
typedef struct { int unused; } Thread, Mutex, CondVar;
#include "horizon_pool.h"
#include "horizon_cmem.h"
static struct horizon_page_pool backing_pages;
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
static int horizon_file_pages_armed;
static int wine_nx_cmem_no_shift;
static int wine_nx_cmem_no_windows;     /* no-cmem-windows.txt (check_cmem_windows.py) */
static int wine_nx_page_out_no_retry;   /* no-refill-retry.txt (check_refill_retry.py) */
static u64 ticks;
static u64 armGetSystemTick( void ) { return ticks += 1000; }
static u64 armTicksToNs( u64 t ) { return t * 52; }
static u64 file_pages_now( void ) { return 1000000000; }
static void mutexInit( Mutex *m ) { (void)m; }
static void condvarInit( CondVar *c ) { (void)c; }
static int thread_fail, created, started, closed, last_priority, last_core;
/* Horizon: an application's threads on cores 0 to 2 go no lower than 0x3b. */
static Result threadCreate( Thread *t, void (*entry)( void * ), void *arg, void *stack, size_t size, int prio, int core )
{
    (void)t; (void)entry; (void)arg; (void)stack; (void)size;
    last_priority = prio;
    last_core = core;
    if (prio > 0x3b && core != 3) return 0xe001;  /* InvalidPriority */
    if (thread_fail == 1) return 0xca01;
    created++;
    return 0;
}
static Result threadStart( Thread *t ) { (void)t; if (thread_fail == 2) return 0xfa01; started++; return 0; }
static Result threadClose( Thread *t ) { (void)t; closed++; return 0; }
static void cmem_worker( void *arg ) { (void)arg; }
static void cmem_helper( void *arg ) { (void)arg; }
static int cmem_fast_ok;
long zstd_live;  /* the compressor's own allocations, cmem_zstd.c built to count them */
void *test_aligned_alloc( size_t align, size_t size ) { void *p = aligned_alloc( align, size ); if (p) zstd_live++; return p; }
void test_free( void *p ) { if (p) zstd_live--; free( p ); }
''' + section(horizon, 'extern int wine_nx_cmem_init(', '\n#define CMEM_')[:-len('#define CMEM_')] \
    + '\n'.join(line for line in horizon.split('\n') if line.startswith('#define CMEM_')) + '\n' \
    + section(horizon, 'static int cmem_on;\n', '} cmem_profile;') + '\n' \
    + function(horizon, 'static void *cmem_segment_alloc(') + '\n' \
    + function(horizon, 'static void cmem_segment_free(') + '\n' \
    + 'static const struct cm_segment_ops cmem_segment_ops = { cmem_segment_alloc, cmem_segment_free };\n' \
    + maybe(horizon, 'static void cmem_segment_free_pages(') + '\n' \
    + function(horizon, 'static void cmem_refill_locked(') + '\n' \
    + maybe(horizon, 'static void cmem_teardown(') + '\n' \
    + function(horizon, 'static int cmem_bench(') + '\n' \
    + function(horizon, 'int horizon_cmem_configure(') + r'''
/* After a refusal nothing of compression is left: no store, no buffers, no
 * pool pages, no compressor, and nothing armed. */
static void check_nothing_left( const char *line, const char *rc )
{
    assert( strstr( line, "off: its thread could not be made" ) && strstr( line, rc ) );
    assert( !cmem && !cmem_scratch && !cmem_direct_out && !cmem_background_out && !cmem_reserve_count );
    assert( !backing_pages.active_arenas && !zstd_live );
    assert( !cmem_on && !horizon_file_pages_armed );
}

int main( void )
{
    char line[700];

    thread_fail = 1;
    assert( !horizon_cmem_configure( 1, line, sizeof(line) ) );
    check_nothing_left( line, "rc=0xca01" );
    thread_fail = 2;
    assert( !horizon_cmem_configure( 1, line, sizeof(line) ) );
    check_nothing_left( line, "rc=0xfa01" );
    assert( closed == 1 );
    /* As the console does it: the thread is made, at a priority it allows. */
    thread_fail = 0;
    created = started = 0;
    assert( horizon_cmem_configure( 1, line, sizeof(line) ) == 1 );
    assert( strstr( line, "on=1" ) && cmem && cmem_on && horizon_file_pages_armed && created == 2 && started == 2 );
    assert( strstr( line, "helper_core=3" ) && last_core == 3 && last_priority == 0x3f );  /* core 3 at 63 */
    assert( last_priority <= 0x3b || last_core == 3 );  /* 63 only on core 3 (Horizon) */
    printf( "configuration: the thread at priority %#x on core %d; a refusal leaves nothing behind\n",
            last_priority, last_core );
    return 0;
}
'''


def run_config(name, text):
    tree = work / ('config-' + name)
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    (tree / 'cmem_zstd.c').write_text(zstd_c)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-c', str(tree / 'cmem_zstd.c'),
                            '-Daligned_alloc=test_aligned_alloc', '-Dfree=test_free',
                            '-o', str(tree / 'cmem_zstd.o')], capture_output=True, text=True)
    assert not built.returncode, f'{name}: cmem_zstd.c does not build:\n{built.stderr}'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-unused-variable', '-fsanitize=address,undefined', f'-I{unix}', f'-I{root / "include"}', str(tree / 'test.c'),
                            str(tree / 'cmem_zstd.o'), '-lzstd', '-pthread', '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=120,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=1'))


result = run_config('original', config_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
config_mutants = {
    # the priority the console refuses
    'priority 0x3f': ('0x10000, 0x3b, -2 )', '0x10000, 0x3f, -2 )'),
    # a refusal leaves the store, its buffers and its pool pages behind
    'nothing given back': ('    if (why) cmem_teardown();\n', ''),
    # the compressor's contexts kept
    'contexts kept': ('    if (wine_nx_cmem_fini) wine_nx_cmem_fini();\n', ''),
    # [INIT] does not say what the kernel answered
    'no result code': ('"its thread could not be made (rc=%#x)", rc', '"its thread could not be made (rc=%#x)", 0u'),
}
for name, result in each(config_mutants.items(), lambda name, change: run_config(name.replace(' ', '-'), 
        mutate(config_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# And as text: no thread of horizon.c or runtime.c asks for a priority the
# console refuses on cores 0 to 2 (or on the default core, -2).
def thread_priorities(text):
    for call in re.finditer(r'threadCreate\(([^;]*?)\)\s*\)', text):
        args = [a.strip() for a in call.group(1).split(',')]
        yield call.group(0), int(args[5], 0), int(args[6], 0)


for name, text in (('horizon.c', horizon), ('runtime.c', runtime)):
    for call, priority, core in thread_priorities(text):
        assert priority <= 0x3b or core == 3, f'{name}: {call}: priority {priority:#x} on core {core}'
assert [p for _, p, _ in thread_priorities(horizon.replace('0x10000, 0x3b, -2 )', '0x10000, 0x3f, -2 )')) if p > 0x3b], \
    'the priority check sees no thread'
print('no thread asks for a priority below 0x3b on cores 0 to 2')


# ---- The [CMEM] line, the real horizon_cmem_report on the host ----
# Built with -Wformat: every field has its argument. Numbers that reach 1
# print as such (an early s_est=0.%02u printed 1.00 as 0.00), and the line fits
# log_line's 1024 bytes with every counter large.
report_host = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
typedef struct { int unused; } Thread, Mutex, CondVar;
#include "horizon_pool.h"
#include "horizon_cmem.h"
static struct horizon_page_pool backing_pages;
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned long long page_out_marks_deferred, page_out_resident_skipped;
static int page_out_marks_lost;
static size_t wine_nx_native_heap_free_estimate( size_t *lower ) { *lower = 0; return (size_t)900 << 20; }
static uint64_t file_pages_now( void ) { return UINT64_C(40) * CM_SECOND_NS; }
static unsigned long long file_pages_ms( unsigned long long ticks ) { return ticks; }
''' + '\n'.join(line for line in horizon.split('\n') if line.startswith('#define CMEM_')) + '\n' \
    + section(horizon, 'static int cmem_on;\n', '} cmem_profile;') + '\n' \
    + function(horizon, 'static BOOL cmem_active(') + '\n' \
    + function(horizon, 'static BOOL cmem_paused(') + '\n' \
    + 'static BOOL cmem_sysres_high( void ) { cmem_profile.sysres_total = 16384 << 10; return FALSE; }\n' \
    + 'static BOOL cmem_sysres_read( u64 *used, u64 *total ) { *used = 0; *total = cmem_profile.sysres_total = 16384 << 10; return TRUE; }\n' \
    + 'static unsigned long long horizon_memory_refusals = 99999999999ull;\n' \
    + 'static void svcSleepThread( long long ns ) { (void)ns; }\n' \
    + function(horizon, 'static BOOL cmem_report_lock(') + '\n' \
    + function(horizon, 'int horizon_cmem_report(') + r'''
int main( void )
{
    char line[1400];
    unsigned long long *counter;

    cmem_on = 1;
    cmem = calloc( 1, sizeof(*cmem) );
    cm_store_init( cmem, NULL, NULL );
    cm_pace_init( &cmem_policy, UINT64_C(5) * CM_SECOND_NS, 0 );
    cmem_policy.s_est = 1.0;
    cmem_policy.raw_share = 0.65;
    cmem_policy.hot = 1.5;
    cmem->hold_ns = CM_INCOMPRESSIBLE_SHORT_NS;
    cmem->raw_chunks = 3756;
    cmem->st.unheld_new = 41;
    cmem->st.unheld_freed = 42;
    cmem->st.unheld_regions = 43;
    cmem_profile.skip_raw = 16;
    cmem_profile.skip_hot = 32;
    cmem_profile.skip_reg_raw = 48;
    cmem_profile.skip_reg_hot = 64;
    assert( horizon_cmem_report( line, sizeof(line) ) );
    puts( line );
    assert( strstr( line, " s_est=1.00 " ) && strstr( line, " raw_share=0.65 " ) && strstr( line, " hot=1.50 " ) );
    assert( strstr( line, " hold_s=10 held_mb=234 unheld_new=41 unheld_freed=42 unheld_regions=43 " ) );
    assert( strstr( line, " skip_mb=1/2/3/4" ) && strlen( strstr( line, " skip_mb=1/2/3/4" ) ) == 16 );
    /* Whether what was learned counts. */
    assert( strstr( line, " assist=0 learn=0 hot=" ) );
    /* Every counter large: the line still fits log_line's 1024 bytes (runtime.c), newline and all. */
    for (counter = (unsigned long long *)&cmem->st; counter < (unsigned long long *)(&cmem->st + 1); counter++)
        *counter = 99999999999ull;
    cmem_policy.need = (unsigned long long)1 << 40;
    assert( horizon_cmem_report( line, sizeof(line) ) );
    assert( strlen( line ) <= 1022 );
    printf( "[CMEM] line: %zu bytes with every counter at 11 digits\n", strlen( line ) );
    free( cmem );
    return 0;
}
'''


def run_report(name, text):
    tree = work / ('report-' + name)
    tree.mkdir()
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wformat=2', '-Wno-format-nonliteral',
                            '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined',
                            f'-I{unix}', f'-I{root / "include"}', str(tree / 'test.c'), '-pthread',
                            '-o', str(tree / 'test')], capture_output=True, text=True)
    if built.returncode:
        return subprocess.CompletedProcess([], 1, '', built.stderr)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


window_host = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
struct horizon_backing { void *heap_addr; };
struct horizon_mapping { void *addr; size_t size, source_offset; struct horizon_backing *backing; };
#define CMEM_WINDOW ((uintptr_t)2 << 20)
''' + function(horizon, 'static uintptr_t cmem_window_end(') + r'''
int main( void )
{
    struct horizon_backing backing = { (void *)(uintptr_t)0x40000000 };
    struct horizon_mapping mapping = { (void *)(uintptr_t)0x10200000, 0x800000, 0, &backing };

    /* Both aligned alike: the destination's window ends it. */
    assert( cmem_window_end( &mapping, 0x10210000 ) == 0x10400000 );
    /* The source half a window ahead: its window ends first. */
    mapping.source_offset = 0x100000;
    assert( cmem_window_end( &mapping, 0x10210000 ) == 0x10300000 );
    /* The source behind: the destination's again. */
    backing.heap_addr = (void *)(uintptr_t)0x3ff00000;
    mapping.source_offset = 0x80000;
    assert( cmem_window_end( &mapping, 0x10380000 ) == 0x10400000 );
    puts( "windows: a run ends at the first 2 MB boundary of its destination or its source" );
    return 0;
}
'''
result = run_report('window', window_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
result = run_report('window-mutant', window_host.replace('return dest_end < source_end ? dest_end : source_end;',
                                                       'return dest_end;'))
assert result.returncode != 0, 'mutant survived: the source window ignored'
print('mutant fails as it should: the source window ignored')

result = run_report('original', report_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
report_mutants = {
    # 1.00 printed as 0.00
    's_est as a fraction': ('"s_est=%u.%02u raw_share=', '"s_est=0.%u%02u raw_share='),
    # a field without its argument
    'held_mb without its number': ('((unsigned long long)raw_chunks * CM_CHUNK) >> 20,\n', ''),
    # the hold of the policy, not the store's
    'the hold not read': ('        hold_ns = cmem->hold_ns;\n', ''),
    # reg_raw and reg_hot swapped in skip_mb
    'reg_raw and reg_hot swapped': ('(cmem_profile.skip_reg_raw * CM_CHUNK) >> 20,\n              (cmem_profile.skip_reg_hot * CM_CHUNK) >> 20',
                                    '(cmem_profile.skip_reg_hot * CM_CHUNK) >> 20,\n              (cmem_profile.skip_reg_raw * CM_CHUNK) >> 20'),
}
for name, result in each(report_mutants.items(), lambda name, change: run_report(name.replace(' ', '-'), 
        mutate(report_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# ---- A probe that fails half way, and a fault that would repeat for ever
# ----
# The real cmem_take_out_locked against a kernel and a heap that refuse. A
# range the kernel has taken away must be a probe in the tree: one the tree
# still calls mapped is "handled" by every fault on it with nothing done.
take_out_host = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
typedef uint32_t Result;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define R_FAILED( rc ) ((rc) != 0)
#define R_SUCCEEDED( rc ) ((rc) == 0)
#define ENOMEM 12
static int fail_malloc;
static unsigned long long code_unmaps __attribute__((unused));  /* horizon.c: aliases taken away ([MEMPOOL]) */
static void *test_malloc( size_t size ) { return fail_malloc ? NULL : malloc( size ); }
#define malloc test_malloc
#include "horizon_cmem.h"
#undef malloc
''' + horizon[horizon.index('enum page_out_kind\n'):horizon.index('};', horizon.index('enum page_out_kind\n')) + 2] + r'''
#include <malloc.h>
#include "horizon_pool.h"
struct horizon_backing { void *heap_addr; size_t size; uint64_t *fp_holes; unsigned int refs; };
struct horizon_mapping { void *addr; size_t size; size_t source_offset; int prot; struct horizon_backing *backing;
                         unsigned char fp_freed, used, page_out_flags; };
static struct horizon_page_pool backing_pages;
static struct { unsigned long long adopted; } file_pages_profile;
#define BASE ((uintptr_t)0x40000000)
#define PAGES 512
static struct horizon_mapping maps[64];
static struct horizon_backing backing;
static unsigned char kernel_mapped[PAGES];   /* the kernel's view, a page at a time */
static int fail_split, fail_unmap, fail_map;
static struct cm_store *cmem;
static struct { unsigned long long busy, remap_failed, no_memory; } cmem_profile;
#define PAGE_OUT_KEEP 0x02
static int page_out_marks_lost __attribute__((unused));  /* nothing put off here (check_cmem_locks.py) */
static void page_out_drain_marks_locked( void ) {}
static Result envGetOwnProcessHandle( void ) { return 0; }
static unsigned int page_of( uintptr_t addr ) { return (unsigned int)((addr - BASE) / CM_PAGE); }
static Result svcUnmapProcessCodeMemory( Result process, u64 addr, u64 heap, u64 size )
{
    u64 at;
    (void)process; (void)heap;
    if (fail_unmap) return 0xd401;
    for (at = addr; at < addr + size; at += CM_PAGE) kernel_mapped[page_of( at )] = 0;
    return 0;
}
static int map_code_memory_range( void *addr, void *source, size_t size, int prot, int err )
{
    uintptr_t at;
    (void)source; (void)prot; (void)err;
    if (fail_map) return -1;
    for (at = (uintptr_t)addr; at < (uintptr_t)addr + size; at += CM_PAGE) kernel_mapped[page_of( at )] = 1;
    return 0;
}
static void note_alias_source( const void *source, const void *addr, size_t size, BOOL mapped )
{ (void)source; (void)addr; (void)size; (void)mapped; }
static void page_out_account( uintptr_t addr, size_t size, unsigned char from, unsigned char to )
{ (void)addr; (void)size; (void)from; (void)to; }
static int fail_calloc;
#define calloc( n, s ) (fail_calloc ? NULL : calloc( n, s ))
''' + function(horizon, 'static BOOL file_pages_in_arena(') + function(horizon, 'static BOOL file_pages_block_parts(') \
    + function(horizon, 'static int page_out_prepare(') + r'''
static struct horizon_mapping *add( uintptr_t addr, size_t size, unsigned char kind )
{
    unsigned int i;
    for (i = 0; maps[i].used; i++) {}
    memset( &maps[i], 0, sizeof(maps[i]) );
    maps[i].used = 1; maps[i].addr = (void *)addr; maps[i].size = size; maps[i].backing = &backing;
    maps[i].source_offset = addr - BASE; maps[i].fp_freed = kind;
    return &maps[i];
}
static struct horizon_mapping *split_backing_mapping_metadata( struct horizon_mapping *m, char *start, size_t size )
{
    uintptr_t from = (uintptr_t)m->addr, to = from + m->size, s = (uintptr_t)start, e = s + size;
    unsigned char kind = m->fp_freed;
    if (fail_split) return NULL;
    m->used = 0;
    if (from < s) add( from, s - from, kind );
    if (e < to) add( e, to - e, kind );
    return add( s, size, kind );
}
static unsigned char kind_at( uintptr_t addr )
{
    unsigned int i;
    for (i = 0; i < 64; i++)
        if (maps[i].used && (uintptr_t)maps[i].addr <= addr && addr < (uintptr_t)maps[i].addr + maps[i].size)
            return maps[i].fp_freed;
    abort();
}
/* The crash history is a ring of notes: none kept here. */
enum cmem_event { CMEM_EV_PROBED = 1 };
static void cmem_history_note( uintptr_t addr, size_t size, enum cmem_event event ) { (void)addr; (void)size; (void)event; }
/* The probe's fingerprint has a test of its own below. */
static void cmem_probe_check_out_locked( uintptr_t addr, const char *source ) { (void)addr; (void)source; }
''' + function(horizon, 'static size_t cmem_take_out_locked(') + r'''
static void *seg_alloc( void *ctx ) { (void)ctx; return NULL; }
static void seg_free( void *ctx, void *s ) { (void)ctx; (void)s; }
static const struct cm_segment_ops ops = { seg_alloc, seg_free };

/* The tree and the kernel agree page by page, and a probe has its records. */
static void check_agree( void )
{
    unsigned int p;
    for (p = 0; p < PAGES; p++)
    {
        unsigned char kind = kind_at( BASE + (uintptr_t)p * CM_PAGE );
        struct cm_chunk *chunk = cm_find( cmem, BASE + (uintptr_t)p * CM_PAGE );
        if (kernel_mapped[p] != (kind == PAGE_OUT_NONE))
        {
            fprintf( stderr, "page %u: the kernel says %s, the tree %u\n", p, kernel_mapped[p] ? "mapped" : "unmapped", kind );
            abort();
        }
        if (kind == PAGE_OUT_PROBE) assert( chunk && chunk->state == CM_PROBED );
    }
}

static size_t attempt( int split, int unmap, int map, int no_memory )
{
    size_t taken;
    memset( maps, 0, sizeof(maps) );
    memset( kernel_mapped, 1, sizeof(kernel_mapped) );
    if (cmem->records) cm_forget( cmem, BASE, (size_t)PAGES * CM_PAGE );
    add( BASE, (size_t)PAGES * CM_PAGE, PAGE_OUT_NONE );
    fail_split = split; fail_unmap = unmap; fail_map = map; fail_malloc = no_memory & 1; fail_calloc = no_memory & 2;
    taken = cmem_take_out_locked( &maps[0], (char *)BASE + 0x80000, 0x80000, 1000 );
    fail_split = fail_unmap = fail_map = fail_malloc = fail_calloc = 0;
    check_agree();
    return taken;
}

int main( void )
{
    cmem = calloc( 1, sizeof(*cmem) );
    cm_store_init( cmem, &ops, NULL );
    backing.size = 0x200000;
    backing.heap_addr = horizon_pages_alloc( &backing_pages, backing.size );
    assert( attempt( 0, 0, 0, 1 ) == 0 );                          /* no memory for its records */
    assert( attempt( 0, 0, 0, 2 ) == 0 && !backing.fp_holes );     /* nor for the mask of its pages */
    assert( attempt( 0, 0, 0, 0 ) == 0x80000 );
    /* What giving its pages up needs is had now, not where the heap refused. */
    assert( backing.fp_holes && cmem->spare_count == 0 );
    assert( !attempt( 0, 1, 0, 0 ) && cmem_profile.busy == 1 );   /* lent to IPC or a device */
    assert( !attempt( 1, 0, 0, 0 ) );                              /* no memory for the piece */
    assert( !attempt( 1, 0, 1, 0 ) );                              /* ... nor for mapping it back */
    puts( "probe: the tree and the kernel agree whatever fails" );
    return 0;
}
'''
result = run_host('take-out', take_out_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
# The early cmem_take_out_locked: unmapped first, the piece made after.
old_take_out = 'static size_t cmem_take_out_locked( struct horizon_mapping *mapping, char *start, size_t size, uint64_t now )\n{\n    char *heap = (char *)mapping->backing->heap_addr + mapping->source_offset + (start - (char *)mapping->addr);\n    struct horizon_mapping *piece;\n    size_t at;\n\n    if (R_FAILED( svcUnmapProcessCodeMemory( envGetOwnProcessHandle(), (u64)(uintptr_t)start,\n                                             (u64)(uintptr_t)heap, size ) ))\n    {\n        /* Lent to IPC or a device: the kernel keeps it, and so do we, for a while. */\n        for (at = 0; at < size; at += CM_CHUNK)\n        {\n            struct cm_chunk *chunk = cm_record( cmem, (uintptr_t)start + at );\n            if (chunk) cm_keep( cmem, chunk, now + CM_HOT_NS );\n        }\n        cmem_profile.busy++;\n        return 0;\n    }\n    note_alias_source( heap, start, size, FALSE );\n    if (!(piece = split_backing_mapping_metadata( mapping, start, size )))\n    {\n        if (map_code_memory_range( start, heap, size, mapping->prot, ENOMEM )) cmem_profile.remap_failed++;\n        return 0;\n    }\n    piece->fp_freed = PAGE_OUT_PROBE;\n    page_out_account( (uintptr_t)start, size, PAGE_OUT_NONE, PAGE_OUT_PROBE );\n    for (at = 0; at < size; at += CM_CHUNK) cm_probe_note( cmem, (uintptr_t)start + at, now );\n    return size;\n}\n'
take_out = function(take_out_host, 'static size_t cmem_take_out_locked(')
take_out_mutants = {
    'unmapped before the piece is made': (take_out, old_take_out),
    # records made only once the kernel took the range: none, with no memory
    'no records held ahead': ('cm_reserve_records( cmem, (unsigned int)(size / CM_CHUNK) ) || ', ''),
    # the mask of pages given up made where the runtime's heap has refused
    'nothing prepared at the probe': (' || page_out_prepare( mapping->backing, heap ) < 0', ''),
}
for name, result in each(take_out_mutants.items(), lambda name, change: run_host('take-out-' + name.replace(' ', '-'), 
        mutate(take_out_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

# A probed chunk fingerprinted when it goes out and checked
# when it comes back -- the real cmem_probe_check_* with the real store.
probe_check_host = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#include "horizon_file_pages.h"
#include "horizon_cmem.h"
static struct cm_store *cmem;
enum cmem_event { CMEM_EV_PROBED = 1, CMEM_EV_BEHIND = 7 };
static unsigned int noted, traced;
static void cmem_history_note( uintptr_t addr, size_t size, enum cmem_event event )
{ (void)addr; (void)size; assert( event == CMEM_EV_BEHIND ); noted++; }
static void wine_nx_runtime_trace( const char *message ) { assert( strstr( message, "changed while it was out" ) ); traced++; }
''' + re.sub(r'#define CMEM_PROBE_CHECK_EVERY \d+', '#define CMEM_PROBE_CHECK_EVERY 4',
             horizon[horizon.index('#define CMEM_PROBE_CHECK_EVERY'):horizon.index('static size_t cmem_take_out_locked(')]) + r'''
static void *seg_alloc( void *ctx ) { (void)ctx; return NULL; }
static void seg_free( void *ctx, void *s ) { (void)ctx; (void)s; }
static const struct cm_segment_ops ops = { seg_alloc, seg_free };
#define BASE ((uintptr_t)0x40000000)
static unsigned char pages[64][CM_CHUNK];

static void out( unsigned int i, uint64_t now )
{
    cm_probe_note( cmem, BASE + (uintptr_t)i * CM_CHUNK, now );
    cmem_probe_check_out_locked( BASE + (uintptr_t)i * CM_CHUNK, (const char *)pages[i] );
}

static void back( unsigned int i ) { cmem_probe_check_back_locked( BASE + (uintptr_t)i * CM_CHUNK, (const char *)pages[i] ); }

int main( void )
{
    unsigned int i;
    cmem = calloc( 1, sizeof(*cmem) );
    cm_store_init( cmem, &ops, NULL );
    for (i = 0; i < 64; i++) memset( pages[i], (int)i + 1, CM_CHUNK );
    /* Every fourth chunk is fingerprinted; back as it went, nothing said. */
    for (i = 0; i < 16; i++) out( i, 1000 );
    for (i = 0; i < 16; i++) back( i );
    assert( cmem_probe_checked == 4 && !cmem_probe_changed && !noted && !traced );
    /* Written while out: said, once, and noted in the history. */
    for (i = 16; i < 32; i++) out( i, 2000 );
    for (i = 16; i < 32; i++) pages[i][CM_CHUNK - 1] ^= 0x5a;
    for (i = 16; i < 32; i++) back( i );
    assert( cmem_probe_checked == 8 && cmem_probe_changed == 4 && noted == 4 && traced == 4 );
    /* Back twice: the record went with the first. */
    for (i = 16; i < 32; i++) back( i );
    assert( cmem_probe_checked == 8 );
    /* Probed again since (its time changed), or kept meanwhile: not compared. */
    for (i = 32; i < 48; i++) out( i, 3000 );
    for (i = 32; i < 48; i++)
    {
        /* as cm_candidate does: kept, its keep over, its record freed, probed anew */
        cm_keep( cmem, cm_find( cmem, BASE + (uintptr_t)i * CM_CHUNK ), 3200 );
        cm_record_free( cmem, cm_find( cmem, BASE + (uintptr_t)i * CM_CHUNK ) );
        cm_probe_note( cmem, BASE + (uintptr_t)i * CM_CHUNK, 3500 );
    }
    for (i = 32; i < 48; i++) pages[i][0] ^= 1;
    for (i = 32; i < 48; i++) back( i );
    for (i = 48; i < 64; i++) out( i, 4000 );
    /* kept until the very time it was probed at: only its state tells */
    for (i = 48; i < 64; i++) cm_keep( cmem, cm_find( cmem, BASE + (uintptr_t)i * CM_CHUNK ), 4000 );
    for (i = 48; i < 64; i++) pages[i][0] ^= 1;
    for (i = 48; i < 64; i++) back( i );
    assert( cmem_probe_checked == 8 && cmem_probe_changed == 4 );
    puts( "a probed chunk is checked when it comes back, once, and only the probe it was fingerprinted at" );
    return 0;
}
'''
result = run_host('probe-check', probe_check_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
probe_check_mutants = {
    'fingerprinted wrong': ('    cmem_probe_checks[slot].check = fp_xxh64( source, CM_CHUNK );',
                            '    cmem_probe_checks[slot].check = fp_xxh64( source, CM_CHUNK / 2 );'),
    'a change let through': ('    if (fp_xxh64( source, CM_CHUNK ) == cmem_probe_checks[slot].check) return;',
                             '    if (1 || fp_xxh64( source, CM_CHUNK ) == cmem_probe_checks[slot].check) return;'),
    'the record kept after it came back': ('    cmem_probe_checks[slot].addr = 0;\n', ''),
    'a later probe compared': ('        chunk->since_ns != cmem_probe_checks[slot].since)', '        0)'),
    'a kept chunk compared': ('(chunk->state != CM_PROBED && chunk->state != CM_PACKING) ||', '0 ||'),
}
for name, result in each(probe_check_mutants.items(), lambda name, change: run_host('probe-check-' + name.replace(' ', '-'), 
        mutate(probe_check_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}{result.stderr}'
    print(f'mutant fails as it should: {name}')

# The probe itself, the real cmem_probe_locked over mappings of ordinary
# memory: once round from where it began, never past it;
# a chunk lent to IPC is not read, and a read whose page never comes back is
# given up after HORIZON_READ_GIVE_UP waits -- the real fault handler's part,
# from a SIGSEGV on a page made unreadable.
def define(name):
    line = horizon[horizon.index('#define ' + name + ' '):]
    return line[:line.index('\n') + 1]


probe_slice = horizon[horizon.index('/* The end of the 2 MB window at addr'):
                      horizon.index('/* Maps a probed range back as it was')]
probe_slice = re.sub(r'#define CMEM_RAW_VERIFY_EVERY \d+', '#define CMEM_RAW_VERIFY_EVERY 1', probe_slice)
read_vars = horizon[horizon.index('__thread int horizon_program_read_locked;\n'):
                    horizon.index('#define HORIZON_READ_GIVE_UP')]
read_vars += define('HORIZON_READ_GIVE_UP')
probe_host = r'''
#include <assert.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
typedef uint64_t u64;
typedef uint32_t u32;
typedef uint32_t Result;
typedef uintptr_t ULONG_PTR;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define R_FAILED( rc ) ((rc) != 0)
#define R_SUCCEEDED( rc ) ((rc) == 0)
#define Perm_R 1
#define MemAttr_IsIpcMapped 4
#define max( a, b ) ((a) > (b) ? (a) : (b))
#define min( a, b ) ((a) < (b) ? (a) : (b))
typedef struct { u64 addr, size; u32 type, attr, perm; } MemoryInfo;
typedef struct { struct { u64 x; } cpu_gprs[29], pc, far; u32 esr; } ThreadExceptionDump;
#include "horizon_cmem.h"
static unsigned int horizon_locked_read_waits, horizon_locked_read_gave_up, faults, sleeps;
static char traced[300];
static void horizon_fault_trace( const char *message ) { snprintf( traced, sizeof(traced), "%s", message ); }
static void svcSleepThread( u64 ns ) { (void)ns; sleeps++; }
/* The kernel's view: a page lent to IPC, at once or after the first time it
 * is asked about (lent between the probe's question and its read). */
static uintptr_t lent_page;
static int lent_late, lent_asked, lent_for = -1;   /* back after that many questions, if not -1 */
static Result svcQueryMemory( MemoryInfo *info, u32 *page_info, u64 addr )
{
    *page_info = 0;
    info->addr = addr & ~(u64)4095;
    info->size = 4096;
    info->type = 1;
    info->perm = Perm_R;
    info->attr = 0;
    if (lent_page && info->addr == lent_page && (!lent_late || lent_asked++))
    {
        if (lent_for < 0 || lent_asked <= lent_for) info->attr = MemAttr_IsIpcMapped;
        else
        {
            assert( !mprotect( (void *)lent_page, 4096, PROT_READ | PROT_WRITE ) );
            lent_page = 0;
        }
    }
    return 0;
}
''' + read_vars + function(horizon, 'static BOOL horizon_locked_read_fault(') + r'''
/* The exception handler's part: the fault taken as a probe's read, resumed,
 * or sent where the read gave up to. */
static void segv( int sig, siginfo_t *info, void *uc )
{
    ThreadExceptionDump ctx;
    (void)sig; (void)uc;
    memset( &ctx, 0, sizeof(ctx) );
    faults++;
    ctx.esr = 0x24u << 26;
    ctx.far.x = (u64)(uintptr_t)info->si_addr;
    if (!horizon_locked_read_fault( &ctx )) abort();
    if (ctx.pc.x == (ULONG_PTR)longjmp) longjmp( *(jmp_buf *)ctx.cpu_gprs[0].x, (int)ctx.cpu_gprs[1].x );
}
''' + define('CMEM_DIRECT') + define('CMEM_PROBE_RUN') + define('CMEM_WINDOW') + r'''
struct horizon_backing { void *heap_addr; u64 born; };
struct horizon_mapping { void *addr; size_t size; size_t source_offset; struct horizon_backing *backing; };
#define MAPS 3
#define MAP_CHUNKS 16
static unsigned char *guest;
static struct horizon_backing backing;
static struct horizon_mapping maps[MAPS];
static struct cm_store *cmem;
static struct cm_policy cmem_policy;
static uintptr_t cmem_cursor;
static unsigned char *cmem_direct_out;
static struct { unsigned long long young_bytes, skip_raw, skip_hot, skip_reg_raw, skip_reg_hot, busy; } cmem_profile;
static int page_out_marks_lost;
static size_t taken;
static unsigned int taken_runs;
__thread int horizon_program_read_locked;
static void page_out_drain_marks_locked( void ) {}
static u64 armNsToTicks( u64 ns ) { return ns; }
static u64 armGetSystemTick( void ) { return 1; }
static BOOL cmem_usable( const struct horizon_mapping *mapping ) { (void)mapping; return TRUE; }
static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    unsigned int i;
    (void)size;
    for (i = 0; i < MAPS; i++)
        if ((uintptr_t)maps[i].addr + maps[i].size > (uintptr_t)addr) return &maps[i];
    return NULL;
}
static size_t cmem_take_out_locked( struct horizon_mapping *mapping, char *start, size_t size, uint64_t now )
{
    uintptr_t at;
    (void)mapping;
    for (at = (uintptr_t)start; at < (uintptr_t)start + size; at += CM_CHUNK) cm_probe_note( cmem, at, now );
    taken += size;
    taken_runs++;
    return size;
}
static size_t wine_nx_cmem_compress( int which, void *dst, size_t capacity, const void *src, size_t size )
{
    const volatile unsigned char *at = src;
    unsigned char sum = 0;
    size_t i;
    (void)which; (void)dst; (void)capacity;
    for (i = 0; i < size; i++) sum += at[i];   /* reads all of it, as zstd does */
    return sum ? 0 : 0;
}
''' + probe_slice + r'''
static void *seg_alloc( void *ctx ) { (void)ctx; return NULL; }
static void seg_free( void *ctx, void *s ) { (void)ctx; (void)s; }
static const struct cm_segment_ops ops = { seg_alloc, seg_free };
static uintptr_t chunk( unsigned int map, unsigned int c ) { return (uintptr_t)maps[map].addr + (uintptr_t)c * CM_CHUNK; }

int main( void )
{
    unsigned int m, c;
    uint64_t now = 1000 * CM_SECOND_NS;

    guest = mmap( NULL, (MAPS * 2 + 1) * MAP_CHUNKS * CM_CHUNK + CMEM_WINDOW, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 );
    assert( guest != MAP_FAILED );
    guest = (unsigned char *)(((uintptr_t)guest + CMEM_WINDOW - 1) & ~(CMEM_WINDOW - 1));
    backing.heap_addr = guest;
    for (m = 0; m < MAPS; m++)
    {
        /* 1 MB each with 1 MB between: three windows of 2 MB. */
        maps[m].addr = guest + (size_t)m * 2 * MAP_CHUNKS * CM_CHUNK;
        maps[m].size = MAP_CHUNKS * CM_CHUNK;
        maps[m].source_offset = (uintptr_t)maps[m].addr - (uintptr_t)guest;
        maps[m].backing = &backing;
    }
    cmem = calloc( 1, sizeof(*cmem) );
    cmem_direct_out = malloc( CM_STORED_MAX );
    cm_store_init( cmem, &ops, NULL );

    /* Every chunk touched lately: nothing taken, and each passed over once,
     * from the middle of the second mapping round to it again. */
    for (m = 0; m < MAPS; m++)
        for (c = 0; c < MAP_CHUNKS; c++) cm_keep( cmem, cm_record( cmem, chunk( m, c ) ), now + CM_HOT_NS );
    cmem_cursor = chunk( 1, 8 );
    assert( !cmem_probe_locked( SIZE_MAX, 0, now, ~(u64)0 ) );
    assert( cmem_profile.skip_hot == MAPS * MAP_CHUNKS );
    assert( cmem_cursor == chunk( 1, 8 ) );
    /* The next probe goes on from there, and takes what is cold again. */
    now += CM_HOT_NS;
    assert( cmem_probe_locked( SIZE_MAX, 0, now, ~(u64)0 ) == MAPS * MAP_CHUNKS * CM_CHUNK );
    assert( taken == MAPS * MAP_CHUNKS * CM_CHUNK && !cmem_profile.skip_hot );
    puts( "probe: once round from where it began, each chunk looked at once" );

    /* A chunk lent to IPC before the probe: never read, left alone. */
    {
        struct sigaction action;
        memset( &action, 0, sizeof(action) );
        action.sa_sigaction = segv;
        action.sa_flags = SA_SIGINFO | SA_NODEFER;
        assert( !sigaction( SIGSEGV, &action, NULL ) );
        alarm( 20 );   /* a read that waits for ever fails here */
    }
    cm_forget( cmem, (uintptr_t)guest, (size_t)MAPS * 2 * MAP_CHUNKS * CM_CHUNK );
    cmem_cursor = chunk( 0, 0 );
    taken = 0;
    lent_page = chunk( 0, 4 ) + CM_CHUNK / 8;   /* where the sample reads */
    assert( !mprotect( (void *)lent_page, 4096, PROT_NONE ) );
    assert( cmem_probe_locked( SIZE_MAX, 0, now, ~(u64)0 ) == (MAPS * MAP_CHUNKS - 1) * CM_CHUNK );
    assert( !faults && cmem_profile.busy == 1 );
    assert( cm_find( cmem, chunk( 0, 4 ) )->state == CM_KEEP && cm_find( cmem, chunk( 0, 5 ) )->state == CM_PROBED );

    /* Lent between the question and the read: the read waits 2 s at a time,
     * three times, and gives up -- the lock, the mark and the escape back as
     * they were. */
    assert( !mprotect( (void *)lent_page, 4096, PROT_READ | PROT_WRITE ) );
    cm_forget( cmem, (uintptr_t)guest, (size_t)MAPS * 2 * MAP_CHUNKS * CM_CHUNK );
    cmem_cursor = chunk( 0, 0 );
    lent_page = chunk( 0, 6 ) + CM_CHUNK / 8;
    lent_late = 1;
    lent_asked = 0;
    assert( !mprotect( (void *)lent_page, 4096, PROT_NONE ) );
    assert( cmem_probe_locked( SIZE_MAX, 0, now, ~(u64)0 ) == (MAPS * MAP_CHUNKS - 1) * CM_CHUNK );
    assert( faults == HORIZON_READ_GIVE_UP && sleeps == HORIZON_READ_GIVE_UP * 20000 );
    assert( strstr( traced, "gave up after 6 s" ) && cmem_profile.busy == 2 && horizon_locked_read_gave_up == 1 );
    assert( !horizon_program_read_locked && !horizon_program_read_escape && !horizon_program_read_waited );
    assert( cm_find( cmem, chunk( 0, 6 ) )->state == CM_KEEP );

    /* The check of a raw chunk, its page lent as it is compressed: given up too. */
    assert( !mprotect( (void *)lent_page, 4096, PROT_READ | PROT_WRITE ) );
    cm_forget( cmem, (uintptr_t)guest, (size_t)MAPS * 2 * MAP_CHUNKS * CM_CHUNK );
    cmem_cursor = chunk( 0, 0 );
    for (c = 0; c < CM_CHUNK; c++) guest[chunk( 0, 9 ) - (uintptr_t)guest + c] = (unsigned char)rand();
    lent_page = chunk( 0, 9 );   /* not where the sample reads */
    lent_asked = 0;
    faults = 0;
    assert( !mprotect( (void *)lent_page, 4096, PROT_NONE ) );
    cmem_probe_locked( SIZE_MAX, 0, now, ~(u64)0 );
    assert( faults == HORIZON_READ_GIVE_UP && !cmem_raw_tested && cm_find( cmem, chunk( 0, 9 ) )->raw );
    assert( !horizon_program_read_locked && !horizon_program_read_escape );
    assert( !mprotect( (void *)lent_page, 4096, PROT_READ | PROT_WRITE ) );
    memset( (void *)chunk( 0, 9 ), 0, CM_CHUNK );

    /* A page back after one wait: read; the next read counts its waits from
     * none, not from that one. */
    cm_forget( cmem, (uintptr_t)guest, (size_t)MAPS * 2 * MAP_CHUNKS * CM_CHUNK );
    cmem_cursor = chunk( 0, 0 );
    lent_page = chunk( 0, 12 ) + CM_CHUNK / 8;
    lent_asked = 0;
    lent_for = 20001;
    faults = 0;
    assert( !mprotect( (void *)lent_page, 4096, PROT_NONE ) );
    assert( cmem_probe_locked( SIZE_MAX, 0, now, ~(u64)0 ) == MAPS * MAP_CHUNKS * CM_CHUNK );
    assert( faults == 2 && !lent_page );
    cm_forget( cmem, (uintptr_t)guest, (size_t)MAPS * 2 * MAP_CHUNKS * CM_CHUNK );
    cmem_cursor = chunk( 0, 0 );
    lent_page = chunk( 0, 13 ) + CM_CHUNK / 8;
    lent_asked = 0;
    lent_for = -1;
    faults = 0;
    assert( !mprotect( (void *)lent_page, 4096, PROT_NONE ) );
    cmem_probe_locked( SIZE_MAX, 0, now, ~(u64)0 );
    assert( faults == HORIZON_READ_GIVE_UP );
    assert( !mprotect( (void *)lent_page, 4096, PROT_READ | PROT_WRITE ) );
    puts( "probe: a chunk lent to IPC is not read, and a read whose page never comes back gives up" );
    return 0;
}
'''
result = run_host('probe', probe_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
probe_mutants = {
    'round past where it began': ('        if (wrapped && map_end > origin) map_end = origin;\n', ''),
    'read lent to IPC': ('    if (!cmem_readable_locked( addr, CM_CHUNK )) return -1;\n', ''),
    'readable whatever IPC holds': ('            (info.attr & MemAttr_IsIpcMapped) || info.addr + info.size <= addr)',
                                    '            info.addr + info.size <= addr)'),
    'waits for ever': ('if (++horizon_program_read_waited < HORIZON_READ_GIVE_UP || !horizon_program_read_escape) return TRUE;',
                       'return TRUE;'),
    'gives up at once': ('#define HORIZON_READ_GIVE_UP 3', '#define HORIZON_READ_GIVE_UP 1'),
    'the mark left on after giving up': ('    if (setjmp( escape ))\n    {\n        cmem_program_read( -1, NULL );\n        return -1;',
                                         '    if (setjmp( escape ))\n    {\n        return -1;'),
    'the waits never start again': ('    horizon_program_read_waited = 0;\n    horizon_program_read_locked += delta;',
                                    '    horizon_program_read_locked += delta;'),
    'an unreadable chunk taken out': ('                if (chunk) cm_keep( cmem, chunk, now + CM_HOT_NS );\n                cmem_profile.busy++;\n',
                                      '                (void)chunk;\n                continue;\n'),
    'the check of a raw chunk with nowhere to go': ('    if (setjmp( escape ))\n    {\n        cmem_program_read( -1, NULL );\n        return;\n    }\n', ''),
    'the mapping it began in skipped': ('        if (wrapped && map_start >= origin) break;\n        if (wrapped && map_end > origin) map_end = origin;\n',
                                        '        if (wrapped && map_start >= origin) break;\n        if (wrapped && map_end > origin) break;\n'),
}
for name, result in each(probe_mutants.items(), lambda name, change: run_host('probe-' + name.replace(' ', '-'),
        mutate(probe_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}{result.stderr}'
    print(f'mutant fails as it should: {name}')

# The fault handler: a fault that repeats at one address on memory the tree
# says is mapped ends the run with a reason after 256 tries, armed only.
repeats_host = r'''
#include <assert.h>
#include <stdio.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
''' + maybe(horizon, 'static BOOL horizon_fault_repeats(') + r'''
int main( void )
{
    unsigned int i;
    for (i = 0; i < 257; i++) assert( !horizon_fault_repeats( 0x5000123 ) );  /* the first and 256 repeats */
    assert( horizon_fault_repeats( 0x5000123 ) );
    assert( horizon_fault_repeats( 0x5000ff0 ) );          /* the same page */
    assert( !horizon_fault_repeats( 0x7000000 ) );         /* another address starts again */
    for (i = 0; i < 255; i++) assert( !horizon_fault_repeats( 0x7000000 ) );
    assert( !horizon_fault_repeats( 0x5000123 ) );
    puts( "a fault repeating at one address is given up after 256 tries" );
    return 0;
}
'''
result = run_host('repeats', repeats_host)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
repeat_mutants = {
    'repeats never counted': ('    return __atomic_add_fetch( &repeats, 1, __ATOMIC_RELAXED ) > 256;',
                              '    return __atomic_add_fetch( &repeats, 1, __ATOMIC_RELAXED ) > 256 && 0;'),
    'the count never restarts': ('        __atomic_store_n( &repeats, 0, __ATOMIC_RELAXED );\n', ''),
}
for name, result in each(repeat_mutants.items(), lambda name, change: run_host('repeats-' + name.replace(' ', '-'), 
        mutate(repeats_host, name, change))):
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
fault = function(horizon, 'static BOOL horizon_commit_lazy_fault(')
assert ('        else if (handled && __atomic_load_n( &horizon_file_pages_armed, __ATOMIC_RELAXED ) &&\n'
        '                 horizon_fault_repeats( address ))') in fault, 'the handler does not count repeats'

print(f'Compressed memory check passed; scratch in {work}')
