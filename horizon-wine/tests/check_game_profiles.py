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
    (tree / 'source/carafe_dxvk.h').write_text((source / 'carafe_dxvk.h').read_text())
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
    # x87's precision said in an [INIT] line after [FEX], with where it came
    # from: the value the game's environment gets, not the catalog's default.
    x87 = runtime.index('        else if (option->id == NX_FEX_X87_REDUCED)\n'
                        '        {\n'
                        '            x87 = nx_fex_option_choice( option, value );\n', env)
    assert x87 < env_end < runtime.index('    log_line( "[INIT] x87 under FEX: %s (FEX_X87REDUCEDPRECISION=%d, %s)', env_end)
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
    # A profile's DXVK (runtime_profile_dxvk): taken only when that version
    # is on the card, over the game's choice with a [PROFILE] line, its
    # dxvk.conf lines after the launcher's and before the DXVK options of
    # the game's settings and its own dxvk.conf, all before the version is
    # resolved for the options and written to the file DXVK reads.
    fn = runtime.index('static int runtime_profile_dxvk(')
    body = runtime[fn:runtime.index('\n}\n', fn)]
    # game-fix=0 turns the profile's DXVK off, before anything is taken,
    # and it is read from the game's settings before the DXVK block.
    opt_out = body.index('    if (!runtime_game_fix)\n    {\n'
                         '        log_line( "[PROFILE] %s: game-fix=0 in the game\'s settings; DXVK %s and its dxvk.conf lines left out, "\n'
                         '                  "the game\'s DXVK and settings stay as they are", profile->name, profile->dxvk_version );\n'
                         '        return 1;\n    }\n')
    assert runtime.index('                    runtime_game_fix = strcmp( fix, "0" ) && strcasecmp( fix, "off" );\n') < \
        runtime.index('                    if (!runtime_profile_dxvk( game_profile_find( target ), machine,\n')
    installed = body.index('    if (!dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine, profile->dxvk_version ))\n'
                           '    {\n        log_line( "[PROFILE] %s: DXVK %s is not on the card;')
    kept = body.index('        return 1;\n    }\n', installed)
    over = body.index('        log_line( "[PROFILE] %s: DXVK %s over the game\'s choice, %s %s (%s)"', kept)
    taken = body.index('    runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;\n'
                       '    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s", profile->dxvk_version );\n', over)
    lines = body.index('    if (!launcher_dxvk_config_add( conf, size, profile->dxvk_conf, strlen( profile->dxvk_conf ) )) return 0;\n',
                       taken)
    assert body.index('log_line( "[PROFILE] %s: dxvk.conf gets %s", profile->name, lines );', lines)
    assert opt_out < installed < kept < over < taken < lines
    read = runtime.index('            memcpy( runtime_dxvk_version, settings.dxvk_version, sizeof(runtime_dxvk_version) );\n')
    launcher_lines = runtime.index('                if (!launcher_dxvk_config( &settings, graphics.text, sizeof(graphics.text) ))\n', read)
    profile = runtime.index('                    if (!runtime_profile_dxvk( game_profile_find( target ), machine,\n'
                            '                                               graphics.text, sizeof(graphics.text) ))\n', launcher_lines)
    resolve = runtime.index('                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );\n',
                            profile)
    options = runtime.index('dxvk_options_apply( &kv, runtime_dxvk_source, selected.version,', resolve)
    game = runtime.index('                        strcpy( slash + 1, "dxvk.conf" );\n', options)
    saved = runtime.index('launcher_kv_save( &graphics, WINE_USER_DIR "/AppData/Local/Autorun/dxvk.conf" )', game)
    assert read < launcher_lines < profile < resolve < options < game < saved


result = run('original', header)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stdout + result.stderr
runtime_checks(runtime, launcher, settings)

