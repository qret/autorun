#!/usr/bin/env python3
"""The lines the runtime logs before a program's own log opens
(horizon-wine/source/early_log.h; runtime.c, log_line and open_game_log).
No <Game>.log had them: the copy read back from autorun_runtime.log never
came, and [BUILD], [NVK] and [NXINPUT] screen-fit were lost with the file the
next run wrote over.

Runs tests/early_log.c as it is and makes sure each of a few mutants of the
header fails it; then that log_line keeps each line while the program's log
is not open, and open_game_log writes them into it as it opens, without the
read back. Each mutant of that must fail those checks.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/early_log.h').read_text()
test = (root / 'horizon-wine/tests/early_log.c').read_text()
runtime_c = (root / 'horizon-wine/source/runtime.c').read_text()
work = Path(tempfile.mkdtemp(prefix='early-log-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def function(text, start):
    begin = text.index(start)
    return text[begin:text.index('\n}\n', begin) + 3]


def runtime_checks(text):
    """A list of what runtime.c does not do."""
    failures = []
    line = function(text, 'static void log_line( const char *fmt, ... )\n{')
    open_log = function(text, 'static void open_game_log( const char *target )')
    if '#include "early_log.h"' not in text or 'static struct early_log runtime_early_log;' not in text:
        failures.append('no buffer')
    keep = line.find('        else early_log_keep( &runtime_early_log, line, len );\n')
    if keep == -1 or not (line.find('        if (game_log_file)\n') < keep < line.find('pthread_mutex_unlock( &log_mutex );')):
        failures.append('a line said before the program\'s log opens is not kept, under the lock')
    opened = open_log.find('    game_log_file = fopen( path, "w" );\n')
    write = open_log.find('    early_log_write( &runtime_early_log, game_log_file );\n')
    if not (open_log.find('    pthread_mutex_lock( &log_mutex );\n') < opened < write <
            open_log.find('    pthread_mutex_unlock( &log_mutex );\n') <
            open_log.find('    log_line( "[LOG] this run is kept in %s", path );')):
        failures.append('the kept lines are not written as the program\'s log opens, under the lock, before its first line')
    if 'autorun_runtime.log", "r"' in open_log:
        failures.append('autorun_runtime.log still read back')
    return failures


def run(name, text):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'source/early_log.h').write_text(text)
    (tree / 'tests/early_log.c').write_text(test)
    built = subprocess.run([cc, *flags, str(tree / 'tests/early_log.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
failures = runtime_checks(runtime_c)
assert not failures, failures
print('runtime.c: lines kept until the program\'s log opens, written into it then passed')

header_mutants = {
    'kept after written': ('    if (log->written) return;\n', ''),
    'never marked written': ('    log->used = 0;\n    log->written = 1;\n', '    log->used = 0;\n'),
    'losses not said': ('    if (file && log->lost)\n', '    if (0)\n'),
    'losses not counted': ("if (log->text[i] == '\\n') log->lost++;", "if (log->text[i] == '\\n') {}"),
    'newest dropped': ('        memmove( log->text, log->text + drop, log->used - drop );\n        log->used -= drop;\n',
                       '        log->used = 0;\n'),
    'cut inside a line': ("        drop = end ? (size_t)(end - log->text) + 1 : log->used;\n",
                          "        drop = end ? want : log->used;\n"),
    'nothing written': ('    if (file) fwrite( log->text, 1, log->used, file );\n', ''),
}
for name, (old, new) in header_mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

runtime_mutants = {
    'not kept': ('        else early_log_keep( &runtime_early_log, line, len );\n', ''),
    'not written': ('    early_log_write( &runtime_early_log, game_log_file );\n', ''),
    'written after the first line': ('    early_log_write( &runtime_early_log, game_log_file );\n', '',
                                     '    log_line( "[LOG] this run is kept in %s", path );\n',
                                     '    log_line( "[LOG] this run is kept in %s", path );\n'
                                     '    early_log_write( &runtime_early_log, game_log_file );\n'),
    'read back as before': ('game_log_file );\n    if (game_log_file) fflush( game_log_file );\n',
                            'game_log_file );\n'
                            '    if (game_log_file) fclose( fopen( RUNTIME_LOGS "/autorun_runtime.log", "r" ) );\n'),
}
for name, edit in runtime_mutants.items():
    text = runtime_c
    for old, new in zip(edit[::2], edit[1::2]):
        assert text.count(old) == 1, name
        text = text.replace(old, new)
    assert runtime_checks(text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Early log check passed; scratch in {work}')
