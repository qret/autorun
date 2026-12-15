#!/usr/bin/env python3
"""The shader prebuild's clean exit by the program's exit code (runtime.c,
runtime_prebuild_clean_exit; pipeline_prebuild.h,
pipeline_prebuild_exit_by_exception).

Before this change, a game that ended on an unhandled exception (Wine ends the process
with the exception's code, 0xc0000005 and the like) was taken for a clean
exit: the journal was removed and the guard of unfinished prebuilds let them
start again. Now 0 and a game's own codes (1, -1 and other small
negatives; ~0u, the runtime's "did not end by itself", too) mark the clean
exit; an NTSTATUS of severity error or warning does not, and the log says
which code it was.

Builds runtime_prebuild_clean_exit from runtime.c with the real header on
the host, then mutants of both, each of which must fail. The scratch folder
is named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

hw = Path(__file__).resolve().parents[1]
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
header = (hw / 'source/pipeline_prebuild.h').read_text(encoding='utf-8')
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='prebuild-clean-exit.', dir=os.environ.get('TMPDIR')))


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


clean_exit = function(runtime, 'static void runtime_prebuild_clean_exit( void )')
# Called as the program's run ends, after Mesa's queue is written out and what
# the card cache holds of it is on the card: the mark says it is there.
end = function(runtime, 'static int return_to_launcher( void )')


def in_order(text):
    at = [text.find(step) for step in ('    write_out_mesa_cache();\n', '    wine_nx_sd_cache_flush();\n',
                                       '    runtime_prebuild_clean_exit();\n')]
    return min(at) >= 0 and at == sorted(at)


assert in_order(end), 'return_to_launcher: the mark before Mesa\'s cache is on the card'
for name, text in (('the mark before the card is written', end.replace('    wine_nx_sd_cache_flush();\n', '', 1)),
                   ('the mark before Mesa\'s queue', end.replace('    write_out_mesa_cache();\n', '', 1).replace(
                       '    runtime_prebuild_clean_exit();\n', '    runtime_prebuild_clean_exit();\n    write_out_mesa_cache();\n', 1))):
    assert text != end and not in_order(text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
assert '#include "pipeline_prebuild.h"' in runtime

HARNESS = r'''
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pipeline_prebuild.h"

static char lines[4096];
static int marked;
static volatile int runtime_crash_pending;
unsigned int wine_nx_program_exit_code = ~0u;
char wine_nx_pipeline_tag[NXP_TAG_MAX] = "3.1.1-autorun";
char wine_nx_pipeline_game[NXP_GAME_MAX] = "dmcgame";
unsigned int wine_nx_mesa_cache_queued( void ) { return 0; }
void pipeline_prebuild_mark_clean_exit( const char *game, const char *tag ) { marked++; }

static void log_line( const char *fmt, ... )
{
    size_t n = strlen( lines );
    va_list a;
    va_start( a, fmt );
    vsnprintf( lines + n, sizeof(lines) - n - 1, fmt, a );
    va_end( a );
    strcat( lines, "\n" );
}

@FUNCTION@

static int failed;

static void end_with( unsigned int code, int clean )
{
    lines[0] = 0;
    marked = 0;
    wine_nx_program_exit_code = code;
    runtime_prebuild_clean_exit();
    if (marked != clean)
    {
        printf( "FAIL exit code 0x%08x: %s\n--- log:\n%s", code, clean ? "not marked" : "marked", lines );
        failed = 1;
    }
    else if (!clean)
    {
        char said[160];
        snprintf( said, sizeof(said), "[PREBUILD] dmcgame: the prebuild mark and its journal stay -- the game "
                  "ended by exception 0x%08x, not cleanly\n", code );
        if (!strstr( lines, said ))
        {
            printf( "FAIL exit code 0x%08x: not said\n--- log:\n%s", code, lines );
            failed = 1;
        }
    }
    else if (strstr( lines, "exception" ))
    {
        printf( "FAIL exit code 0x%08x: said as an exception\n--- log:\n%s", code, lines );
        failed = 1;
    }
}

int main( void )
{
    /* A game's own codes, and the runtime's "did not end by itself". */
    end_with( 0, 1 );
    end_with( 1, 1 );
    end_with( 3, 1 );
    end_with( 0x7fffffff, 1 );
    end_with( 0xffffffff, 1 );
    end_with( 0xfffffffe, 1 );
    end_with( 0xffff0000, 1 );
    /* Exceptions: access violation, fast fail, MSVC's C++, the CLR's,
     * a breakpoint, a stack overflow, and the lowest of each severity. */
    end_with( 0xc0000005, 0 );
    end_with( 0xc0000409, 0 );
    end_with( 0xe06d7363, 0 );
    end_with( 0xe0434352, 0 );
    end_with( 0x80000003, 0 );
    end_with( 0xc00000fd, 0 );
    end_with( 0x80000000, 0 );
    end_with( 0xc0000000, 0 );
    end_with( 0xfffeffff, 0 );
    /* A crash the runtime caught says nothing here, as before. */
    runtime_crash_pending = 1;
    lines[0] = 0;
    marked = 0;
    wine_nx_program_exit_code = 0;
    runtime_prebuild_clean_exit();
    if (marked || lines[0]) { printf( "FAIL a crash marked\n" ); failed = 1; }
    if (!failed) printf( "prebuild clean exit by exit code: 16 codes\n" );
    return failed;
}
'''


def run(name, head, body):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'source/pipeline_prebuild.h').write_text(head, encoding='utf-8')
    (tree / 'test.c').write_text(HARNESS.replace('@FUNCTION@', body), encoding='utf-8')
    exe = tree / 'test'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wno-unused-parameter', '-Wno-address',
                            '-Wno-unused-function', '-I', str(tree / 'source'), '-o', str(exe), str(tree / 'test.c')], capture_output=True, text=True)
    if built.returncode:
        return subprocess.CompletedProcess(built.args, built.returncode, built.stdout + built.stderr, '')
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)


# pipeline_prebuild.h names nx_pipeline.h by a path from its own folder:
# <tree>/source/../../dlls/win32u, so the trees are in work.
(work / 'dlls/win32u').mkdir(parents=True)
shutil.copy(hw.parent / 'dlls/win32u/nx_pipeline.h', work / 'dlls/win32u/nx_pipeline.h')

result = run('as-is', header, clean_exit)
print(result.stdout, end='')
assert result.returncode == 0, f'the clean exit fails as it is\n{result.stdout}'

H, F = 'header', 'function'
mutants = [
    ('exceptions taken for clean', F,
     '    if (pipeline_prebuild_exit_by_exception( wine_nx_program_exit_code ))\n', '    if (0)\n'),
    ('the exception not said', F, '"[PREBUILD] %s: the prebuild mark and its journal stay', '"[PREBUILD] %s: stays'),
    ('warnings taken for clean', H, 'return code >= 0x80000000u && code < 0xffff0000u;',
     'return code >= 0xc0000000u && code < 0xffff0000u;'),
    ('-1 taken for an exception', H, 'return code >= 0x80000000u && code < 0xffff0000u;',
     'return code >= 0x80000000u;'),
    ('only an access violation an exception', H, 'return code >= 0x80000000u && code < 0xffff0000u;',
     'return code == 0xc0000005u;'),
    ('a game\'s code taken for an exception', H, 'return code >= 0x80000000u && code < 0xffff0000u;',
     'return code != 0 && code < 0xffff0000u;'),
]
for name, where, old, new in mutants:
    texts = {H: header, F: clean_exit}
    assert texts[where].count(old) == 1, f'mutant does not apply once: {name}'
    texts[where] = texts[where].replace(old, new, 1)
    tag = ''.join(c if c.isalnum() else '-' for c in name)
    result = run(tag, texts[H], texts[F])
    assert result.returncode != 0, f'mutant survived: {name}\n{result.stdout}'
    print(f'mutant fails as it should: {name}')
print(f'prebuild clean exit check passed; scratch in {work}')