DXVK_LINE = '      "3.1.1-autorun", "d3d11.downscaleTextures = 512\\nd3d11.downscaleLevels = 2\\ndxvk.maxChunkSize = 32\\n", NULL },\n'
REPLACED_DXVK = DXVK_LINE + '    /* Resident Evil 2 (2019)'
RE2_DXVK = DXVK_LINE + '    /* FEX_X87REDUCEDPRECISION=1'
mutants = {
    'Witcher on FEX': ('"Data", 1, NULL, NULL,', '"Data", 0, NULL, NULL,'),
    'DmC without TSO': ('"DevilGame", 0,\n      "FEX_TSOENABLED", "1",', '"DevilGame", 0,\n      "FEX_TSOENABLED", "0",'),
    'DmC told by Engine': ('"Binaries/Win32", "DevilGame", 0,', '"Binaries/Win32", "Engine", 0,'),
    'DmC on the game\'s DXVK': ('x86 store order", CARAFE_DXVK_VERSION, NULL,', 'x86 store order", NULL, NULL,'),
    'DmC on our DXVK without Carafe\'s patches': ('x86 store order", CARAFE_DXVK_VERSION, NULL,',
                                                  'x86 store order", "3.1.1-autorun", NULL,'),
    'DmC\'s DXVK without its reason': ('"its Direct3D 9 calls took a core', '"its calls took a core'),
    'Styx on Carafe\'s DXVK too': ('x86 store order", NULL, NULL, NULL },', 'x86 store order", CARAFE_DXVK_VERSION, NULL, NULL },'),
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
    'Replaced in a folder of its own': ('"Replaced", "Replaced.exe", "", "Replaced_Data",',
                                        '"Replaced", "Replaced.exe", "Bin", "Replaced_Data",'),
    'Replaced without its data folder': ('"Replaced", "Replaced.exe", "", "Replaced_Data",',
                                         '"Replaced", "Replaced.exe", "", "Data",'),
    # Replaced's DXVK line, told from Resident Evil 2's same one by what follows it.
    'Replaced with the release DXVK': (REPLACED_DXVK, REPLACED_DXVK.replace('"3.1.1-autorun"', '"3.1.1"')),
    'Replaced textures kept': (REPLACED_DXVK, REPLACED_DXVK.replace('downscaleTextures = 512', 'downscaleTextures = 0')),
    'Replaced halved once': (REPLACED_DXVK, REPLACED_DXVK.replace('downscaleLevels = 2', 'downscaleLevels = 1')),
    'Replaced chunks as DXVK has them': (REPLACED_DXVK, REPLACED_DXVK.replace('maxChunkSize = 32', 'maxChunkSize = 0')),
    'Resident Evil 2 textures kept': (RE2_DXVK, RE2_DXVK.replace('downscaleTextures = 512', 'downscaleTextures = 0')),
    'Resident Evil 2 chunks as DXVK has them': (RE2_DXVK, RE2_DXVK.replace('maxChunkSize = 32', 'maxChunkSize = 0')),
    'Resident Evil 2 under a folder': ('"Resident Evil 2", "re2.exe", "", "",', '"Resident Evil 2", "re2.exe", "Bin", "",'),
    'Resident Evil 2 by another name': ('"Resident Evil 2", "re2.exe", "", "",', '"Resident Evil 2", "re3.exe", "", "",'),
    'Resident Evil 2 on the game\'s DXVK': ('"Resident Evil 2", "re2.exe", "", "", 0, NULL, NULL,\n      "its textures and DXVK\'s memory chunks did not fit the console\'s memory",\n      "3.1.1-autorun"',
                                           '"Resident Evil 2", "re2.exe", "", "", 0, NULL, NULL,\n      "its textures and DXVK\'s memory chunks did not fit the console\'s memory",\n      NULL'),
    'GTA San Andreas reduced x87': ('"gta_sa.exe", "", "models", 0, "FEX_X87REDUCEDPRECISION", "0",',
                                    '"gta_sa.exe", "", "models", 0, "FEX_X87REDUCEDPRECISION", "1",'),
    'Steam GTA San Andreas left out': ('"gta-sa.exe", "", "models",', '"gta-sa.dll", "", "models",'),
    'GTA San Andreas without models': ('"gta_sa.exe", "", "models",', '"gta_sa.exe", "", "",'),
    'no folders taken as any': (': snprintf( suffix, sizeof(suffix), "/%s", profile->program );',
                                ': snprintf( suffix, sizeof(suffix), "%s", profile->program );'),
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
    'a profile DXVK not on the card taken': (runtime, 'runtime',
        '    if (!dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine, profile->dxvk_version ))\n',
        '    if (0)\n'),
    'the game\'s DXVK kept silently': (runtime, 'runtime',
        '        log_line( "[PROFILE] %s: DXVK %s over the game\'s choice, %s %s (%s)"',
        '        log_line( "[PROFILE] %s: DXVK %s (%s %s, %s)"'),
    'the profile\'s DXVK resolved too late': (runtime, 'runtime',
        '                    if (!runtime_profile_dxvk( game_profile_find( target ), machine,\n'
        '                                               graphics.text, sizeof(graphics.text) ))\n'
        '                    {\n'
        '                        log_line( "[DXVK] the game profile\'s settings exceed the configuration limit" );\n'
        '                        return return_to_launcher();\n'
        '                    }\n'
        '                    runtime_carafe_dxvk( target, game_profile_find( target ), machine );\n'
        '                    if (!runtime_low_memory_dxvk( machine, graphics.text, sizeof(graphics.text) ))\n'
        '                    {\n'
        '                        log_line( "[DXVK] the low-memory settings exceed the configuration limit" );\n'
        '                        return return_to_launcher();\n'
        '                    }\n'
        '                    runtime_dxvk_stand_in( machine );\n'
        '                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );\n',
        '                    runtime_carafe_dxvk( target, game_profile_find( target ), machine );\n'
        '                    if (!runtime_low_memory_dxvk( machine, graphics.text, sizeof(graphics.text) ))\n'
        '                    {\n'
        '                        log_line( "[DXVK] the low-memory settings exceed the configuration limit" );\n'
        '                        return return_to_launcher();\n'
        '                    }\n'
        '                    runtime_dxvk_stand_in( machine );\n'
        '                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );\n'
        '                    if (!runtime_profile_dxvk( game_profile_find( target ), machine,\n'
        '                                               graphics.text, sizeof(graphics.text) ))\n'
        '                    {\n'
        '                        log_line( "[DXVK] the game profile\'s settings exceed the configuration limit" );\n'
        '                        return return_to_launcher();\n'
        '                    }\n'),
    'game-fix=0 does not turn the profile DXVK off': (runtime, 'runtime',
        '    if (!runtime_game_fix)\n    {\n        log_line( "[PROFILE] %s: game-fix=0',
        '    if (0)\n    {\n        log_line( "[PROFILE] %s: game-fix=0'),
    'game-fix read after the profile DXVK': (runtime, 'runtime',
        '            {\n                char fix[8];\n\n                if (launcher_kv_get( &kv, "game-fix", fix, sizeof(fix) ))\n'
        '                    runtime_game_fix = strcmp( fix, "0" ) && strcasecmp( fix, "off" );\n            }\n',
        ''),
    'the profile\'s lines left out': (runtime, 'runtime',
        '    if (!launcher_dxvk_config_add( conf, size, profile->dxvk_conf, strlen( profile->dxvk_conf ) )) return 0;\n', ''),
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
