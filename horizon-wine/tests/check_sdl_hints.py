#!/usr/bin/env python3
"""SDL's hints in the program's environment (horizon-wine/source/sdl_hints.h).

An earlier build set SDL_JOYSTICK_RAWINPUT=0 with setenv, in the runtime's unix
environment, which the program never sees: runtime_create_process_params
builds the program's from runtime_environment alone, and
the check then looked at ntdll's filter of a path the program does not take.

Now built on the host from runtime.c itself: runtime_environment and
runtime_put_environment, the function that writes the block the program
gets, with sdl_hints.h and Left 4 Dead's ids. The block holds
SDL_JOYSTICK_RAWINPUT=0 and SDL_JOYSTICK_WGI=0 whether DXVK is there or
not, fits the room runtime_create_process_params counts for it, and the
[SDL] line read back from it names them. runtime.c writes the block with
that function, logs from the block, and sets nothing for SDL in its own
environment. Then each of a few mutants must fail it."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
header = (source / 'sdl_hints.h').read_text()
runtime_c = (source / 'runtime.c').read_text()
left4dead = (source / 'games/left4dead.h').read_text()
work = Path(tempfile.mkdtemp(prefix='sdl-hints-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef unsigned short WCHAR;
#include "sdl_hints.h"
#include "shader_cache.h"
%(left4dead)s
%(environment)s
%(put)s

/* The room runtime_create_process_params counts for the block. */
static size_t room( const char *hud, const char *graphics, size_t fex, size_t extra, int left4dead )
{
    return sizeof(runtime_environment) + 2 * strlen( graphics ) + strlen( hud ) - 1 +
           shader_cache_environment_chars() + fex + extra + (left4dead ? sizeof(LEFT4DEAD_ENVIRONMENT) - 1 : 0);
}

static int has( const WCHAR *block, const char *wanted )
{
    while (*block)
    {
        size_t i = 0;

        while (wanted[i] && block[i] == (unsigned char)wanted[i]) i++;
        if (!wanted[i] && !block[i]) return 1;
        while (*block) block++;
        block++;
    }
    return 0;
}

int main( void )
{
    static WCHAR block[4096];
    static const char fex[] = "FEX_TSO=1\0";
    static const char extra[] = "WINE_NX_GAME_FOLDER=C:\\Games\\Mewgenics\0";
    const char *graphics = "C:\\windows\\dxvk-x64;";
    char line[160], small[30];
    WCHAR *end;
    int wine_d3d, both;

    /* With the shader caches on the card and in switch/wine (shader_cache.h). */
    for (both = 0; both < 4; both++)
    {
        wine_d3d = both & 1;
        shader_cache_on_card = !(both & 2);
        memset( block, 0xff, sizeof(block) );
        end = runtime_put_environment( block, wine_d3d, !wine_d3d, "fps", graphics, fex, sizeof(fex) - 1,
                                       extra, sizeof(extra) - 1, 1 );
        assert( (size_t)(end - block) <= room( "fps", graphics, sizeof(fex) - 1, sizeof(extra) - 1, 1 ) );
        assert( !end[-1] && !end[-2] );
        assert( has( block, "SDL_JOYSTICK_RAWINPUT=0" ) );
        assert( has( block, "SDL_JOYSTICK_WGI=0" ) );
        assert( has( block, "PUBLIC=C:\\users\\Public" ) && has( block, "SystemDrive=C:" ) );
        assert( has( block, "FEX_TSO=1" ) && has( block, "SteamAppId=500" ) );
        assert( has( block, "DXVK_HUD=fps" ) == !wine_d3d );
        /* What the [SDL] line says, read back from the block. */
        assert( runtime_sdl_environment_line( block, line, sizeof(line) ) == 2 );
        assert( !strcmp( line, "SDL_JOYSTICK_RAWINPUT=0 SDL_JOYSTICK_WGI=0" ) );
    }
    /* Too little room for the line: what fits, every hint counted. */
    assert( runtime_sdl_environment_line( block, small, sizeof(small) ) == 2 );
    assert( !strcmp( small, "SDL_JOYSTICK_RAWINPUT=0" ) );
    /* A block without them. */
    {
        static const WCHAR none[] = { 'A', '=', '1', 0, 'S', 'D', 'L', 0, 0 };

        assert( !runtime_sdl_environment_line( none, line, sizeof(line) ) && !line[0] );
    }
    puts( "SDL hints: in the block the program gets, with and without DXVK, room counted, read back for the log passed" );
    return 0;
}
'''


def literal(text, start):
    """From start up to the '";' that closes it (PATH's value holds ';')."""
    begin = text.index(start)
    return text[begin:text.index('";\n', begin) + 2]


def function(text, start):
    begin = text.index(start)
    return text[begin:text.index('\n}\n', begin) + 3]


def runtime_checks(text):
    """runtime.c writes the block with runtime_put_environment, room for it
    counted, logs from it, and sets nothing for SDL in its own environment."""
    params = function(text, 'static RTL_USER_PROCESS_PARAMETERS *runtime_create_process_params(')
    environment = literal(text, 'static const char runtime_environment[] =')
    put = params.find('    params->Environment = cursor;\n    cursor = runtime_put_environment( cursor,')
    log = params.find('runtime_sdl_environment_line( params->Environment, hints, sizeof(hints) )')
    return ('#include "sdl_hints.h"' in text and
            '    RUNTIME_SDL_ENVIRONMENT\n' in environment and
            'chars += sizeof(runtime_environment) + 2 * strlen( graphics_path ) + strlen( dxvk_hud ) - 1;\n'
            '    chars += shader_cache_environment_chars();' in params and
            put != -1 and log > put and
            params.find('params->EnvironmentSize = (cursor - (WCHAR *)params->Environment) * sizeof(WCHAR);') > put and
            '[SDL] the program\'s environment has %s' in params and
            not re.search(r'setenv\( "SDL_|getenv\( "SDL_|runtime_set_sdl_hints', text))


def run(name, header_text, runtime_text):
    tree = work / name
    tree.mkdir()
    (tree / 'sdl_hints.h').write_text(header_text)
    shutil.copy(source / 'shader_cache.h', tree / 'shader_cache.h')
    define = re.search(r'#define LEFT4DEAD_ENVIRONMENT .*\n', left4dead).group(0)
    (tree / 'test.c').write_text(TEST % {
        'left4dead': define,
        'environment': literal(runtime_text, 'static const char runtime_environment[] ='),
        'put': function(runtime_text, 'static WCHAR *runtime_put_environment('),
    })
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', f'-I{tree}', str(tree / 'test.c'),
                            '-o', str(tree / 'test')], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header, runtime_c)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
