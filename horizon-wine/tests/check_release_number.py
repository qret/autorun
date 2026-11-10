#!/usr/bin/env python3
"""release_number (launcher_update.c), as it is, on the host: the number of a
fork release tag autorun_release_V<n>_<date>, 0 for anything else. A sign or
a space after the V is not a number ("-1" was read as
UINT_MAX and would have outranked every release)."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'horizon-wine/source/launcher_update.c').read_text()
start = source.index('static unsigned int release_number(')
end, depth = source.index('{', start) + 1, 1
while depth:
    depth += (source[end] == '{') - (source[end] == '}')
    end += 1

fixture = r'''
#include <ctype.h>
#include <stdio.h>
#include <string.h>

@FUNCTION@

int main( void )
{
    static const struct { const char *tag; unsigned int number; } cases[] =
    {
        { "autorun_release_V3_2026-10-16", 3 },
        { "autorun_release_V17_2026-11-10", 17 },
        { "autorun_release_V0_2026-11-10", 0 },
        { "autorun_release_V-1_2026-11-10", 0 },
        { "autorun_release_V+4_2026-11-10", 0 },
        { "autorun_release_V 4_2026-11-10", 0 },
        { "autorun_release_V4", 0 },
        { "autorun_release_V", 0 },
        { "autorun_release_Vx_2026", 0 },
        { "v1.2.3", 0 },
        { "", 0 },
    };
    unsigned int i, failures = 0;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        unsigned int got = release_number( cases[i].tag );
        int ok = got == cases[i].number;

        printf( "%s release_number(\"%s\") = %u\n", ok ? "PASS" : "FAIL", cases[i].tag, got );
        failures += !ok;
    }
    printf( "release number: %u failures\n", failures );
    return failures != 0;
}
'''

with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'release_number.c'
    c.write_text(fixture.replace('@FUNCTION@', source[start:end]))
    exe = Path(directory) / 'release_number'
    subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
