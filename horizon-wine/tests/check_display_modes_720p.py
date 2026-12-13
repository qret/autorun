#!/usr/bin/env python3
"""Display modes above 720p hidden from the list, still accepted when set
(horizon-wine/source/display_modes.h; dlls/win32u/sysparams.c,
source_enum_display_settings and nx_allow_large_modes; runtime.c, allow-1080p).

1. The rule on the host, a table of the modes games asked for in the logs:
   1920x1080, 1600x900, 1152x864, 1280x768/960/1024 hidden; 1280x720,
   1024x768 (Splinter Cell 3, Telltale), 960x540, 800x600, 640x480 listed;
   with allow-1080p every one. Each mutant of the header must fail.
2. nx_allow_large_modes cut out of sysparams.c: off unset and at 0, on at 1.
3. The source: the rule only in source_enum_display_settings, and never where a
   mode is set (find_display_mode, source_get_full_mode, get_virtual_modes),
   whose list still goes to 1920x1080; the runtime turns the setting and the
   marker file into the variable, off by default. Mutants must fail.

The scratch folder is left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/display_modes.h').read_text()
sysparams = (root / 'dlls/win32u/sysparams.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(encoding='utf-8')
work = Path(tempfile.mkdtemp(prefix='display-modes-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
# A mutant may leave a parameter unused, as it does on purpose.
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
         '-fsanitize=address,undefined']


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos] + '\n'


def compile_run(name, files, args=()):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    for file, text in files.items():
        (tree / file).write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, *flags, f'-I{tree}', str(tree / 'test.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        raise RuntimeError(f'{name} does not build:\n{built.stderr}')
    return subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=60)


def mutate(source, name, old, new):
    assert source.count(old) == 1, f'{name}: {source.count(old)} matches'
    return source.replace(old, new)


def must_fail(name, run):
    result = run()
    assert result.returncode != 0, f'mutant survived: {name}'
    assert 'Assertion' in result.stderr, f'{name}: {result.stderr[-500:]}'
    print(f'mutant fails as it should: {name}')


# 1. The rule.
RULE = r'''
#include <assert.h>
#include <stdio.h>
#include "display_modes.h"

int main( void )
{
    static const struct { unsigned int w, h; int listed; } modes[] = {
        { 1920, 1080, 0 }, { 1600, 900, 0 }, { 1680, 1050, 0 }, { 1440, 900, 0 }, { 1920, 800, 0 },
        { 1152, 864, 0 }, { 1280, 768, 0 }, { 1280, 960, 0 }, { 1280, 1024, 0 }, { 1366, 768, 0 },
        { 1280, 720, 1 }, { 1024, 768, 1 }, { 960, 540, 1 }, { 800, 600, 1 }, { 640, 480, 1 },
        { 1280, 600, 1 }, { 720, 1280, 1 }, { 320, 200, 1 },
        /* Wider than the screen with fewer pixels: still hidden. */
        { 1600, 400, 0 }, { 1920, 480, 0 },
        /* No overflow: more than 4G pixels is not a few. */
        { 0x10000, 0x10000, 0 }, { 1024, 0x400001, 0 },
    };
    unsigned int i;

    for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
    {
        if (display_mode_listed( modes[i].w, modes[i].h, 0 ) != modes[i].listed)
            fprintf( stderr, "%ux%u\n", modes[i].w, modes[i].h );
        assert( display_mode_listed( modes[i].w, modes[i].h, 0 ) == modes[i].listed );
        assert( display_mode_listed( modes[i].w, modes[i].h, 1 ) );
    }
    puts( "display modes: above 720p hidden, 1024x768 listed, all with allow-1080p passed" );
    return 0;
}
'''


def rule(name, text):
    return compile_run('rule-' + name, {'display_modes.h': text, 'test.c': RULE})


result = rule('original', header)
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new) in {
    'a height limit hides 1024x768': ('    return width <= DISPLAY_MODES_LISTED_WIDTH &&\n'
                                     '           (unsigned long long)width * height <=\n'
                                     '           (unsigned long long)DISPLAY_MODES_LISTED_WIDTH * DISPLAY_MODES_LISTED_HEIGHT;',
                                     '    return width <= DISPLAY_MODES_LISTED_WIDTH && height <= DISPLAY_MODES_LISTED_HEIGHT;'),
    'no width limit': ('    return width <= DISPLAY_MODES_LISTED_WIDTH &&\n', '    return '),
    'no pixel limit': ('           (unsigned long long)width * height <=\n'
                       '           (unsigned long long)DISPLAY_MODES_LISTED_WIDTH * DISPLAY_MODES_LISTED_HEIGHT;',
                       '           (height || 1);'),
    'allow ignored': ('    if (allow_large) return 1;\n', ''),
    'pixels counted in 32 bits': ('           (unsigned long long)width * height <=',
                                  '           width * height <='),
    'limit at 1080p': ('#define DISPLAY_MODES_LISTED_HEIGHT 720', '#define DISPLAY_MODES_LISTED_HEIGHT 1080'),
}.items():
    must_fail('rule, ' + name, lambda: rule(re.sub(r'\W+', '-', name), mutate(header, name, old, new)))

# 2. The switch.
SWITCH = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
%(function)s
int main( int argc, char **argv )
{
    int want = atoi( argv[1] );

    if (argc > 2) setenv( "WINE_NX_ALLOW_1080P", argv[2], 1 );
    assert( nx_allow_large_modes() == want && nx_allow_large_modes() == want );
    return 0;
}
'''


def switch(name, text, cases=(('0',), ('0', '0'), ('0', ''), ('1', '1'))):
    for case in cases:
        result = compile_run('switch-' + name, {'test.c': SWITCH % {'function': function(text, 'nx_allow_large_modes')}},
                             case)
        if result.returncode:
            return result
    return result


result = switch('original', sysparams)
assert result.returncode == 0, result.stderr
print('display modes: WINE_NX_ALLOW_1080P off unset, empty and at 0, on at 1 passed')
for name, (old, new) in {
    'on by default': ('allow = value && *value && strcmp( value, "0" );', 'allow = !value || strcmp( value, "0" );'),
    'variable ignored': ('allow = value && *value && strcmp( value, "0" );', 'allow = 0 && value;'),
}.items():
    must_fail('switch, ' + name, lambda: switch(re.sub(r'\W+', '-', name), mutate(sysparams, name, old, new)))


# 3. The source.
def source(sysparams_text, runtime_text):
    enum = function(sysparams_text, 'source_enum_display_settings')
    rule_call = ('        if (!display_mode_listed( source_mode->dmPelsWidth, source_mode->dmPelsHeight, '
                 'nx_allow_large_modes() ))\n            continue;\n')
    assert rule_call in enum
    # Before the index is counted, so the indexes stay without gaps.
    assert enum.index(rule_call) < enum.index('        if (!i--)')
    assert sysparams_text.count('display_mode_listed(') == 1
    for name in ('find_display_mode', 'source_get_full_mode', 'get_virtual_modes', 'NtUserChangeDisplaySettings'):
        assert 'display_mode_listed' not in function(sysparams_text, name), name
        assert 'nx_allow_large_modes' not in function(sysparams_text, name), name
    virtual = function(sysparams_text, 'get_virtual_modes')
    assert 'scaled_maximum.dmPelsWidth = max( scaled_maximum.dmPelsWidth, 1920 );' in virtual
    assert 'scaled_maximum.dmPelsHeight = max( scaled_maximum.dmPelsHeight, 1080 );' in virtual
    assert '#include "../../horizon-wine/source/display_modes.h"' in sysparams_text
    default = runtime_text.index('        runtime_allow_1080p = 0;\n')
    read = runtime_text.index('if (launcher_kv_get( &kv, "allow-1080p", allow, sizeof(allow) ))\n'
                              '                {\n'
                              '                    runtime_allow_1080p = !strcmp( allow, "1" ) || !strcasecmp( allow, "on" );')
    marker = runtime_text.index('"%.*sallow-1080p.txt"')
    told = runtime_text.index('setenv( "WINE_NX_ALLOW_1080P", runtime_allow_1080p ? "1" : "0", 1 );')
    assert default < read < marker < told
    assert 'log_line( "[NXDRV] display modes above 720p: %s (%s)",' in runtime_text


texts = dict(sysparams_text=sysparams, runtime_text=runtime)
source(**texts)
print('display modes: hidden only in the list, ChangeDisplaySettings and the virtual modes unchanged, the setting '
      'wired passed')
for name, (which, old, new) in {
    'hidden from ChangeDisplaySettings too': ('sysparams_text', '''    for (mode = modes; mode && mode->dmSize; mode = NEXT_DEVMODEW(mode))
    {
''', '''    for (mode = modes; mode && mode->dmSize; mode = NEXT_DEVMODEW(mode))
    {
        if (!display_mode_listed( mode->dmPelsWidth, mode->dmPelsHeight, nx_allow_large_modes() )) continue;
'''),
    'not in the list': ('sysparams_text', '''        if (!display_mode_listed( source_mode->dmPelsWidth, source_mode->dmPelsHeight, nx_allow_large_modes() ))
            continue;
''', ''),
    'virtual modes capped': ('sysparams_text', 'scaled_maximum.dmPelsWidth = max( scaled_maximum.dmPelsWidth, 1920 );',
                             'scaled_maximum.dmPelsWidth = min( scaled_maximum.dmPelsWidth, 1280 );'),
    'on by default': ('runtime_text', '        runtime_allow_1080p = 0;\n', '        runtime_allow_1080p = 1;\n'),
    'setting not read': ('runtime_text', '                    runtime_allow_1080p = !strcmp( allow, "1" ) || !strcasecmp( allow, "on" );',
                         '                    (void)allow;'),
    'marker not seen': ('runtime_text', '"%.*sallow-1080p.txt"', '"%.*sallow_1080p.txt"'),
    'never handed over': ('runtime_text', 'setenv( "WINE_NX_ALLOW_1080P", runtime_allow_1080p ? "1" : "0", 1 );', ''),
}.items():
    changed = dict(texts)
    changed[which] = mutate(texts[which], name, old, new)
    try:
        source(**changed)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: source, {name}')
        continue
    raise AssertionError(f'mutant survived: source, {name}')
print(f'Display modes check passed; scratch in {work}')
