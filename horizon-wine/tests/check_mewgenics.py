#!/usr/bin/env python3
"""Run tests/mewgenics.c on the host against source/games/mewgenics.h, which
runtime_mewgenics_settings uses to set smaller textures and caches in
Mewgenics' settings.txt before the game starts: each key once, named in
autorun-defaults.txt beside it, so a key the player changes later stays as
the player left it, a key not set before is set, only keys the file has are
set (a missing file is made with them), and the player's other lines and
the CRLF endings stay. Each of a few mutants of the header must fail the
test, and runtime.c must call it with the other games' fixes, after [PEB],
and leave the file alone with game-config=0 or no-game-config.txt.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
header = (source / 'games/mewgenics.h').read_text()
test = (root / 'horizon-wine/tests/mewgenics.c').read_text()
runtime = (source / 'runtime.c').read_text()
settings = (source / 'launcher_settings.h').read_text()
launcher = (source / 'launcher.c').read_text()

# runtime.c: called after the other games' fixes, after [PEB]; off with
# game-config=0 in the game's settings or no-game-config.txt in its folder.
peb = runtime.index('log_line( "[PEB] image=%s nt=\\\\??\\\\%s", dos_path, dos_path );')
fill = runtime.index('        runtime_registry_fill_prepare( target );\n', peb)
after = fill + len('        runtime_registry_fill_prepare( target );\n')
# The first run's settings (first_run.h) come between: they too want the fill.
if runtime.startswith('        runtime_first_run( target );\n', after):
    after += len('        runtime_first_run( target );\n')
assert runtime.index('        runtime_mewgenics_settings( target );\n', peb) == after
assert '#include "games/mewgenics.h"' in runtime
function = runtime[runtime.index('static void runtime_mewgenics_settings'):]
function = function[:function.index('\n}\n')]
assert 'const struct glaiel_game *game = glaiel_target( target );' in function
assert 'if (!game) return;' in function
assert 'if (!glaiel_folder( dir, game ))' in function
assert function.index('if (!runtime_game_config)') < \
    function.index('glaiel_settings( WINE_USER_DIR "/AppData/Roaming", game, dir, &result );')
assert function.count('[GAME] ') == 3
assert 'runtime_game_config = 1;' in runtime
assert 'runtime_game_config = settings.game_config;' in runtime
assert '"%.*sno-game-config.txt"' in runtime
assert runtime.index('runtime_game_config = settings.game_config;') < runtime.index('"%.*sno-game-config.txt"') < \
    runtime.index('        runtime_mewgenics_settings( target );\n')
assert 'settings->game_config = launcher_setting_state( kv, "game-config" ) != 0;' in settings
assert 'launcher_kv_set( kv, "game-config", settings->game_config ? NULL : "0" )' in settings
assert 'p->settings.game_config = 1;' in launcher

work = Path(tempfile.mkdtemp(prefix='mewgenics-'))
cc = os.environ.get('CC', 'cc')
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def run(name, text):
    tree = work / name
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/games/mewgenics.h').write_text(text)
    (tree / 'tests/mewgenics.c').write_text(test)
    subprocess.run([cc, *flags, str(tree / 'tests/mewgenics.c'), '-o', str(tree / 'mewgenics')], check=True)
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'),
               ASAN_OPTIONS='detect_leaks=0', UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(tree / 'mewgenics')], env=env, capture_output=True, text=True)


result = run('original', header)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stderr

mutants = {
    'launcher taken for the game': ('!strcasecmp( glaiel_basename( target ), glaiel_games[i].executable )',
                                    '!strncasecmp( glaiel_basename( target ), glaiel_games[i].executable, 9 )'),
    'any data file taken': ('found = !strcasecmp( entry->d_name, game->data );',
                            'found = !strncasecmp( entry->d_name, game->data, 14 );'),
    'full texture size': ('{ "texture_scale_big", "0.5", 0 }', '{ "texture_scale_big", "1", 0 }'),
    'sound cache left out': ('    { "soundeffect_cache_size_mb", "64", 0 },\n', ''),
    'key matched by its start': ('        if (key_end - key == strlen( glaiel_values[i].key ) &&\n'
                                 '            !memcmp( text + key, glaiel_values[i].key, key_end - key )) break;',
                                 '        if (!strncmp( text + key, glaiel_values[i].key,\n'
                                 '                      strlen( glaiel_values[i].key ) )) break;'),
    'line ending dropped': ('!glaiel_append( out, out_size, limit, text + body_end, stop - body_end )',
                            '!glaiel_append( out, out_size, limit, "\\n", stop > body_end )'),
    'player\'s choice set again': ('        if (i == GLAIEL_VALUE_COUNT || done[i])\n',
                                   '        if (i == GLAIEL_VALUE_COUNT)\n'),
    'key set before made again': ('        if (done[i] || set[i] || !(create', '        if (set[i] || !(create'),
    'defaults file not read': ('    glaiel_done_keys( marks, marks_size, done );\n', ''),
    'defaults file not written': ('    ok = !added || glaiel_write( defaults, marks, marks_size );', '    ok = !added || 1;'),
    'equal value not remembered': ('memcmp( text + start, line, n )) changed++;\n',
                                   'memcmp( text + start, line, n )) changed++;\n        else set[i] = 0;\n'),
    'missing keys added': ('!(create || glaiel_values[i].add)) continue;', '!(create || 1)) continue;'),
    'missing file not made': ('!(create || glaiel_values[i].add)) continue;',
                              '!((0 && create) || glaiel_values[i].add)) continue;'),
    # the warning's key, which the game's file has not, never set
    'supress_errors not added': ('!(create || glaiel_values[i].add)) continue;', '!create) continue;'),
    'supress_errors with two p': ('{ "supress_errors", "true", 1 },', '{ "suppress_errors", "true", 1 },'),
    'added onto a last line with no ending': ("        if (*out_size && out[*out_size - 1] != '\\n' && ",
                                              '        if (0 && '),
    'defaults line run on': ('        if (marks_size && marks[marks_size - 1] != \'\\n\' && '
                             '!glaiel_append( marks, &marks_size, GLAIEL_LIMIT, "\\r\\n", 2 ))\n'
                             '            goto done;\n', ''),
    'cut short when full': ('    if (length > limit - *size) return 0;', '    if (length > limit - *size) length = limit - *size;'),
    'old file not taken back': ('if (!file && error == ENOENT && !rename( backup, path ))',
                                'if (!file && error == ENOENT && 0)'),
    'old file left': ('    if (exists) remove( backup );\n    return 1;', '    return 1;'),
    'zero byte taken': ('!ok || memchr( text, 0, *size )', '!ok'),
    'any folder a player\'s': ("if (name[i] < '0' || name[i] > '9' || i == 20) return 0;", 'if (i == 20) return 0;'),
    'commented AccountId taken': ('        if (strncasecmp( p, "AccountId", 9 )) continue;',
                                  '        if (*p == \'#\' || *p == \';\') p++;\n'
                                  '        if (strncasecmp( p, "AccountId", 9 )) continue;'),
    'AccountId with junk taken': ('        if (*end) continue;\n', ''),
    'folder made beside the player\'s': ('    if (result->files) return;', '    if (0) return;'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(re.sub(r'[^a-z0-9]+', '-', name.lower()), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Mewgenics settings check passed; scratch in {work}')