assert runtime_checks(runtime_c), 'runtime.c does not give the program the SDL hints or log them from its block'
print('runtime.c: the block written by runtime_put_environment, logged from it, nothing set with setenv passed')

mutants = {
    'not in the list': ('runtime', '    RUNTIME_SDL_ENVIRONMENT\n', ''),
    'raw input left on': ('header', '"SDL_JOYSTICK_RAWINPUT=0\\0"', '"SDL_JOYSTICK_RAWINPUT=1\\0"'),
    'misspelt hint': ('header', '"SDL_JOYSTICK_RAWINPUT=0\\0"', '"SDL_JOYSTICK_RAW_INPUT=0\\0"'),
    'WGI left on': ('header', '"SDL_JOYSTICK_WGI=0\\0"', '"SDL_JOYSTICK_WGI=1\\0"'),
    'dropped from the block': ('runtime', '        if (wine_d3d && !strncmp( entry, "DXVK_", 5 )) continue;\n',
                               '        if (wine_d3d && !strncmp( entry, "DXVK_", 5 )) continue;\n'
                               '        if (!strncmp( entry, "SDL_", 4 )) continue;\n'),
    'dropped under Wine Direct3D': ('runtime', '        if (wine_d3d && !strncmp( entry, "DXVK_", 5 )) continue;\n',
                                    '        if (wine_d3d && (!strncmp( entry, "DXVK_", 5 ) ||'
                                    ' !strncmp( entry, "SDL_", 4 ))) continue;\n'),
    'line misses an entry': ('header', "entry[2] != 'L' || entry[3] != '_') continue;",
                             "entry[2] != 'L' || entry[3] != '_' || entry[13] == 'W') continue;"),
    'line overruns': ('header', '        if (used + (used ? 1 : 0) + length + 1 > size) continue;\n', ''),
    'set where the program does not look': ('runtime', '    open_game_log( target );\n',
                                            '    setenv( "SDL_JOYSTICK_RAWINPUT", "0", 0 );\n    open_game_log( target );\n'),
    'logged from what was meant': ('runtime', 'runtime_sdl_environment_line( params->Environment, hints, sizeof(hints) )',
                                   'runtime_sdl_environment_line( (const WCHAR *)L"", hints, sizeof(hints) )'),
}
for name, (where, old, new) in mutants.items():
    texts = {'header': header, 'runtime': runtime_c}
    assert texts[where].count(old) == 1, name
    texts[where] = texts[where].replace(old, new)
    failed = run(name.replace(' ', '-'), texts['header'], texts['runtime']).returncode != 0 or \
        not runtime_checks(texts['runtime'])
    assert failed, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'SDL hints check passed; scratch in {work}')
