#!/usr/bin/env python3
"""Mesa's shader cache written to the card in chunks (source/sd_cache.c,
sd_shader_folder, wine_nx_sd_cache_tick; sd_write_buffer.h,
sd_write_chunk_due; runtime.c, report_mesa_cache_writes).

tests/sd_cache_device.c (shader-chunks) replays Mesa's way of adding 3000
shaders to its cache file -- a seek to the end, the position asked for, the
entry in newlib's 1 KB pieces -- with the runtime's send every 13 shaders and
a shader read back every 500: before this change each shader was a request to the card
(the seek to the end sent what was held), now the requests go by the chunk.
Every byte lands where Mesa's positions said; less than a chunk goes after 10
sends, a chunk at the next; an index reaches the card after the shader file
it names (Mesa never writes again a shader its index has), also when its
window of 1 MB is full or a write of its own is large; a read, a second open, the close and the exit's
send take all of it; a file not appended to, a file outside the folder, a
read-only open and shader-cache-writes-held false are as before. Mutants of
each safeguard must fail, and the runtime's calls are checked in its text."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fno-omit-frame-pointer', '-pthread',
         '-Wno-deprecated-declarations', '-Wno-sign-compare']
TESTS = ('shader-chunks', 'append-held', 'held-write', 'shared-write', 'append', 'held-during-open')
SOURCES = ('sd_stat_cache.h', 'sd_cache.c', 'sd_read_cache.h', 'sd_write_buffer.h', 'config_json.h')


def tree(where, changes):
    (where / 'source').mkdir(parents=True)
    for name in SOURCES:
        text = (wine / 'source' / name).read_text()
        for old, new in changes.get(name, ()):
            assert text.count(old) == 1, (name, old)
            text = text.replace(old, new)
        (where / 'source' / name).write_text(text)
    shutil.copytree(wine / 'tests' / 'sd-cache-shims', where / 'tests' / 'sd-cache-shims')
    shutil.copy(wine / 'tests' / 'sd_cache_device.c', where / 'tests' / 'sd_cache_device.c')


def run(where, extra=()):
    tests = where / 'tests'
    device = where / 'device'
    built = subprocess.run([cc, *flags, '-fsanitize=address,undefined', *extra, '-I' + str(tests / 'sd-cache-shims'),
                            str(tests / 'sd_cache_device.c'), '-o', str(device)], capture_output=True, text=True)
    if built.returncode:
        return False, built.stderr
    out, ok = [], True
    for name in TESTS:
        try:
            result = subprocess.run([str(device), name], capture_output=True, text=True, timeout=300)
        except subprocess.TimeoutExpired:
            out.append(f'{name}: timed out\n')
            ok = False
            continue
        out.append(result.stdout)
        if result.returncode:
            out.append(result.stderr[-1500:])
        ok = ok and result.returncode == 0
    return ok, ''.join(out)


# The runtime: the folder named before Mesa opens it, the periodic send by
# chunks, everything sent and counted before the exit's line; the [PROGRESS]
# fields in mesa_cache_queue.c.
runtime = (wine / 'source' / 'runtime.c').read_text()
queue = (wine / 'source' / 'mesa_cache_queue.c').read_text()


def runtime_checks(text, queue_text):
    setup = text[text.index('static void runtime_shader_cache_setup( int on_card )'):]
    setup = setup[:setup.index('\n}\n')]
    if not (setup.index('setenv( "MESA_SHADER_CACHE_DIR"') <
            setup.find('wine_nx_sd_cache_shader_folder( shader_cache_dir( SHADER_CACHE_MESA ) )')):
        return False
    if 'log_flusher_at( WATCH_PHASE_SD_FLUSH );\n        wine_nx_sd_cache_tick();' not in text:
        return False
    report = text[text.index('static void report_mesa_cache_writes( void )'):]
    report = report[:report.index('\n}\n')]
    if not (0 <= report.find('wine_nx_sd_cache_flush();') < report.index('log_flushed( "[MESA] shader cache on the card')):
        return False
    out = text[text.index('static void write_out_mesa_cache( void )'):]
    out = out[:out.index('\n}\n')]
    if not (0 <= out.find('left = wine_nx_mesa_cache_drain(') < out.find('    report_mesa_cache_writes();\n')
            < out.index('if (!wine_nx_mesa_cache_write_out)')):
        return False
    return ' mesa_sd_calls=%u mesa_sd_writes=%u mesa_sd_ms=%llu' in queue_text


assert runtime_checks(runtime, queue), 'the runtime does not call the chunked sends where it should'
text_mutants = {
    'the folder never named': (runtime.replace('wine_nx_sd_cache_shader_folder( shader_cache_dir( SHADER_CACHE_MESA ) )',
                                               '1', 1), queue),
    'the periodic send takes everything': (runtime.replace(
        'log_flusher_at( WATCH_PHASE_SD_FLUSH );\n        wine_nx_sd_cache_tick();',
        'log_flusher_at( WATCH_PHASE_SD_FLUSH );\n        wine_nx_sd_cache_flush();', 1), queue),
    'counted before what is held is sent': (runtime.replace(
        '    unsigned int calls, writes, kept;\n\n    wine_nx_sd_cache_flush();\n',
        '    unsigned int calls, writes, kept;\n\n', 1), queue),
    'the exit\'s line before the queue is written': (runtime.replace(
        '    report_mesa_cache_writes();\n    if (!wine_nx_mesa_cache_write_out)',
        '    if (!wine_nx_mesa_cache_write_out)', 1), queue),
    'no [PROGRESS] fields': (runtime, queue.replace(' mesa_sd_calls=%u mesa_sd_writes=%u mesa_sd_ms=%llu',
                                                    ' mesa_sd=%u/%u/%llu', 1)),
}
for name, (text, queue_text) in text_mutants.items():
    assert (text, queue_text) != (runtime, queue), f'mutant did not apply: {name}'
    assert not runtime_checks(text, queue_text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

mutants = {
    'a seek to the end sends what is held': {'sd_cache.c': [(
        '            if (file && file->shader_cache && file->append && !file->shared)',
        '            if (0)')]},
    'a file not appended to kept at the end': {'sd_cache.c': [(
        '            if (file && file->shader_cache && file->append && !file->shared)',
        '            if (file && file->shader_cache && !file->shared)')]},
    'the periodic send takes every byte': {'sd_cache.c': [(
        '        if ((file = sd_cache_find( sd_cache_files, wb->key )) && file->shader_cache &&\n'
        '            !sd_write_chunk_due( wb, SD_SHADER_CHUNK, SD_SHADER_TICKS ))\n            continue;\n', '')]},
    'what waits is never sent': {'sd_write_buffer.h': [(
        '|| ++wb->age >= ticks) return 1;', ') return 1;')]},
    'a chunk waits for its time': {'sd_write_buffer.h': [(
        'if (wb->dirty_to - wb->dirty_from >= chunk || ++wb->age >= ticks)', 'if (++wb->age >= ticks)')]},
    'the age kept after a send': {'sd_write_buffer.h': [(
        '    wb->dirty_from = wb->dirty_to = 0;\n    wb->age = 0;\n    return 0;',
        '    wb->dirty_from = wb->dirty_to = 0;\n    return 0;')]},
    'the setting ignored': {'sd_cache.c': [(
        'file->shader_cache = sd_shader_hold && writable &&', 'file->shader_cache = writable &&')]},
    'a read-only open taken for the writer': {'sd_cache.c': [(
        'file->shader_cache = sd_shader_hold && writable &&', 'file->shader_cache = sd_shader_hold &&')]},
    'a folder of a longer name taken': {'sd_read_cache.h': [(
        "        if (!*folder) return !*path || *path == '/';", '        if (!*folder) return 1;')]},
    'an index sent before its shaders': {'sd_cache.c': [(
        '    if (!sd_write_dirty( wb )) return;\n    sd_cache_shaders_before_index_locked( r, wb );\n',
        '    if (!sd_write_dirty( wb )) return;\n')]},
    'an index closed before its shaders': {'sd_cache.c': [(
        '    if (sd_write_dirty( wb )) sd_cache_shaders_before_index_locked( r, wb );\n', '')]},
    'an index sent by its full window before its shaders': {'sd_cache.c': [(
        '                if (jump && file->shader_index) sd_cache_shaders_before_key_locked( r, fd );\n', '')]},
    'an index written straight before its shaders': {'sd_cache.c': [(
        '    if (!held && file && file->shader_index) sd_cache_shaders_before_key_locked( r, fd );\n', '')]},
    'an index taken for shaders': {'sd_cache.c': [(
        'file->shader_index = file->shader_cache && sd_cache_foz_index( path );', 'file->shader_index = 0;')]},
    'every file of the folder an index': {'sd_read_cache.h': [(
        '        if (c != suffix[i]) return 0;\n', '')]},
    'the card\'s requests not counted': {'sd_cache.c': [(
        'return sd_cache_base_write( ctx, key, buf, size, file && file->shader_cache );',
        'return sd_cache_base_write( ctx, key, buf, size, 0 );')]},
    'the program\'s calls not counted': {'sd_cache.c': [(
        '        if ((shader = file->shader_cache)) __atomic_add_fetch( &wine_nx_sd_shader_calls, 1, __ATOMIC_RELAXED );\n',
        '        shader = file->shader_cache;\n')]},
}

work = Path(tempfile.mkdtemp(prefix='sd-shader-chunks-', dir=os.environ.get('TMPDIR')))
try:
    tree(work / 'real', {})
    ok, out = run(work / 'real')
    print(out, end='')
    assert ok, 'the tests fail on the source as it is'
    for i, (name, changes) in enumerate(mutants.items()):
        where = work / f'mutant{i}'
        tree(where, changes)
        ok, _ = run(where, ('-Wno-unused-parameter', '-Wno-unused-variable', '-Wno-unused-but-set-variable',
                            '-Wno-unused-function'))
        assert not ok, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('check_sd_shader_chunks: ok')
