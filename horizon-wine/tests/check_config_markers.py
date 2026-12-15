#!/usr/bin/env python3
"""The settings a card had as files of their own (runtime.c, config_bool).

A file that turned something off -- no-pipeline-prebuild.txt, no-balance.txt,
framebuffer.txt -- was a marker: its presence was the answer. Before this change an
empty one read as "0", which the flip made "on": `touch
no-pipeline-prebuild.txt` turned the prebuild on. Now an empty
one of those turns its thing off; "1" does too, "0" turns it on, as before.
A file that turns something on (run-entry.txt) still has to say so.

Builds config_bool and what it reads with from runtime.c and config_json.h on
the host, then mutants, each of which must fail; and every no-*.txt the
runtime reads goes through config_bool with the flip."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

hw = Path(__file__).resolve().parents[1]
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
pipeline_h = (hw.parent / 'dlls/win32u/nx_pipeline.h').read_text(encoding='utf-8')
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='config-markers.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


PIECES = ['static void trim_line( char *line )', 'static int read_first_line( const char *path, char *line, size_t size )',
          'static int read_bool_file( const char *path )',
          'static int config_bool( const char *key, int fallback, const char *was, int flip )']

HARNESS = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "config_json.h"

static char RUNTIME_DIR[512];
static struct wine_nx_config runtime_config;
static int runtime_config_moved;
static void log_line( const char *fmt, ... ) { (void)fmt; }

@PIECES@

static int failed;

/* The file holding text (NULL: no file), read as a switch that defaults to
 * fallback: what config_bool says, and that the file is gone afterwards. */
static void expect( const char *text, int flip, int fallback, int wanted )
{
    char path[600];
    FILE *f;
    int got;

    memset( &runtime_config, 0, sizeof(runtime_config) );
    snprintf( path, sizeof(path), "%s/marker.txt", RUNTIME_DIR );
    unlink( path );
    if (text)
    {
        f = fopen( path, "w" );
        fputs( text, f );
        fclose( f );
    }
    got = config_bool( "switch", fallback, "marker.txt", flip );
    if (got != wanted || !access( path, F_OK ) ||
        wine_nx_config_bool( &runtime_config, "switch", !wanted ) != wanted)
    {
        printf( "FAIL file %s%s%s, flip %d, default %d: %d, wanted %d\n", text ? "\"" : "", text ? text : "none",
                text ? "\"" : "", flip, fallback, got, wanted );
        failed = 1;
    }
}

int main( int argc, char **argv )
{
    snprintf( RUNTIME_DIR, sizeof(RUNTIME_DIR), "%s", argv[1] );
    /* A file that turns something off. */
    expect( "", 1, 1, 0 );
    expect( "\n", 1, 1, 0 );
    expect( "  \r\n", 1, 1, 0 );
    expect( "1\n", 1, 1, 0 );
    expect( "true", 1, 1, 0 );
    expect( "0\n", 1, 1, 1 );
    expect( "false\n", 1, 0, 1 );
    expect( NULL, 1, 1, 1 );
    expect( NULL, 1, 0, 0 );
    /* One that turns something on: only when it says so. */
    expect( "", 0, 0, 0 );
    expect( "1\n", 0, 0, 1 );
    expect( "yes", 0, 0, 1 );
    expect( "0", 0, 1, 0 );
    expect( NULL, 0, 1, 1 );
    if (!failed) printf( "config markers: 14 cases\n" );
    return failed;
}
'''


def run(name, pieces):
    tree = work / name
    tree.mkdir()
    (tree / 'cards').mkdir()
    (tree / 'test.c').write_text(HARNESS.replace('@PIECES@', '\n\n'.join(pieces)), encoding='utf-8')
    exe = tree / 'test'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wno-unused-function', '-I', str(hw / 'source'), '-o', str(exe),
                            str(tree / 'test.c')], capture_output=True, text=True)
    if built.returncode:
        return subprocess.CompletedProcess(built.args, built.returncode, built.stdout + built.stderr, '')
    return subprocess.run([str(exe), str(tree / 'cards')], capture_output=True, text=True, timeout=60)


pieces = [function(runtime, head) for head in PIECES]
result = run('as-is', pieces)
print(result.stdout, end='')
assert result.returncode == 0, f'config_bool fails as it is\n{result.stdout}'

CONFIG = 3
mutants = [
    ('an empty marker read as "0"', CONFIG,
     '        if (flip) value = read_first_line( path, line, sizeof(line) ) ? !value : 0;\n',
     '        if (flip) value = !value;\n        (void)line;\n'),
    ('an empty file turns things on', CONFIG,
     '        if (flip) value = read_first_line( path, line, sizeof(line) ) ? !value : 0;\n',
     '        if (!read_first_line( path, line, sizeof(line) )) value = !flip;\n        else if (flip) value = !value;\n'),
    ('no flip', CONFIG, '        if (flip) value = read_first_line( path, line, sizeof(line) ) ? !value : 0;\n',
     '        (void)line;\n'),
    ('blank lines not trimmed', 0, "line[len - 1] == ' ' ||", ''),
]
for name, piece, old, new in mutants:
    texts = list(pieces)
    assert texts[piece].count(old) == 1, f'mutant does not apply once: {name}'
    texts[piece] = texts[piece].replace(old, new, 1)
    tag = ''.join(c if c.isalnum() else '-' for c in name)
    result = run(tag, texts)
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}'
    print(f'mutant fails as it should: {name}')

# Every no-*.txt the runtime reads is a switch that turns something off.
names = dict(re.findall(r'#define (NXP_SWITCH_\w+_OFF)\s+"([^"]+)"', pipeline_h))
calls = re.findall(r'config_bool\( ([^,]+), (\d), ([^,]+), (\d) \)', runtime)
markers = [(names.get(was, was.strip('"')), int(flip)) for _, _, was, flip in calls]
assert len(markers) >= 15, markers
offs = [m for m in markers if m[0].startswith('no-')]
assert {'no-pipeline-prebuild.txt', 'no-pipeline-record.txt', 'no-fork-dlls.txt', 'no-balance.txt'} <= {m for m, _ in offs}, offs
assert all(flip for _, flip in offs), f'a no-*.txt read without the flip: {offs}'
assert re.findall(r'\b(?:fopen|access|read_bool_file|read_first_line)\( [^)]*"no-[\w-]+\.txt"', runtime) == [], \
    'a no-*.txt read past config_bool'
print(f'config markers check passed: {len(offs)} no-*.txt markers')
shutil.rmtree(work, ignore_errors=True)
