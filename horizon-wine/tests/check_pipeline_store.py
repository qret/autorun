#!/usr/bin/env python3
"""The .nxpipe store and win32u's recorder of pipelines:
dlls/win32u/nx_pipeline_store.c and nx_pipeline_record.c, built on the host
with tests/pipeline_store/codec_stub.c standing in for the codec, under
ASan and UBSan, one scenario per process (tests/pipeline_store/store_test.c).

The files the store writes are read a second way, by the reader here: its
own CRC-32C and XXH64, written from their specifications, check every
record's crc, sequence number and -- for modules -- that the key is the hash
of the code. The store's tear test cuts the file at every byte of its last
three records and expects exactly the whole records before the cut, then an
append after them; the reader here takes the files of every 7th cut and
agrees. Then a crc broken in the middle, a sequence number out of order,
another version or tag, four threads at once, the queue's and the file's
limits, a card failing mid-batch, batching by time and by size, records
queued before the file was read; and the recorder: a handle destroyed and
made again, a device's handles, GPL libraries, fast-linked and incomplete
pipelines, identifiers from an earlier run, the older tags' files. Each
mutant of the two sources must fail."""
from pathlib import Path
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

root = Path(__file__).resolve().parents[2]
win32u = root / 'dlls/win32u'
tests = root / 'horizon-wine/tests/pipeline_store'
cc = os.environ.get('CC') or shutil.which('gcc') or shutil.which('clang') or 'cc'
FLAGS = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fno-omit-frame-pointer', '-pthread']
SOURCES = ('nx_pipeline_store.c', 'nx_pipeline_record.c')
TAG_A = 0x1111222233334444
NEW_PAYLOAD = b'a record added after the cut\0'
GAME = 'Game-0123456789abcdef'
REC_MODULE, REC_GFX, REC_COMPUTE, REC_IDMAP, REC_TAG, REC_INSTANCE, REC_DEVICE = 4, 10, 11, 5, 1, 2, 3

# ---- The second reader ---------------------------------------------------

_crc_table = []
for n in range(256):
    c = n
    for _ in range(8):
        c = (c >> 1) ^ 0x82F63B78 if c & 1 else c >> 1
    _crc_table.append(c)


