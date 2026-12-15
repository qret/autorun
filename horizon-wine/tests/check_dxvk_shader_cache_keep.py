#!/usr/bin/env python3
"""Our DXVK 3.1.1 keeps its shader cache's entries (patches/dxvk-3.1.1/0002,
The writer writes whenever its queue is empty, and a
broken entry at the end of the look-up table is cut off instead of the whole
cache being dropped. dxvk.shaderCacheKeepEntries = False is upstream's way.

The pure part, src/dxvk/dxvk_shader_cache_autorun.h as the patch adds it, is
built on the host and run: when the writer writes, which entries lie in the
binary file, the edges. The rest, DXVK's own code, is read from the patch:
each hook must be there, in its place. Mutants of both must fail."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
patch_path = hw / 'patches/dxvk-3.1.1/0002-autorun-shader-cache-entries-kept.patch'
patch = patch_path.read_text(encoding='utf-8')
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
work = Path(tempfile.mkdtemp(prefix='dxvk-cache-keep-', dir=os.environ.get('TMPDIR')))
HEADER = 'src/dxvk/dxvk_shader_cache_autorun.h'


def new_files(text):
    files = {}
    for block in re.split(r'(?m)^diff --git ', text)[1:]:
        path = re.match(r'a/(\S+) b/', block).group(1)
        if '\nnew file mode ' not in block.split('@@', 1)[0]:
            continue
        body = block.split('\n@@', 1)[1].split('\n', 1)[1]
        files[path] = ''.join(line[1:] + '\n' for line in body.split('\n') if line.startswith('+'))
    return files


def block_of(text, path):
    for block in re.split(r'(?m)^diff --git ', text)[1:]:
        if block.startswith(f'a/{path} '):
            return block
    raise AssertionError(f'the patch does not change {path}')


def after(text, path):
    """The file's lines as the patch leaves them in its hunks (context and added)."""
    return ''.join(line[1:] + '\n' for line in block_of(text, path).split('\n')
                   if line[:1] in (' ', '+') and not line.startswith('+++'))


def patch_checks(text):
    assert text.startswith('Autorun: shader cache entries kept'), 'the patch lost its description'
    assert HEADER in new_files(text)
    cache = after(text, 'src/dxvk/dxvk_shader_cache.cpp')
    # The option, read once from dxvk.conf, on unless set False; its line.
    assert 'm_keepEntries = Config::getUserConfig().getOption<bool>("dxvk.shaderCacheKeepEntries", true);' in cache
    assert '#include "dxvk_shader_cache_autorun.h"' in cache and '#include "../util/config/config.h"' in cache
    assert '"written whenever its queue is empty, a broken entry at the end cut off (Autorun)"' in cache
    assert 'bool                          m_keepEntries = true;' in after(text, 'src/dxvk/dxvk_shader_cache.h')
    # The parser: each entry from where it starts; one that is not whole,
    # or whose shader is past the binary's end, cut off with the rest --
    # only with the option and when the file could be cut; else dropped.
    assert '    size_t binSize = m_binFile.size();\n\n    while (offset < size) {' in cache
    assert '      size_t entryStart = offset;\n      bool whole = readShaderLutEntry(k, e, offset);' in cache
    assert '      if (whole && m_keepEntries)\n' \
           '        whole = autorun::shaderCacheEntryInBinary(e.offset, e.binarySize, e.metadataSize, binSize);' in cache
    assert '      if (!whole) {\n        if (m_keepEntries && m_lutFile.truncate(entryStart)) {' in cache
    assert '" shaders kept (Autorun)"));\n          break;\n        }\n\n' \
           '        Logger::warn("Failed to parse cache look-up table.");\n        return false;' in cache
    # The writer: idle read under the queue's lock, before it is let go.
    writer = cache[cache.index('      auto entry = std::move(m_writeQueue.front());'):]
    assert '      m_writeQueue.pop();\n\n' in writer
    assert writer.index('      bool idle = m_writeQueue.empty();') < writer.index('      lock.unlock();')
    assert writer.index('      m_writeQueue.pop();') < writer.index('      bool idle = m_writeQueue.empty();')
    assert '      bool drain = autorun::shaderCacheWriterDrains(stop, m_keepEntries,\n' \
           '        idle, localQueue.size(), localQueue.capacity());\n\n      if (drain) {' in writer
    assert '      if (entry)\n        localQueue.push_back(std::move(entry));' in writer
    # util::File: truncate where Win32 can, false elsewhere.
    file_cpp = after(text, 'src/util/util_file.cpp')
    assert '    bool truncate(size_t size) {\n      return seek(size, FILE_BEGIN) && SetEndOfFile(m_file);' in file_cpp
    assert '  bool File::truncate(size_t size) {\n    return m_impl && m_impl->truncate(size);' in file_cpp
    assert '    bool truncate(size_t) {\n      // std::fstream cannot; the caller drops the cache as before.\n' \
           '      return false;' in file_cpp
    file_h = after(text, 'src/util/util_file.h')
    assert '    virtual bool truncate(size_t size) = 0;' in file_h and '    bool truncate(size_t size);' in file_h


