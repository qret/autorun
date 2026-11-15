#!/usr/bin/env python3
"""A program the process could not start is named in the log with its
command line, in one line: [LAUNCH] refused: <image> <command line> (status
...). On the Switch NtCreateUserProcess cannot make a second process (Kane &
Lynch starts launcher.exe and exits, c000011f), and the arguments a launcher
gives its game are what a player writes into args.txt.

dlls/ntdll/unix/horizon_launch_note.h runs on the host: UTF-16 to UTF-8 with
surrogates, control characters as spaces, a long command line cut with "..."
and the status kept. process.c must report every failure at done: and still
fail it. Each of a few mutants must fail.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
header = (unix / 'horizon_launch_note.h').read_text()
process = (unix / 'process.c').read_text()
work = Path(tempfile.mkdtemp(prefix='refused-launch-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
HEADER
static unsigned int wide( unsigned short *out, const char *in )
{
    unsigned int n = 0;
    while (*in) out[n++] = (unsigned char)*in++;
    return n;
}
int main(void)
{
    unsigned short image[64], cmdline[1200];
    unsigned int image_len, cmdline_len, i;
    char line[960], small[96];

    image_len = wide( image, "Z:\\Games\\K&L\\(ReBuild)\\launcher.exe" );
    cmdline_len = wide( cmdline, "\"Z:\\Games\\K&L\\(ReBuild)\\launcher.exe\" -game\r\n-x" );
    horizon_format_refused_launch( line, sizeof(line), image, image_len, cmdline, cmdline_len, 0xc000011f );
    assert( !strcmp( line, "[LAUNCH] refused: Z:\\Games\\K&L\\(ReBuild)\\launcher.exe "
                           "\"Z:\\Games\\K&L\\(ReBuild)\\launcher.exe\" -game  -x (status c000011f)" ) );

    /* Cyrillic, a surrogate pair and a lone surrogate. */
    image[0] = 0x0418; image[1] = 0xd83d; image[2] = 0xde00; image[3] = 0xdc00; image[4] = 'a';
    horizon_format_refused_launch( line, sizeof(line), image, 5, NULL, 0, 0xc0000034 );
    assert( !strcmp( line, "[LAUNCH] refused: \xd0\x98\xf0\x9f\x98\x80\xef\xbf\xbd" "a  (status c0000034)" ) );

    /* A long command line is cut, never the status. */
    for (i = 0; i < 1200; i++) cmdline[i] = i % 2 ? 0x0436 : 'z';
    horizon_format_refused_launch( line, sizeof(line), image, 0, cmdline, 1200, 0xc000011f );
    assert( strlen( line ) < sizeof(line) );
    assert( strstr( line, "... (status c000011f)" ) && !strcmp( line + strlen( line ) - 18, " (status c000011f)" ) );
    horizon_format_refused_launch( small, sizeof(small), cmdline, 1200, cmdline, 1200, 0x1 );
    assert( strlen( small ) < sizeof(small) && strstr( small, "... (status 00000001)" ) );
    for (i = 0; small[i]; i++) assert( (unsigned char)small[i] >= 0x20 );
    puts( "Refused launch note: one line, UTF-8, cut before the status passed" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(harness.replace('HEADER', text))
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


def reported(text):
    """Every failure is named at done:, and NtCreateUserProcess still fails it."""
    body = text[text.index('NTSTATUS WINAPI NtCreateUserProcess('):]
    body = body[:body.index('\n}\n')]
    done = body[body.index('\ndone:\n'):]
    hook = '#ifdef __SWITCH__\n    if (status) horizon_report_refused_launch( params, &path, status );\n#endif\n'
    return (done.startswith('\ndone:\n' + hook) and done.rstrip().endswith('return status;') and
            'horizon_format_refused_launch( line, sizeof(line)' in text and
            body.count('status = STATUS_SUCCESS;') == 1)


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert reported(process)

mutants = {
    'control characters kept': ("        if (c < 0x20 || c == 0x7f) c = ' ';\n", ''),
    'the status cut away': ('size_t limit = size - HORIZON_LAUNCH_NOTE_TAIL - 1,', 'size_t limit = size - 1,'),
    'surrogates not paired': ('        if (c >= 0xd800 && c < 0xdc00 && i + 1 < len', '        if (0 && c >= 0xd800 && c < 0xdc00 && i + 1 < len'),
    'no mark of a cut': ('        memcpy( buf + pos, "...", 3 );\n        pos += 3;\n', ''),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'refusal not reported': ('    if (status) horizon_report_refused_launch( params, &path, status );\n', ''),
    'refusal turned into success': ('done:\n#ifdef __SWITCH__\n    if (status) horizon_report_refused_launch( params, &path, status );\n',
                                    'done:\n#ifdef __SWITCH__\n    if (status) horizon_report_refused_launch( params, &path, status );\n'
                                    '    status = STATUS_SUCCESS;\n'),
}.items():
    assert process.count(old) == 1, name
    assert not reported(process.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Refused launch check passed; scratch in {work}')
