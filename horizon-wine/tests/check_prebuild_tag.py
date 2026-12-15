#!/usr/bin/env python3
"""Which record file the launcher's prebuild builds (runtime.c,
runtime_prebuild_tag).

Before this change, when the release a game will start with (the predicted tag: its
settings, profile, marks, what is on the card) had no record file yet -- a
new DXVK chosen or fetched -- the last start's file was built: minutes of
another release's pipelines into Mesa's cache, which this start never asks
for. Now nothing is built then and the log says why; the last
start's file is taken only when the release cannot be told.

Builds runtime_prebuild_tag from runtime.c on the host with a fixed
prediction, then mutants, each of which must fail; and runtime_prebuild
notes the start when it builds nothing."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

hw = Path(__file__).resolve().parents[1]
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='prebuild-tag.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


PIECES = ['static void trim_line( char *line )', 'static int read_first_line( const char *path, char *line, size_t size )',
          'static int runtime_prebuild_tag_path( char *out, size_t size, const char *game )',
          'static const char *runtime_prebuild_tag( const char *target, const char *game, char *tag, size_t size )']

HARNESS = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "nx_pipeline.h"

static char lines[4096], predicted[NXP_TAG_MAX];

static void log_line( const char *fmt, ... )
{
    size_t n = strlen( lines );
    va_list a;
    va_start( a, fmt );
    vsnprintf( lines + n, sizeof(lines) - n - 1, fmt, a );
    va_end( a );
    strcat( lines, "\n" );
}

static void runtime_prebuild_predict_tag( const char *target, char *tag, size_t size )
{
    (void)target;
    snprintf( tag, size, "%s", predicted );
}

@PIECES@

static int failed;

static void put( const char *path, const char *text )
{
    FILE *f = fopen( path, "w" );
    fputs( text, f );
    fclose( f );
}

/* predict: the tag of the release it will start with ("" = not told); last:
 * the last start's (NULL = none); records: the tags with a file. */
static void expect( const char *predict, const char *last, const char *records, const char *from, const char *tag,
                    const char *said )
{
    char path[1024], got[NXP_TAG_MAX];
    const char *by;

    system( "rm -rf " NXP_CACHE_ROOT " mesa && mkdir -p " NXP_PIPELINES_DIR "/game mesa/prebuilt" );
    if (last) put( "mesa/prebuilt/game.tag", last );
    for (; *records; records += strlen( records ) + 1)
    {
        snprintf( path, sizeof(path), "%s/game/%s" NXP_FILE_SUFFIX, NXP_PIPELINES_DIR, records );
        put( path, "x" );
    }
    snprintf( predicted, sizeof(predicted), "%s", predict );
    lines[0] = 0;
    by = runtime_prebuild_tag( "/games/game.exe", "game", got, sizeof(got) );
    if ((!by) != (!from) || (by && (strcmp( by, from ) || strcmp( got, tag ))) || !strstr( lines, said ))
    {
        printf( "FAIL predicted \"%s\", last %s: %s \"%s\", wanted %s \"%s\"\n--- log:\n%s", predict, last ? last : "none",
                by ? by : "no prebuild", by ? got : "", from ? from : "no prebuild", from ? tag : "", lines );
        failed = 1;
    }
}

int main( void )
{
    setenv( "MESA_SHADER_CACHE_DIR", "mesa", 1 );
    expect( "3.1.1-autorun", "3.1.1-autorun", "3.1.1-autorun\0", "the game's settings", "3.1.1-autorun", "" );
    expect( "3.1.1-autorun", "2.7.1", "2.7.1\0" "3.1.1-autorun\0", "the game's settings", "3.1.1-autorun", "" );
    expect( "3.1.1-autorun", "2.7.1", "2.7.1\0", NULL, "",
            "nothing recorded yet with 3.1.1-autorun, which the settings choose; the records of the last start are "
            "2.7.1's, which this start does not use: no prebuild" );
    expect( "3.1.1-autorun", NULL, "2.7.1\0", NULL, "",
            "nothing recorded yet with 3.1.1-autorun, which the settings choose: no prebuild" );
    expect( "3.1.1-autorun", "3.1.1-autorun", "\0", NULL, "",
            "nothing recorded yet with 3.1.1-autorun, which the settings choose: no prebuild" );
    expect( "", "2.7.1", "2.7.1\0", "the last start", "2.7.1", "" );
    expect( "", NULL, "2.7.1\0", "the newest record file", "", "" );
    if (!failed) printf( "prebuild tag: 7 cases\n" );
    return failed;
}
'''


def run(name, pieces):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(HARNESS.replace('@PIECES@', '\n\n'.join(pieces)), encoding='utf-8')
    exe = tree / 'test'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-unused-result',
                            '-DNXP_CACHE_ROOT="cache"', '-I', str(hw.parent / 'dlls/win32u'), '-o', str(exe),
                            str(tree / 'test.c')], capture_output=True, text=True)
    if built.returncode:
        return subprocess.CompletedProcess(built.args, built.returncode, built.stdout + built.stderr, '')
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, cwd=tree)


pieces = [function(runtime, head) for head in PIECES]
result = run('as-is', pieces)
print(result.stdout, end='')
assert result.returncode == 0, f'runtime_prebuild_tag fails as it is\n{result.stdout}'

TAG = 3
mutants = [
    ('the last start\'s file built for another release', '        return NULL;\n    }\n    if (known_last)',
     '    }\n    if (known_last)'),
    ('the settings\' file not looked for', '        if (!access( path, F_OK )) return "the game\'s settings";\n', ''),
    ('the last start never taken', '    if (known_last)\n    {', '    if (0)\n    {'),
]
for name, old, new in mutants:
    texts = list(pieces)
    assert texts[TAG].count(old) == 1, f'mutant does not apply once: {name}'
    texts[TAG] = texts[TAG].replace(old, new, 1)
    tag = ''.join(c if c.isalnum() else '-' for c in name)
    result = run(tag, texts)
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}'
    print(f'mutant fails as it should: {name}')


# runtime_prebuild: no prebuild, and the start noted for the clean exit.
def notes_start(text):
    body = function(text, 'static void runtime_prebuild( const char *target,')
    skip = body.find('    if (!(from = runtime_prebuild_tag( target, game, tag, sizeof(tag) )))\n    {\n'
                     '        if (&pipeline_prebuild_note_start) pipeline_prebuild_note_start( game );\n        return;\n    }\n')
    return 0 <= skip < body.index('pipeline_prebuild_run(')


assert notes_start(runtime), 'runtime_prebuild: the start not noted when nothing is built'
assert not notes_start(runtime.replace(
    '        if (&pipeline_prebuild_note_start) pipeline_prebuild_note_start( game );\n        return;\n    }\n'
    '    if (tag[0]) log_line', '        return;\n    }\n    if (tag[0]) log_line', 1)), 'mutant survived: no note'
print('mutant fails as it should: the start not noted when nothing is built')
shutil.rmtree(work, ignore_errors=True)
print('prebuild tag check passed')
