#!/usr/bin/env python3
"""Game fixes in memory (dlls/ntdll/unix/horizon_game_fix.h,
Mewgenics'
growth factor counted in integers in its image after it is mapped, not read
from an xmm register FEX loses now and then -- at every place the generator
(scripts/mewgenics-gamefix-table.py) proves the same; and
its pools' chunk, 64 MB of addresses reserved at a
time, not 1 GB.

Builds horizon-wine/tests/game_fix.c against the header, then against
mutants of it, each of which must fail: the fix applied in part, to another
build, with a wrong instruction, at a wrong place, past the view, or with the
switch off; a pool's chunk left at 1 GB or too small, on the wrong store, or
a pool left out. And
where it is called: virtual.c's map_image_into_view after the relocations,
before the protections; the runtime's switch (game-fix=0, game-fix-off.txt)
set before the game's image is mapped."""
from pathlib import Path
import os
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
header = (unix / 'horizon_game_fix.h').read_text()
test = (root / 'horizon-wine/tests/game_fix.c').read_text()
virtual = (unix / 'virtual.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
console = (root / 'horizon-wine/check-runtime-console.sh').read_text()
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='game-fix.', dir=os.environ.get('TMPDIR')))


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


# Where: after the relocations, before the protections, for the Switch only.
view = function(virtual, 'static NTSTATUS map_image_into_view(')
relocated = view.index('process_relocation_block(')
assert view.index('/* relocate to dynamic base */') < relocated < \
    view.index('wine_nx_game_fix( nt_name, ptr, total_size, nt );') < view.index('/* set the image protections */', relocated)
# a flat image returns before the relocations: none of the game's is one
assert view.count('wine_nx_game_fix(') == 1
assert '#ifdef __SWITCH__\n    /* A known game\'s fix in memory' in view
assert '#ifdef __SWITCH__\n#include "horizon_game_fix.h"\n#endif' in virtual
caller = function(virtual, 'static void wine_nx_game_fix(')
assert 'nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC' in caller
assert '!horizon_game_fix_mode, line, sizeof(line) ) != HORIZON_GAME_FIX_NONE' in caller
assert 'int horizon_game_fix_mode = 1;' in virtual
# The switch: on unless game-fix=0 (or off) or game-fix-off.txt, given before the game starts.
assert 'runtime_game_fix = 1;' in runtime
assert 'launcher_kv_get( &kv, "game-fix", fix, sizeof(fix) )' in runtime
assert 'runtime_game_fix = strcmp( fix, "0" ) && strcasecmp( fix, "off" );' in runtime
assert '"%.*sgame-fix-off.txt"' in runtime
assert 'if (&horizon_game_fix_mode) horizon_game_fix_mode = runtime_game_fix;' in runtime
assert runtime.index('horizon_game_fix_mode = runtime_game_fix;') < runtime.index('wine_nx_loader_attach_main()')
assert 'check_game_fix.py' in console


def run(name, text, quick=True):
    tree = work / name.replace(' ', '-')
    tree.mkdir()
    (tree / 'horizon_game_fix.h').write_text(text)
    (tree / 'test.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-fno-omit-frame-pointer', f'-I{tree}', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=300,
                              env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0',
                                       WINE_NX_GAME_FIX_QUICK='1' if quick else '0'))
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([], 1, '', 'timed out')


# the whole of 2^32 once; the mutants change no arithmetic
result = run('original', header, quick=False)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
# Only the game's file catches a place moved or given another pattern. Without
# it the test goes on and those mutants are not counted: the runtime compares
# every place with the image before it changes any, so a wrong place costs the
# fix, not the game.
have_game = "the game's file: not here" not in result.stdout
if not have_game:
    print("the game's file is not here: the places are not compared with Mewgenics.exe "
          "(WINE_NX_MEWGENICS_EXE names it)")