TEST = r'''
#include <cassert>
#include <cstdio>
#include "dxvk_shader_cache_autorun.h"

using namespace dxvk::autorun;

int main() {
  // The writer: a full batch, the stop, and with the option an empty queue.
  assert(shaderCacheWriterDrains(false, false, false, 32, 32));
  assert(!shaderCacheWriterDrains(false, false, true, 1, 32));
  assert(!shaderCacheWriterDrains(false, false, false, 31, 32));
  assert(shaderCacheWriterDrains(true, false, false, 0, 32));
  assert(shaderCacheWriterDrains(false, true, true, 1, 32));
  assert(!shaderCacheWriterDrains(false, true, false, 5, 32));
  assert(shaderCacheWriterDrains(true, true, false, 0, 32));
  // An entry's shader and its metadata, all in the binary or not.
  assert(shaderCacheEntryInBinary(0, 100, 20, 120));
  assert(!shaderCacheEntryInBinary(0, 100, 21, 120));
  assert(shaderCacheEntryInBinary(100, 10, 10, 120));
  assert(!shaderCacheEntryInBinary(100, 10, 11, 120));
  assert(shaderCacheEntryInBinary(120, 0, 0, 120));
  assert(!shaderCacheEntryInBinary(121, 0, 0, 120));
  // No wrap-around: an offset near 2^64 or sizes near 2^32 each.
  assert(!shaderCacheEntryInBinary(~0ull - 5, 10, 0, 120));
  assert(!shaderCacheEntryInBinary(10, 0xffffffffu, 0xffffffffu, 120));
  assert(shaderCacheEntryInBinary(0, 0xffffffffu, 0xffffffffu, 0x1fffffffeull));
  assert(!shaderCacheEntryInBinary(1, 0xffffffffu, 0xffffffffu, 0x1fffffffeull));
  std::puts("dxvk shader cache keep: writer drains, entries in the binary, edges");
  return 0;
}
'''


def run(name, header):
    tree = work / name
    tree.mkdir(parents=True)
    (tree / 'dxvk_shader_cache_autorun.h').write_text(header)
    (tree / 'test.cpp').write_text(TEST)
    build = subprocess.run([cxx, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all', f'-I{tree}',
                            str(tree / 'test.cpp'), '-o', str(tree / 'test')], capture_output=True, text=True)
    if build.returncode:
        return build
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


patch_checks(patch)
header = new_files(patch)[HEADER]
result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

header_mutants = {
    'writer only in batches': ('|| (keepEntries && queueEmpty)', ''),
    'writer ignores the option': ('(keepEntries && queueEmpty)', '(queueEmpty)'),
    'writer forgets the stop': ('return stop || collected', 'return collected'),
    'metadata left out': ('uint64_t(binarySize) + metadataSize <=', 'uint64_t(binarySize) <='),
    'offset past the end taken': ('return offset <= binaryFileSize\n        && ', 'return '),
    'sizes added in 32 bits': ('uint64_t(binarySize) + metadataSize', 'uint32_t(binarySize + metadataSize)'),
}
for name, (old, new) in header_mutants.items():
    assert header.count(old) == 1, f'mutant does not apply once: {name}'
    result = run(re.sub(r'[^A-Za-z0-9]+', '-', name), header.replace(old, new, 1))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

patch_mutants = {
    'off by default': ('getOption<bool>("dxvk.shaderCacheKeepEntries", true)',
                       'getOption<bool>("dxvk.shaderCacheKeepEntries", false)'),
    'cut without the option': ('+        if (m_keepEntries && m_lutFile.truncate(entryStart)) {',
                               '+        if (m_lutFile.truncate(entryStart)) {'),
    'cut where the next entry starts': ('m_lutFile.truncate(entryStart)', 'm_lutFile.truncate(offset)'),
    'binary not looked at': ('+        whole = autorun::shaderCacheEntryInBinary(', '+        (void)autorun::shaderCacheEntryInBinary('),
    'goes on past the broken entry': ('" shaders kept (Autorun)"));\n+          break;', '" shaders kept (Autorun)"));\n+          continue;'),
    'idle read after the lock is let go': (
        '+      bool idle = m_writeQueue.empty();\n+\n       lock.unlock();',
        '       lock.unlock();\n+      bool idle = m_writeQueue.empty();\n+'),
    'Win32 file not cut': ('return seek(size, FILE_BEGIN) && SetEndOfFile(m_file);', 'return seek(size, FILE_BEGIN);'),
}
for name, (old, new) in patch_mutants.items():
    assert patch.count(old) == 1, f'mutant does not apply once: {name}'
    try:
        patch_checks(patch.replace(old, new, 1))
    except AssertionError:
        print(f'mutant fails as it should: {name}')
        continue
    raise AssertionError(f'mutant survived: {name}')
print(f'DXVK shader cache keep check passed; scratch in {work}')
sys.exit(0)
