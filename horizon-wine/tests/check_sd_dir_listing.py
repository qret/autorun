#!/usr/bin/env python3
"""The listing of a directory that answers "not there" without asking the card
(source/sd_stat_cache.h, sd_cache.c): its tests, then mutants that must fail.

A missing path asks the card once even with the stat cache; a directory the
card has said "not there" about a few times is listed once instead, and a name
not in the listing needs no request. tests/sd_stat_cache.c drives the logic
and tests/sd_cache_device.c the device over a card in memory (its dir-* tests).
Each mutant is the source with one safeguard taken out, built and run like the
real one, and some test of the two must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
wine = root / 'horizon-wine'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
DEVICE_TESTS = ('dir-listing', 'dir-names-made', 'dir-made-during-listing', 'dir-too-big', 'dir-read-fails',
                'dir-absent')
SOURCES = ('sd_stat_cache.h', 'sd_cache.c', 'sd_read_cache.h', 'sd_write_buffer.h', 'config_json.h')


def tree(where, changes):
    """A copy of what the tests include, with changes as {file: (old, new)}."""
    (where / 'source').mkdir(parents=True)
    for name in SOURCES:
        text = (wine / 'source' / name).read_text()
        if name in changes:
            old, new = changes[name]
            assert text.count(old) == 1, (name, old)
            text = text.replace(old, new)
        (where / 'source' / name).write_text(text)
    shutil.copytree(wine / 'tests' / 'sd-cache-shims', where / 'tests' / 'sd-cache-shims')
    for name in ('sd_stat_cache.c', 'sd_cache_device.c'):
        shutil.copy(wine / 'tests' / name, where / 'tests' / name)


def run(where, extra=()):
    """Whether every test passed, and what they printed."""
    tests = where / 'tests'
    out = []
    built = subprocess.run([cc, *flags, *extra, str(tests / 'sd_stat_cache.c'), '-o', str(where / 'stat')],
                           capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    built = subprocess.run([cc, *flags, *extra, '-pthread', '-Wno-deprecated-declarations', '-Wno-sign-compare',
                            '-I' + str(tests / 'sd-cache-shims'), str(tests / 'sd_cache_device.c'),
                            '-o', str(where / 'device')], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    ok = True
    for command in [[str(where / 'stat')]] + [[str(where / 'device'), name] for name in DEVICE_TESTS]:
        result = subprocess.run(command, capture_output=True, text=True, timeout=120)
        out.append(result.stdout)
        ok = ok and result.returncode == 0
    return ok, ''.join(out)


mutants = {
    'a file created keeps the listing': {'sd_cache.c': ('    if (flags & O_CREAT) sd_dir_forget( &sd_stat_cache, path );\n', '')},
    'a directory made keeps the listing': {'sd_cache.c': ('    sd_stat_changed( path );\n    sd_dir_forget( &sd_stat_cache, path );\n',
                                                          '    sd_stat_changed( path );\n')},
    'a rename keeps the listings': {'sd_stat_cache.h': ('    for (i = 0; i < SD_DIR_SLOTS; i++) sd_dir_free( &cache->dirs[i] );\n}\n\n/* The hash',
                                                       '}\n\n/* The hash')},
    'an overtaken listing kept': {'sd_stat_cache.h': ('if (!entry || !token || entry->listing != token)\n    {\n        free( names );',
                                                     'if (!entry)\n    {\n        free( names );')},
    'names compared with their case': {'sd_stat_cache.h': ("    while ((c = *name++))\n    {\n        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';\n",
                                                          "    while ((c = *name++))\n    {\n")},
    'other letters answered from the listing': {'sd_stat_cache.h': ('    for (p = name; *p; p++) if ((unsigned char)*p >= 0x80) return 0;\n',
                                                                    '    for (p = name; *p; p++) continue;\n')},
    'a dot at the end answered from the listing': {'sd_stat_cache.h': ("    if (p[-1] == '.' || p[-1] == ' ') return 0;\n", '')},
    'a long directory listed again and again': {'sd_stat_cache.h': ('    if (too_many) entry->refused = 1;\n', '')},
    'listed at the first miss': {'sd_stat_cache.h': ('#define SD_DIR_LIST_AFTER  3', '#define SD_DIR_LIST_AFTER  1')},
    'a failed listing kept as empty': {'sd_cache.c': ('    if (!done)\n    {\n        free( names );\n        names = NULL;\n    }\n', '')},
    # A directory not there (sd_dir_listed_absent).
    'not there not kept': {'sd_stat_cache.h': ('    entry->absent = 1;\n', '')},
    'not there listed again': {'sd_stat_cache.h': ('if (entry->names || entry->absent || entry->listing || entry->refused) return 0;',
                                                   'if (entry->names || entry->listing || entry->refused) return 0;')},
    'not there kept after it was made': {'sd_stat_cache.h': ('    if ((entry = sd_dir_find( cache, path ))) sd_dir_free( entry );\n', '')},
    'an overtaken listing kept as not there': {'sd_stat_cache.h': (
        '    struct sd_dir_entry *entry = sd_dir_find( cache, dir );\n\n    if (!entry || !token || entry->listing != token) return;\n',
        '    struct sd_dir_entry *entry = sd_dir_find( cache, dir );\n\n    if (!entry) return;\n')},
    'listings not there not counted': {'sd_stat_cache.h': ('    cache->absent_lists++;\n', '')},
    'listings dropped not counted': {'sd_stat_cache.h': ('        if (entry->names || entry->absent) cache->evicted++;\n', '')},
    'any refusal kept as not there': {'sd_cache.c': ('else absent = sd_dir_absent_kept && r->_errno == ENOENT;',
                                                     'else absent = sd_dir_absent_kept;')},
    "the stat's ENOENT taken for the directory's": {'sd_cache.c': ("        r->_errno = 0;  /* the stat's ENOENT is not the directory's */\n", '')},
    'sd-dir-absent ignored': {'sd_cache.c': ('else absent = sd_dir_absent_kept && r->_errno == ENOENT;',
                                             'else absent = r->_errno == ENOENT;')},
    'counters not in [FILES]': {'sd_cache.c': (' list_hits=%u list_absent=%u list_evicted=%u",', ' list_hits=%u absent=%u evicted=%u",')},
}

work = Path(tempfile.mkdtemp(prefix='sd-dir-listing-'))
try:
    tree(work / 'real', {})
    ok, out = run(work / 'real')
    print(out, end='')
    assert ok, 'the tests fail on the source as it is'
    for i, (name, changes) in enumerate(mutants.items()):
        where = work / f'mutant{i}'
        tree(where, changes)
        # A mutant may leave a parameter or variable it no longer uses.
        ok, _ = run(where, ('-Wno-unused-parameter', '-Wno-unused-variable', '-Wno-unused-but-set-variable'))
        assert not ok, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
finally:
    shutil.rmtree(work, ignore_errors=True)
print('check_sd_dir_listing: ok')
