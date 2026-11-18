#!/usr/bin/env python3
"""The runtime says whether DXVK will find its state cache and, when it will
not, why: a fresh install, a game that never ran with DXVK, a folder emptied by
hand (runtime_report_dxvk_state_cache, runtime.c). Builds the two functions on
the host against a scratch prefix, then mutants of them, each of which must fail."""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
runtime = (root / 'source' / 'runtime.c').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')
work = Path(tempfile.mkdtemp(prefix='dxvk-cache.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


entries = function(runtime, 'static int runtime_folder_entries(')
report = function(runtime, 'static void runtime_report_dxvk_state_cache(')
# The report runs where DXVK is chosen, with the game's path.
payload = runtime[runtime.index('/* Keep native DXVK DLLs separate for each guest architecture. */'):]
payload = payload[:payload.index('else if (runtime_d3d != LAUNCHER_D3D_WINE)')]
assert 'runtime_report_dxvk_state_cache( target );' in payload, 'the report is not where DXVK is chosen'

CASES = r'''
static void make( const char *path, const char *data )
{
    FILE *f = fopen( path, "w" );
    if (data) fputs( data, f );
    fclose( f );
}

static void expect( const char *case_name, const char *word )
{
    if (!strstr( last, word )) { printf( "FAIL %s: %s\n", case_name, last ); exit( 1 ); }
}

int main( void )
{
    char big[4096];
    memset( big, 'x', sizeof(big) - 1 ); big[sizeof(big) - 1] = 0;
    /* A fresh install: nothing under AppData/Local. */
    runtime_report_dxvk_state_cache( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "fresh", "mafia2.dxvk-cache: none" ); expect( "fresh", "installed afresh" );
    /* Mesa has a cache, DXVK none: no game ran with DXVK yet. */
    mkdir( PREFIX "/AppData", 0777 ); mkdir( PREFIX "/AppData/Local", 0777 );
    mkdir( PREFIX "/AppData/Local/mesa-shader-cache", 0777 );
    make( PREFIX "/AppData/Local/mesa-shader-cache/index", "1" );
    runtime_report_dxvk_state_cache( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "no folder", "no DXVK cache folder yet" );
    /* The folder there but empty: removed by hand. */
    mkdir( PREFIX "/AppData/Local/dxvk", 0777 );
    runtime_report_dxvk_state_cache( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "empty folder", "there but empty" );
    /* Another game's cache: this one never ran with DXVK. */
    make( PREFIX "/AppData/Local/dxvk/Vampire.dxvk-cache", big );
    runtime_report_dxvk_state_cache( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "other game", "other games have theirs" );
    /* Its own cache, named after the exe without the extension. */
    make( PREFIX "/AppData/Local/dxvk/mafia2.dxvk-cache", big );
    runtime_report_dxvk_state_cache( "sdmc:/PC Games/Mafia II/mafia2.exe" );
    expect( "found", "mafia2.dxvk-cache: 3 KB from earlier runs" );
    /* An empty file. */
    make( PREFIX "/AppData/Local/dxvk/Mewgenics.dxvk-cache", NULL );
    runtime_report_dxvk_state_cache( "sdmc:/PC Games/Mewgenics/Mewgenics.exe" );
    expect( "empty file", "an empty file" );
    printf( "dxvk state cache: found, empty file, fresh install, first game, folder emptied, another game's\n" );
    return 0;
}
'''


def run(name, entries_text, report_text):
    tree = work / name
    tree.mkdir()
    prefix = tree / 'prefix'
    prefix.mkdir()
    source = ('#include <dirent.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
              '#include <stdarg.h>\n#include <sys/stat.h>\n'
              f'#define PREFIX "{prefix}"\n#define WINE_USER_DIR PREFIX\n'
              'static char last[1024];\n'
              'static void log_line( const char *fmt, ... ) { va_list a; va_start( a, fmt ); '
              'vsnprintf( last, sizeof(last), fmt, a ); va_end( a ); }\n'
              + entries_text + '\n' + report_text + '\n' + CASES)
    (tree / 'test.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-but-set-variable', '-fsanitize=address,undefined',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


result = run('original', entries, report)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
mutants = {
    'exe extension kept': (entries, report.replace("dot = strrchr( base, '.' );", 'dot = NULL;', 1)),
    'fresh install not told': (entries, report.replace('if (entries <= 0 && mesa <= 0)', 'if (0)', 1)),
    'empty file taken as found': (entries, report.replace('if (st.st_size) log_line', 'if (1) log_line', 1)),
    'dot entries counted': (entries.replace('if (strcmp( entry->d_name, "." ) && strcmp( entry->d_name, ".." ))',
                                            'if (1)', 1), report),
    'missing folder taken as empty': (entries.replace('if (!dir) return -1;', 'if (!dir) return 0;', 1), report),
}
for name, (e, r) in mutants.items():
    assert (e, r) != (entries, report), f'mutant did not apply: {name}'
    result = run(name.replace(' ', '-'), e, r)
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'DXVK state cache check passed; scratch in {work}')
sys.exit(0)
