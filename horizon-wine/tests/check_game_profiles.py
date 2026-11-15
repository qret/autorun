#!/usr/bin/env python3
"""Run tests/game_profiles.c on the host against source/games/profiles.h,
the defaults of games that stop on Autorun's own: Box64 for The Witcher,
whose stack overflows on FEX. Then each of a few mutants of the header must
fail the same test, and runtime.c and launcher.c must take the defaults where
their settings choose nothing: the runtime before the window's choice of
translator, with a [PROFILE] line, the launcher in what it shows, resets and
writes.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
header = (source / 'games/profiles.h').read_text()
test = (root / 'horizon-wine/tests/game_profiles.c').read_text()
runtime = (source / 'runtime.c').read_text(encoding='utf-8')
launcher = (source / 'launcher.c').read_text()
settings = (source / 'launcher_settings.h').read_text()

work = Path(tempfile.mkdtemp(prefix='game-profiles-'))
cc = os.environ.get('CC', 'cc')
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def run(name, text):
    tree = work / name
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/games/profiles.h').write_text(text)
    (tree / 'tests/game_profiles.c').write_text(test)
    build = subprocess.run([cc, *flags, str(tree / 'tests/game_profiles.c'), '-o', str(tree / 'profiles')],
                           capture_output=True, text=True)
    if build.returncode:
        return build
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'),
               ASAN_OPTIONS='detect_leaks=0', UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(tree / 'profiles')], env=env, capture_output=True, text=True)


def runtime_checks(runtime, launcher, settings):
    # The settings: cpu= read as the choice, and written only when chosen.
    assert 'settings->cpu_chosen = launcher_kv_get( kv, "cpu", value, sizeof(value) ) != NULL;' in settings
    assert 'launcher_kv_set( kv, "cpu", !settings->cpu_chosen ? NULL : settings->fex ? "fex" : "box64" )' in settings
    # The runtime: no choice by default, the game's settings over it, the
    # profile found once the log is open and taken before the window's choice
    # of translator and the [CPU] line.
    assert '#include "games/profiles.h"' in runtime
    default = runtime.index('        runtime_cpu_chosen = 0;\n')
    read = runtime.index('            runtime_cpu_chosen = settings.cpu_chosen;\n', default)
    log = runtime.index('    open_game_log( target );\n', read)
    found = runtime.index('    runtime_game_profile = game_profile_find( target );\n', log)
    box64 = runtime.index('    if (runtime_fex && !game_profile_fex( runtime_game_profile, runtime_cpu_chosen, runtime_fex ))\n'
                          '    {\n        runtime_fex = 0;\n'
                          '        log_line( "[PROFILE] %s: Box64 by default (%s)"', found)
    window = runtime.index('    if (alias_window_available && !low_window_available', box64)
    cpu = runtime.index('    log_line( "[CPU] %s"', window)
    params = runtime.index('        params = runtime_create_process_params( target, &main_nt_name', cpu)
    assert found < box64 < window < cpu < params
    # The launcher: the profile's translator shown where none is chosen, reset
    # to it, and a choice kept as one.
    assert '#include "games/profiles.h"' in launcher
    load = launcher.index('static void load_program_settings(')
    after_read = launcher.index('        launcher_settings_read( &kv, &p->settings );\n', load)
    taken = launcher.index('    if (!p->settings.cpu_chosen) p->settings.fex = game_profile_fex( game_profile_find( p->path ), 0, 1 );\n',
                           after_read)
    assert taken < launcher.index('\n}\n', load)
    reset = launcher.index('            if (action == UI_ACTION_RESET) selected = game_profile_fex( game_profile_find( p->path ), 0, 1 );\n')
    chosen = launcher.index('            p->settings.fex = selected;\n'
                            '            p->settings.cpu_chosen = action != UI_ACTION_RESET;\n'
                            '            save_program_settings( l, p );\n', reset)
    assert chosen - reset < 1500


result = run('original', header)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stdout + result.stderr
runtime_checks(runtime, launcher, settings)

mutants = {
    'Witcher on FEX': ('"Data", 1,', '"Data", 0,'),
    'any folder taken': ('        if (strcasecmp( path + root, suffix )) continue;\n',
                         '        if (strcasecmp( path + root + 1 + strlen( profile->folders ), suffix + 1 + strlen( profile->folders ) )) continue;\n'),
    'names in one case only': ('if (strcasecmp( path + root, suffix ))', 'if (strcmp( path + root, suffix ))'),
    'backslashes kept': ("path[i] = target[i] == '\\\\' ? '/' : target[i];", 'path[i] = target[i];'),
    'no folder beside asked for': ('if (!stat( beside, &st ) && S_ISDIR( st.st_mode )) return profile;',
                                   'return profile;'),
    'a file taken for the folder': ('if (!stat( beside, &st ) && S_ISDIR( st.st_mode )) return profile;',
                                    'if (!stat( beside, &st )) return profile;'),
    'a name ending in the folder taken': ('"/%s/%s", profile->folders', '"%s/%s", profile->folders'),
    'the choice not kept': ('    if (chosen) return fex;\n', '    if (chosen && fex) return fex;\n'),
    'Box64 over a choice': ('    if (chosen) return fex;\n', ''),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

source_mutants = {
    'the runtime takes no choice': (runtime, 'runtime', '            runtime_cpu_chosen = settings.cpu_chosen;\n', ''),
    'the profile after the window': (runtime, 'runtime',
        '    runtime_game_profile = game_profile_find( target );\n#ifdef WINE_NX_FEX\n',
        '#ifdef WINE_NX_FEX\n'),
    'the launcher shows FEX': (launcher, 'launcher',
        '    if (!p->settings.cpu_chosen) p->settings.fex = game_profile_fex( game_profile_find( p->path ), 0, 1 );\n', ''),
    'a reset kept as a choice': (launcher, 'launcher',
        '            p->settings.cpu_chosen = action != UI_ACTION_RESET;\n',
        '            p->settings.cpu_chosen = 1;\n'),
    'FEX chosen written as nothing': (settings, 'settings',
        '!settings->cpu_chosen ? NULL : settings->fex ? "fex" : "box64"',
        'settings->fex ? NULL : "box64"'),
}
for name, (text, which, old, new) in source_mutants.items():
    assert text.count(old) == 1, name
    texts = {'runtime': runtime, 'launcher': launcher, 'settings': settings}
    texts[which] = text.replace(old, new)
    try:
        runtime_checks(texts['runtime'], texts['launcher'], texts['settings'])
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')
print(f'game profiles check passed; scratch in {work}')