def crc32c(data, crc=0):
    crc ^= 0xFFFFFFFF
    for b in data:
        crc = _crc_table[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


M64 = (1 << 64) - 1
P1, P2, P3, P4, P5 = (0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x85EBCA77C2B2AE63,
                      0x27D4EB2F165667C5)


def _rotl(x, r):
    return ((x << r) | (x >> (64 - r))) & M64


def _round(acc, lane):
    return (_rotl((acc + lane * P2) & M64, 31) * P1) & M64


def xxh64(data, seed):
    n, p = len(data), 0
    if n >= 32:
        v = [(seed + P1 + P2) & M64, (seed + P2) & M64, seed & M64, (seed - P1) & M64]
        while p + 32 <= n:
            for i in range(4):
                v[i] = _round(v[i], struct.unpack_from('<Q', data, p + 8 * i)[0])
            p += 32
        h = (_rotl(v[0], 1) + _rotl(v[1], 7) + _rotl(v[2], 12) + _rotl(v[3], 18)) & M64
        for i in range(4):
            h = ((h ^ _round(0, v[i])) * P1 + P4) & M64
    else:
        h = (seed + P5) & M64
    h = (h + n) & M64
    while p + 8 <= n:
        h = (_rotl(h ^ _round(0, struct.unpack_from('<Q', data, p)[0]), 27) * P1 + P4) & M64
        p += 8
    if p + 4 <= n:
        h = (_rotl(h ^ ((struct.unpack_from('<I', data, p)[0] * P1) & M64), 23) * P2 + P3) & M64
        p += 4
    while p < n:
        h = (_rotl(h ^ ((data[p] * P5) & M64), 11) * P1) & M64
        p += 1
    h ^= h >> 33
    h = (h * P2) & M64
    h ^= h >> 29
    h = (h * P3) & M64
    h ^= h >> 32
    return h


def key_of(record_type, data):
    return xxh64(data, record_type) or 1


def parse(data, tag=None):
    """(records, sound end): records as (type, key, payload, end), up to the
    first that is not whole, has not its crc or not the next number."""
    if len(data) < 32:
        return None, 0
    magic, version, header_size, tag_hash, flags, crc = struct.unpack_from('<8sIIQII', data, 0)
    if magic != b'NXPIPE\0\0' or crc != crc32c(data[:28]) or version != 1 or header_size != 32:
        return None, 0
    if tag is not None and tag_hash != tag:
        return None, 0
    records, offset = [], 32
    while offset + 24 <= len(data):
        rtype, size, key, seq, crc = struct.unpack_from('<IIQII', data, offset)
        if seq != len(records) or not 0 < rtype < 12 or offset + 24 + size > len(data):
            break
        payload = data[offset + 24:offset + 24 + size]
        if crc32c(payload, crc32c(data[offset:offset + 20])) != crc:
            break
        records.append((rtype, key, payload, offset + 24 + size))
        offset += 24 + size
    return records, offset


def record_bytes(rtype, key, seq, payload):
    head = struct.pack('<IIQI', rtype, len(payload), key, seq)
    return head + struct.pack('<I', crc32c(payload, crc32c(head))) + payload

# ---- Building and running -------------------------------------------------


# A mutant may leave a variable unused; that is not what it tests.
MUTANT_FLAGS = ['-Wno-unused-variable', '-Wno-unused-but-set-variable', '-Wno-empty-body', '-Wno-unused-function']


def build(where, changes, cache_root):
    (where / 'win32u').mkdir(parents=True)
    for name in ('nx_pipeline.h', 'nx_pipeline_store.h') + SOURCES:
        text = (win32u / name).read_text(encoding='utf-8')
        for old, new in changes.get(name, ()):
            assert text.count(old) == 1, (name, old)
            text = text.replace(old, new)
        (where / 'win32u' / name).write_text(text, encoding='utf-8')
    built = subprocess.run([cc, *FLAGS, *(MUTANT_FLAGS if changes else []), f'-DNXP_CACHE_ROOT="{cache_root}"', '-I' + str(where / 'win32u'),
                            '-I' + str(tests), *[str(where / 'win32u' / s) for s in SOURCES],
                            str(tests / 'codec_stub.c'), str(tests / 'store_test.c'), '-Wl,--wrap=clock_gettime', '-o',
                            str(where / 'store_test')],
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return where / 'store_test'


def build_real(where, changes, cache_root):
    """The recorder with the real codec and Wine's headers."""
    (where / 'win32u').mkdir(parents=True)
    for name in ('nx_pipeline.h', 'nx_pipeline_store.h', 'nx_pipeline_structs.h', 'nx_pipeline_codec.c') + SOURCES:
        text = (win32u / name).read_text(encoding='utf-8')
        for old, new in changes.get(name, ()):
            assert text.count(old) == 1, (name, old)
            text = text.replace(old, new)
        (where / 'win32u' / name).write_text(text, encoding='utf-8')
    built = subprocess.run([cc, *FLAGS, *(MUTANT_FLAGS if changes else []), '-Wno-missing-field-initializers',
                            '-D__SWITCH__', '-D_WIN64', '-DWINE_UNIX_LIB', '-D__WINESRC__', f'-DNXP_CACHE_ROOT="{cache_root}"',
                            '-I' + str(where / 'win32u'), '-I' + str(root / 'include'),
                            *[str(where / 'win32u' / s) for s in SOURCES + ('nx_pipeline_codec.c',)],
                            str(tests / 'codec_rec_test.c'), '-lzstd', '-o', str(where / 'codec_rec_test')],
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return where / 'codec_rec_test'


def check_real(binary, cache_root):
    """Two runs of a game; the file read back as the prebuild will."""
    shutil.rmtree(cache_root, ignore_errors=True)
    path = store_file(cache_root, '3.1.1-autorun')
    must(binary, 'one', path)
    must(binary, 'two', path)


def run(binary, *args, timeout=300):
    result = subprocess.run([str(binary), *map(str, args)], capture_output=True, text=True, timeout=timeout,
                            env=dict(os.environ, ASAN_OPTIONS='detect_leaks=1'))
    return result.returncode == 0, result.stdout + result.stderr


def must(binary, *args):
    ok, out = run(binary, *args)
    assert ok, f'{args[0]} failed:\n{out[-3000:]}'
    return out


def store_file(cache_root, tag):
    return Path(cache_root) / 'pipelines' / GAME / f'{tag}.nxpipe'


def check_all(binary, work, cache_root):
    """Every scenario; raises at the first that does not hold."""
    must(binary, 'tag-make')
    must(binary, 'basic', work / 'basic.nxpipe')

    ref = work / 'ref.nxpipe'
    must(binary, 'make', ref, 12)
    data = ref.read_bytes()
    records, end = parse(data, TAG_A)
    assert records is not None and len(records) == 12 and end == len(data), 'the reference file is not whole'
    for rtype, key, payload, _ in records:
        assert key == key_of(rtype, payload), 'a key is not the hash of its payload'
    ends = [r[3] for r in records]
    out = must(binary, 'tear-all', ref, work / 'torn', *ends)
    assert 'torn at' in out
    kept = sorted(work.glob('torn.*'))
    assert len(kept) >= 20, 'too few torn files kept'
    for path in kept:
        cut = int(path.suffix[1:])
        torn, end = parse(path.read_bytes(), TAG_A)
        whole = sum(1 for e in ends if e <= cut)
        assert torn is not None and len(torn) == whole + 1, (cut, len(torn or []), whole)
        assert torn[-1][2] == NEW_PAYLOAD and end == path.stat().st_size
        assert path.read_bytes()[:ends[whole - 1] if whole else 32] == data[:ends[whole - 1] if whole else 32]
    must(binary, 'tear-header', work / 'header.nxpipe')

    # A crc broken in record 5: the four before it are the file.
    broken = bytearray(data)
    broken[ends[4] + 30] ^= 0x40
    (work / 'crc.nxpipe').write_bytes(broken)
    must(binary, 'reopen', work / 'crc.nxpipe', 5, ends[4])
    after, _ = parse((work / 'crc.nxpipe').read_bytes(), TAG_A)
    assert [r[:3] for r in after[:5]] == [r[:3] for r in records[:5]] and after[5][2] == NEW_PAYLOAD
    # Record 7 with a sound crc but the wrong number.
    rtype, key, payload, _ = records[7]
    renumbered = data[:ends[6]] + record_bytes(rtype, key, 99, payload) + data[ends[7]:]
    (work / 'seq.nxpipe').write_bytes(renumbered)
    must(binary, 'reopen', work / 'seq.nxpipe', 7, ends[6])
    # Another format version, a file that is not ours.
    header = bytearray(data[:32])
    struct.pack_into('<I', header, 8, 2)
    struct.pack_into('<I', header, 28, crc32c(bytes(header[:28])))
    (work / 'version.nxpipe').write_bytes(bytes(header) + data[32:])
    must(binary, 'reopen', work / 'version.nxpipe', 0, 0)
    (work / 'other.nxpipe').write_bytes(b'not a file of pipelines at all, but long enough' * 3)
    must(binary, 'reopen', work / 'other.nxpipe', 0, 0)
    must(binary, 'anew-tag', work / 'anew.nxpipe')

    must(binary, 'threads', work / 'threads.nxpipe')
    many, end = parse((work / 'threads.nxpipe').read_bytes(), TAG_A)
    assert len(many) == 900 and len({(r[0], r[1]) for r in many}) == 900
    must(binary, 'queue-limit', work / 'queue.nxpipe')
    must(binary, 'file-limit', work / 'full.nxpipe')
    must(binary, 'write-fail', work / 'fail.nxpipe', 0)
    must(binary, 'write-fail', work / 'half.nxpipe', 1)
    must(binary, 'batch', work / 'batch.nxpipe')
    must(binary, 'before-read', work / 'early.nxpipe')
    must(binary, 'deep-pack', work / 'deep.nxpipe')
    must(binary, 'no-realtime', work / 'clock.nxpipe')
    early, _ = parse((work / 'early.nxpipe').read_bytes(), TAG_A)
    assert len(early) == 31 and early[-1][0] == REC_MODULE and early[-1][2][:2] == b'Z\x03'
    assert early[-1][1] == key_of(REC_MODULE, early[-1][2][2:]), 'a module\'s key is not the hash of its code'

    # The recorder.
    shutil.rmtree(cache_root, ignore_errors=True)
    must(binary, 'rec-off')
    must(binary, 'rec-handles')
    shutil.rmtree(cache_root, ignore_errors=True)
    out = must(binary, 'rec-pipelines')
    recorded, end = parse(store_file(cache_root, 'Sarek-1.14.1').read_bytes(), xxh64(b'Sarek-1.14.1', REC_TAG) or 1)
    assert recorded is not None and end == store_file(cache_root, 'Sarek-1.14.1').stat().st_size
    types = [r[0] for r in recorded]
    assert types[:4] == [REC_TAG, REC_INSTANCE, REC_DEVICE, REC_MODULE], types
    assert types.count(REC_GFX) == 3 and types.count(REC_COMPUTE) == 1 and types.count(REC_MODULE) == 2, types
    # The compute pipeline's inline module comes before it.
    assert types.index(REC_COMPUTE) == types.index(REC_MODULE, 4) + 1, types
    for rtype, key, payload, _ in recorded:
        if rtype == REC_MODULE:
            assert payload[:2] == b'Z\x03' and key == key_of(REC_MODULE, payload[2:])
        else:
            assert key == key_of(rtype, payload)
    assert recorded[0][2].startswith(b'TAG:Sarek-1.14.1\0UnrealEngine\0')
    shutil.rmtree(cache_root, ignore_errors=True)
    must(binary, 'rec-ident1')
    must(binary, 'rec-ident2')
    must(binary, 'rec-ident-wait')

    game = Path(cache_root) / 'pipelines' / GAME
    shutil.rmtree(cache_root, ignore_errors=True)
    game.mkdir(parents=True)
    now = time.time()
    for name, age in (('old.nxpipe', 300), ('mid.nxpipe', 100), ('older.nxpipe', 200), ('notes.txt', 400)):
        (game / name).write_bytes(b'x')
        os.utime(game / name, (now - age, now - age))
    must(binary, 'rec-prune')
    left = sorted(p.name for p in game.iterdir())
    assert left == ['3.1.1-autorun.nxpipe', 'mid.nxpipe', 'notes.txt'], left


STORE = 'nx_pipeline_store.c'
RECORD = 'nx_pipeline_record.c'
MUTANTS = {
    'crc not checked': {STORE: [('if (!ret || crc != record.crc32c) break;', 'if (!ret) break;')]},
    'sequence not checked': {STORE: [('if (record.seq != store->seq || ', 'if (')]},
    'broken tail not cut': {STORE: [('        if (ftruncate( store->fd, store->end ))\n            store_log',
                                     '        if (0)\n            store_log')]},
    'no header for a new file': {STORE: [('    if (store->fresh)\n    {\n        struct nxp_file_header header;',
                                          '    if (0)\n    {\n        struct nxp_file_header header;')]},
    'a key in the file written again': {STORE: [('        if (in_file) goto next;', '')]},
    'a key queued twice': {STORE: [('    if (store_find( store, item->type, item->key )) ret = NXP_SKIP;\n    else if',
                                    '    if'),
                                   ('    if (nxp_store_has( store, type, key )) return NXP_SKIP;\n', '')]},
    'queue without limit': {STORE: [('else if (store->queued_bytes + bytes > queue_max)', 'else if (0)')]},
    'file without limit': {STORE: [('else if (store->ready && store->end + store->queued_bytes + bytes > file_max)',
                                    'else if (0)'),
                                   ('        if ((store->fresh ? NXP_FILE_HEADER_SIZE : store->end) + store->batch_size',
                                    '        if (0 && (store->fresh ? NXP_FILE_HEADER_SIZE : store->end) + store->batch_size')]},
    'every record written at once': {STORE: [('now - store->first_queued_ms >= batch_ms', 'now >= store->first_queued_ms')]},
    'no batch by size': {STORE: [('                      store->queued_bytes >= batch_bytes || now', '                      now')]},
    'a failed write not cut back': {STORE: [('        if (!store->fresh && ftruncate( store->fd, store->end )) '
                                             'store->cut_pending = 1;\n', '')]},
    'writing on after a failure': {STORE: [('        store_stop( store, 1 );\n    }\n    store->batch_size = 0;',
                                            '    }\n    store->batch_size = 0;')]},
    'a small stack for the store\'s thread': {STORE: [('pthread_attr_setstacksize( &attr, 256 * 1024 );', 'pthread_attr_setstacksize( &attr, 64 * 1024 );')]},
    'a deadline of a refused clock waited for': {STORE: [('                if (clock_gettime( CLOCK_REALTIME, &deadline ))\n',
                                                         '                clock_gettime( CLOCK_REALTIME, &deadline );\n                if (0)\n')]},
    'identifiers of the file not kept': {STORE: [('                entry->value = map.module_key;', '                ;')]},
    'destroyed handle kept': {RECORD: [('if ((entry = rec_handle_find( type, handle ))) rec_handle_remove( entry );',
                                        'if ((entry = rec_handle_find( type, handle ))) (void)entry;')]},
    'device handles kept': {RECORD: [('if (rec_handles[i].used == 1 && rec_handles[i].device == device) '
                                      'rec_handle_remove( &rec_handles[i] );', '(void)i;')]},
    'fast-linked recorded': {RECORD: [('    ctx.user = &encode;\n', '    ctx.user = &encode;\n    ctx.flags = NXP_ENCODE_ALL;\n')]},
    'libraries not in the table': {RECORD: [('if (key && type == NXP_REC_GFX) rec_handle_put(', 'if (0) rec_handle_put(')]},
    'stage code dropped': {RECORD: [('    if (!size || nxp_store_has( rec_store, NXP_REC_MODULE, key )) return;',
                                     '    return;')]},
    'earlier identifiers not looked up': {RECORD: [('    if (!(key = nxp_store_identifier( rec_store, identifier, size, 0 )) && !ready)',
                                                    '    if (!(key = 0) && !ready)')]},
    'identifiers waited for under the lock': {RECORD: [
        ('    if (!(key = nxp_store_identifier( rec_store, identifier, size, 0 )) && !ready)',
         '    if (!(key = nxp_store_identifier( rec_store, identifier, size, 1 )) && !ready)')]},
    'a pipeline by identifier not tried again': {RECORD: [
        ('            if (rec_store == store) key = rec_encode( type, create_info, NULL );\n', '')]},
    'an unread identifier taken for no code': {RECORD: [('    else if (status == NXP_NO_CODE && encode.unready && unready) *unready = 1;\n',
                                                         '')]},
    'older tags kept': {RECORD: [('else if (strcmp( entry->d_name, newest ) && !unlink( path ))', 'else if (0)')]},
    'the tag before removed too': {RECORD: [('else if (strcmp( entry->d_name, newest ) && !unlink( path ))',
                                             'else if (!unlink( path ))')]},
    'recording after the exit': {RECORD: [('__atomic_store_n( &rec_state, -1, __ATOMIC_RELEASE );',
                                           '__atomic_store_n( &rec_state, 0, __ATOMIC_RELEASE );')]},
    'pipelines by identifier not counted': {RECORD: [('    encode->by_identifier = 1;\n', '')]},
    'time not counted': {RECORD: [('    __atomic_add_fetch( &wine_nx_vk_record_ns, rec_now_ns() - start, __ATOMIC_RELAXED );',
                                   '    (void)start;')]},
    'modules after their pipeline': {RECORD: [
        ('        /* The modules first: the prebuild reads in order. */\n        for (i = 0; i < encode.count; i++)\n'
         '        {\n            nxp_store_add_deferred( rec_store, NXP_REC_MODULE, encode.modules[i].key, encode.modules[i].code,\n'
         '                                    encode.modules[i].size, rec_pack_module );\n            encode.modules[i].code = NULL;\n'
         '        }\n        if (nxp_store_add( rec_store, type, key, buf.data, buf.size ) == NXP_OK',
         '        int added = nxp_store_add( rec_store, type, key, buf.data, buf.size );\n        for (i = 0; i < encode.count; i++)\n'
         '        {\n            nxp_store_add_deferred( rec_store, NXP_REC_MODULE, encode.modules[i].key, encode.modules[i].code,\n'
         '                                    encode.modules[i].size, rec_pack_module );\n            encode.modules[i].code = NULL;\n'
         '        }\n        if (added == NXP_OK')]},
}

# The ones the real codec's records must catch too.
REAL_MUTANTS = ('modules after their pipeline', 'earlier identifiers not looked up', 'libraries not in the table')


def main():
    work = Path(tempfile.mkdtemp(prefix='pipeline-store-'))
    try:
        cache_root = work / 'cache'
        binary = build(work / 'real', {}, cache_root)
        files = work / 'files'
        files.mkdir()
        check_all(binary, files, cache_root)
        print('pipeline store: torn at every byte of the last three records, crc, sequence, version, tag, '
              'threads, limits, failed writes, batches; recorder: handles, devices, libraries, identifiers, tags')
        failed = []
        real_root = work / 'real-codec' / 'cache'
        check_real(build_real(work / 'real-codec', {}, real_root), real_root)
        print('pipeline store with the real codec: two runs, every record decoded from the ones above it and '
              'encoded back the same')
        for i, name in enumerate(REAL_MUTANTS):
            where = work / f'real-mutant{i}'
            try:
                mutant = build_real(where, MUTANTS[name], where / 'cache')
            except AssertionError as error:
                failed.append(f'{name}: does not build with the real codec: {str(error)[:300]}')
                continue
            try:
                check_real(mutant, where / 'cache')
            except (AssertionError, subprocess.TimeoutExpired):
                print(f'mutant fails as it should: {name} (real codec)')
                continue
            failed.append(f'mutant survived the real codec: {name}')
        for i, (name, changes) in enumerate(MUTANTS.items()):
            where = work / f'mutant{i}'
            mutant_root = where / 'cache'
            try:
                mutant = build(where, changes, mutant_root)
            except AssertionError as error:
                failed.append(f'{name}: does not build: {str(error)[:300]}')
                continue
            (where / 'files').mkdir()
            try:
                check_all(mutant, where / 'files', mutant_root)
            except (AssertionError, subprocess.TimeoutExpired):
                print(f'mutant fails as it should: {name}')
                continue
            failed.append(f'mutant survived: {name}')
        if failed:
            for line in failed:
                print('FAIL', line)
            return 1
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print('check_pipeline_store: ok (%d mutants caught)' % (len(MUTANTS) + len(REAL_MUTANTS)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