pool = re.search(r'/\* (\d+): pool: ', header)                     # the pools' chunk, its pattern
first = re.search(r'\{ (0x[0-9a-f]+), (?!%s \})(\d+) \},' % pool.group(1), header)  # the first, not a pool
ones = re.search(r'\{ 0x1140a00, (\d+) \},', header)                # the 4 x 1.0f, checked only
grow = '"\\x0f\\x57\\xc0\\x48\\x8d\\x34\\x40\\x48\\xd1\\xee\\x0f\\x1f\\x80\\x00\\x00\\x00\\x00" ),'  # rsi = rax * 1.5
reserve = '\\x33\\xc0\\xeb\\x3a" ),'                                  # the end of a reserve's head: xor eax, eax; jmp
sixty = re.search(r'\{ 0x113fd90, (\d+) \},', header)              # 60.0 the swf clamp reads, checked only
clamp = '"\\xf2\\x0f\\x58\\x73\\x30\\xf2\\x0f\\x5d\\x35\\xc7\\x75\\x79\\x00\\xf2\\x0f\\x11\\x73\\x30\\x33\\xf6" ),'
assert first and ones and sixty and grow in header and reserve in header and clamp in header
# the pools' chunk: 1 GB in the file, 64 MB fixed; the first pool's place, at its initializer's immediate
chunk = '"\\x00\\x00\\x00\\x40",\n                      "\\x00\\x00\\x00\\x04" ),'
first_pool = re.search(r'\{ (0x[0-9a-f]+), %s \},' % pool.group(1), header)
assert chunk in header and first_pool
mutants = {
    # each place fixed as it is checked: a build that differs in one place is fixed in the others
    'not all or nothing': (
        '            if (!pattern || place->rva > size || pattern->size > size - place->rva ||\n'
        '                memcmp( base + place->rva, pattern->before, pattern->size ))\n            {',
        '            if (!pattern || place->rva > size || pattern->size > size - place->rva ||\n'
        '                memcmp( base + place->rva, pattern->before, pattern->size )) continue;\n            if (0)\n            {'),
    # any image whose bytes match is taken for the build
    'no build check': ('        int known = time_date_stamp == fix->time_date_stamp && size_of_image == fix->size_of_image;',
                       '        int known = 1;'),
    'no SizeOfImage check': ('        int known = time_date_stamp == fix->time_date_stamp && size_of_image == fix->size_of_image;',
                             '        int known = time_date_stamp == fix->time_date_stamp;'),
    # the switch ignored
    'no switch': ('        if (off)\n', '        if (off && 0)\n'),
    # lea rsi, [rax + rax*4]: a wrong factor
    'wrong replacement: scale': (grow, grow.replace('\\x34\\x40', '\\x34\\x80')),
    # shr rsi written as shr rdi: the destination left as it was, another changed
    'wrong replacement: register': (grow, grow.replace('\\xd1\\xee', '\\xd1\\xef')),
    # xor ecx, ecx in the nops: a register the original keeps
    'wrong replacement: clobbers': (grow, grow.replace('\\x0f\\x1f\\x80\\x00\\x00\\x00\\x00', '\\x31\\xc9\\x0f\\x1f\\x40\\x00\\x90')),
    # a reserve's jmp one byte short: into its own int3s
    'wrong replacement: jump': (reserve, reserve.replace('\\xeb\\x3a', '\\xeb\\x39')),
    # a reserve without its xor eax, eax: rax left as it came, the game adds it
    'wrong replacement: no eax = 0': (reserve, reserve.replace('\\x33\\xc0', '\\x90\\x90')),
    # the constant the block of 4 x 1.0f reads not checked (and not in the image the test runs)
    'constant not checked': (ones.group(0), ones.group(0).replace('0x1140a00', '0x1140a10')),
    # the swf catch-up: not clamped (the 8-byte nop it replaced), clamped by 1.0 (another constant of
    # .rdata), the 60.0 it reads not checked, or rsi not zeroed for the loop
    'swf clamp: none': (clamp, clamp.replace('\\xf2\\x0f\\x5d\\x35\\xc7\\x75\\x79\\x00',
                                             '\\x0f\\x1f\\x84\\x00\\x00\\x00\\x00\\x00')),
    'swf clamp: another constant': (clamp, clamp.replace('\\xc7\\x75\\x79\\x00', '\\x27\\x73\\x79\\x00')),
    'swf clamp: 60.0 not checked': (sixty.group(0), sixty.group(0).replace('0x113fd90', '0x113fda0')),
    'swf clamp: rsi kept': (clamp, clamp.replace('\\x33\\xf6"', '\\x66\\x90"')),
    # the pools' chunk: left at 1 GB, 4 KB (below a commit of the largest element), a place on the element's
    # size before it (the file does not take it), a pool left out
    'pool chunk: 1 GB kept': (chunk, chunk.replace('\\x00\\x00\\x00\\x04', '\\x00\\x00\\x00\\x40')),
    'pool chunk: 4 KB': (chunk, chunk.replace('\\x00\\x00\\x00\\x04', '\\x00\\x10\\x00\\x00')),
    'pool chunk: on the element': (first_pool.group(0), '{ %#x, %s },' % (int(first_pool.group(1), 16) - 11,
                                                                          pool.group(1))),
    'pool chunk: a pool left out': (first_pool.group(0) + ' ', ''),
    # a place one byte off, or with another place's pattern: the game's file does not take it
    'place moved': (first.group(0), '{ %#x, %s },' % (int(first.group(1), 16) + 1, first.group(2))),
    'place with another pattern': (first.group(0), '{ %s, %d },' % (first.group(1), int(first.group(2)) + 1)),
    'pattern out of the table': (first.group(0), '{ %s, 9999 },' % first.group(1)),
    # the rest of a place left as it was, not int3
    'no int3 fill': ('            memset( at + pattern->after_size, 0xcc, pattern->size - pattern->after_size );\n', ''),
    # a place past the view read and written
    'no view check': ('            if (!pattern || place->rva > size || pattern->size > size - place->rva ||\n                memcmp(',
                      '            if (!pattern || ((void)size, 0) ||\n                memcmp('),
}
# a place's address or pattern is checked against the game's file alone
GAME_FILE_ONLY = {'pool chunk: on the element', 'place moved', 'place with another pattern'}
failed = []
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))  # mutants side by side, read back in order
for name, (old, new) in mutants.items():
    assert header.count(old) >= 1, name
runs = {name: pool.submit(run, name, header.replace(old, new, 1)) for name, (old, new) in mutants.items()}
for name in mutants:
    result = runs[name].result()
    if result.returncode == 0 and (have_game or name not in GAME_FILE_ONLY):
        failed.append(name)
    elif result.returncode == 0:
        print(f'mutant "{name}": not caught without the game\'s file')
    else:
        print(f'mutant "{name}": fails, as it must')
assert not failed, f'mutants that pass: {failed}'
print('game fixes: ok, and every mutant fails')
