#!/usr/bin/env python3
"""SDL's hints in the program's environment (horizon-wine/source/sdl_hints.h).

Built on the host: the header sets SDL_JOYSTICK_RAWINPUT=0 and keeps a value
already there; ntdll's own filter of the runtime's environment
(dlls/ntdll/unix/env.c, is_ignored_env_var and is_special_env_var, compiled
from the source) passes the name on unchanged; and runtime.c sets the hints
before Wine starts, where get_initial_environment copies them. Then each of a
few mutants must fail it."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/sdl_hints.h').read_text()
env_c = (root / 'dlls/ntdll/unix/env.c').read_text()
runtime_c = (root / 'horizon-wine/source/runtime.c').read_text()
work = Path(tempfile.mkdtemp(prefix='sdl-hints-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sdl_hints.h"

typedef int BOOL;
#define STARTS_WITH(var,str) (!strncmp( var, str, sizeof(str) - 1 ))
%(filters)s

int main( void )
{
    char entry[128];
    size_t i;

    unsetenv( "SDL_JOYSTICK_RAWINPUT" );
    assert( runtime_set_sdl_hints() == 1 );
    assert( getenv( "SDL_JOYSTICK_RAWINPUT" ) && !strcmp( getenv( "SDL_JOYSTICK_RAWINPUT" ), "0" ) );
    /* Wine copies every hint as it is: not dropped, not renamed WINE_HOST_. */
    for (i = 0; i < sizeof(runtime_sdl_hints) / sizeof(runtime_sdl_hints[0]); i++)
    {
        snprintf( entry, sizeof(entry), "%%s=%%s", runtime_sdl_hints[i][0], runtime_sdl_hints[i][1] );
        assert( !is_ignored_env_var( entry ) && !is_special_env_var( entry ) );
    }
    /* A value set before is kept. */
    setenv( "SDL_JOYSTICK_RAWINPUT", "1", 1 );
    assert( runtime_set_sdl_hints() == 0 );
    assert( !strcmp( getenv( "SDL_JOYSTICK_RAWINPUT" ), "1" ) );
    puts( "SDL hints: raw input off for SDL, a set value kept, passed on by ntdll passed" );
    return 0;
}
'''


def function(source, name):
    match = re.search(r'^static BOOL ' + name + r'\( const char \*var \)\n\{\n.*?^\}\n', source, re.S | re.M)
    assert match, name
    return match.group(0)


def runtime_order(text):
    """runtime.c includes the header and sets the hints before Wine starts."""
    call = text.find('    if (runtime_set_sdl_hints())\n')
    wine = text.find('/* Before Wine starts: the console\'s language')
    return '#include "sdl_hints.h"' in text and call != -1 and wine != -1 and call < wine


def run(name, header_text, env_text):
    tree = work / name
    tree.mkdir()
    (tree / 'sdl_hints.h').write_text(header_text)
    filters = function(env_text, 'is_special_env_var') + function(env_text, 'is_ignored_env_var')
    (tree / 'test.c').write_text(TEST % {'filters': filters})
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', f'-I{tree}', str(tree / 'test.c'),
                            '-o', str(tree / 'test')], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header, env_c)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
assert runtime_order(runtime_c), 'runtime.c does not set the SDL hints before Wine starts'
print('runtime.c: the hints are set before Wine starts passed')

mutants = {
    'a set value overwritten': ('header', '        if (getenv( runtime_sdl_hints[i][0] )) continue;\n'
                                          '        if (!setenv( runtime_sdl_hints[i][0], runtime_sdl_hints[i][1], 0 ))',
                                '        if (!setenv( runtime_sdl_hints[i][0], runtime_sdl_hints[i][1], 1 ))'),
    'raw input left on': ('header', '{ "SDL_JOYSTICK_RAWINPUT", "0" }', '{ "SDL_JOYSTICK_RAWINPUT", "1" }'),
    'misspelt hint': ('header', '{ "SDL_JOYSTICK_RAWINPUT", "0" }', '{ "SDL_JOYSTICK_RAW_INPUT", "0" }'),
    'ntdll drops SDL hints': ('env', '            STARTS_WITH( var, "QT_" ) ||\n',
                              '            STARTS_WITH( var, "QT_" ) ||\n            STARTS_WITH( var, "SDL_JOYSTICK_" ) ||\n'),
    'not set by the runtime': ('runtime', '    if (runtime_set_sdl_hints())\n', '    if (0)\n'),
}
for name, (where, old, new) in mutants.items():
    texts = {'header': header, 'env': env_c, 'runtime': runtime_c}
    assert texts[where].count(old) == 1, name
    texts[where] = texts[where].replace(old, new)
    if where == 'runtime':
        failed = not runtime_order(texts['runtime'])
    else:
        failed = run(name.replace(' ', '-'), texts['header'], texts['env']).returncode != 0
    assert failed, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'SDL hints check passed; scratch in {work}')
