#!/usr/bin/env python3
"""Run tests/game_profiles.c on the host against source/games/profiles.h,
the defaults of games that stop on Autorun's own: Box64 for The Witcher,
whose stack overflows on FEX, and FEX_TSOENABLED=1 for DmC: Devil May Cry,
whose rendering thread needs x86 store order, and for Styx: Master of
Shadows on the same engine, FEX_SMCCHECKS=mtrack for a Unity game on Mono, which runs several times faster with it. Then each of a few mutants of
the header must fail the same test, and runtime.c and launcher.c must take
the defaults where their settings choose nothing: the runtime before the
window's choice of translator and before FEX's environment, with a [PROFILE]
line, the launcher in what it shows, resets and writes.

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
    (tree / 'source/fex_options.h').write_text((source / 'fex_options.h').read_text())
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
    # FEX's environment, made with the process parameters: the profile's
    # value where the settings have none, with its [PROFILE] line.
    env = runtime.index('static size_t runtime_fex_environment(')
    env_end = runtime.index('    log_line( "[FEX] TSO=%s multiblock=%s maxinst=%s smc=%s"', env)
    body = runtime[env:env_end]
    standard = body.index('        int standard = game_profile_fex_choice( runtime_game_profile, option );\n'
                          '        const char *value = option->values[standard];\n')
    configured = body.index('nx_fex_option_choice( option, configured ) >= 0) value = configured;\n', standard)
    profiled = body.index('        else if (standard != option->default_choice)\n'
                          '            log_line( "[PROFILE] %s: %s=%s by default (%s)"', configured)
    assert standard < configured < profiled
    # The options the game's settings set are named after the [FEX] line.
    noted = body.index('        if (value == configured)\n', profiled)
    assert noted < body.index('        length = snprintf( buffer + used, size - used, "%s=%s", option->name, value );\n',
                              profiled)
    assert runtime.index('    if (set_used) log_line( "[FEX] set in the game\'s settings (FEX options):%s", set );\n',
                         env_end) < runtime.index('    return used;\n', env_end)
    assert runtime.index('fex_environment_size = runtime_fex_environment( target, fex_environment') < params
    # The launcher: the profile's translator shown where none is chosen, reset
    # to it, and a choice kept as one; FEX options shown, reset and left out
    # of the settings at the profile's value.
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
    assert '        choice = game_profile_fex_choice( profile, option );\n' in launcher
    menu = launcher.index('static void fex_options_menu(')
    menu_body = launcher[menu:launcher.index('\n}\n', menu)]
    assert '    const struct game_profile *profile = game_profile_find( p->path );\n' in menu_body
    assert '        standard = game_profile_fex_choice( profile, option );\n' in menu_body
    assert '        if (action == UI_ACTION_RESET) next = standard;\n' in menu_body
    assert '            if (current < 0) current = standard;\n' in menu_body
    assert 'next == standard ? NULL : option->values[next]' in menu_body
    assert 'option->default_choice' not in menu_body
    assert menu_body.count('fex_option_rows( rows, ids, ') == 2
    assert menu_body.count(', &kv, profile, ') == 2


result = run('original', header)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stdout + result.stderr
runtime_checks(runtime, launcher, settings)

mutants = {
    'Witcher on FEX': ('"Data", 1, NULL, NULL,', '"Data", 0, NULL, NULL,'),
    'DmC without TSO': ('"DevilGame", 0,\n      "FEX_TSOENABLED", "1",', '"DevilGame", 0,\n      "FEX_TSOENABLED", "0",'),
    'DmC told by Engine': ('"Binaries/Win32", "DevilGame", 0,', '"Binaries/Win32", "Engine", 0,'),
    'Styx without TSO': ('"Engine", 0,\n      "FEX_TSOENABLED", "1",', '"Engine", 0,\n      "FEX_TSOENABLED", "0",'),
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
    'the option not told apart': ('!strcmp( profile->fex_option, option->name ) &&', ''),
    'Unity without page tracking': ('"FEX_SMCCHECKS", "mtrack",', '"FEX_SMCCHECKS", "none",'),
    'IL2CPP taken for Mono': ('    if (game_profile_file( path, folder, "GameAssembly.dll" )) return 0;\n', ''),
    'Unity player without its data folder': (
        '    if (stem <= 0 || n < 0 || (size_t)n >= size || stat( data, &st ) || !S_ISDIR( st.st_mode )) return 0;',
        '    if (stem <= 0 || n < 0 || (size_t)n >= size) return 0;'),
    'Unity player without UnityPlayer.dll': (
        '    return game_profile_file( path, folder, "UnityPlayer.dll" ) || game_profile_file( path, folder, "GameAssembly.dll" ) ||',
        '    return game_profile_file( path, folder, "GameAssembly.dll" ) ||'),
    'Unity player without IL2CPP': (
        ' || game_profile_file( path, folder, "GameAssembly.dll" ) ||\n           game_profile_unity_mono( path );',
        ' ||\n           game_profile_unity_mono( path );'),
    'Unity player\'s backslashes kept': ("path[i] = (target[i] == '\\\\') ? '/' : target[i];", 'path[i] = target[i];'),
    'Unity player any program': (
        '           game_profile_unity_mono( path );\n}', '           1;\n}'),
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
    'FEX options as Autorun has them': (runtime, 'runtime',
        '        const char *value = option->values[standard];\n',
        '        const char *value = nx_fex_option_default( option );\n'),
    'the launcher shows FEX': (launcher, 'launcher',
        '    if (!p->settings.cpu_chosen) p->settings.fex = game_profile_fex( game_profile_find( p->path ), 0, 1 );\n', ''),
    'a reset kept as a choice': (launcher, 'launcher',
        '            p->settings.cpu_chosen = action != UI_ACTION_RESET;\n',
        '            p->settings.cpu_chosen = 1;\n'),
    'TSO off left out of the settings': (launcher, 'launcher',
        'next == standard ? NULL : option->values[next]',
        'next == option->default_choice ? NULL : option->values[next]'),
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
