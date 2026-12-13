#!/usr/bin/env python3
"""A game's first run: 720p and the lowest graphics settings
(source/first_run.h; runtime.c, runtime_first_run).

By default a Unity or Unreal Engine game's first
run starts at 1280x720 with its engine's lowest settings; what the player or
the game has set is kept. A Unity player's screen it asks for and has not
saved is filled by the registry server (check_registry_fill.py); an Unreal
game's GameUserSettings.ini is written only where it has none. Done once,
marked beside the game's settings file, not in the game's own files;
first-run-low=0 in its settings or no-first-run-low.txt in its folder turns
it off; other engines get a line and nothing else.

Runs tests/first_run.c on the header as it is and on mutants of it, and reads
the runtime's part from the source, with mutants of it too.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
header = (hw / 'source/first_run.h').read_text()
test = (hw / 'tests/first_run.c').read_text()
runtime = (hw / 'source/runtime.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='first-run-'))


def run(name, text):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/first_run.h').write_text(text)
    (tree / 'tests/first_run.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-g',
                            str(tree / 'tests/first_run.c'), '-o', str(tree / 'first_run')],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'first_run')], env=env, capture_output=True, text=True, timeout=60)


def block(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}\n', begin) + 3]


def runtime_checks(text):
    first = block(text, 'static void runtime_first_run( const char *target )')
    # On by default, reset for each game; the game's settings and the file in
    # its folder turn it off.
    assert 'static int runtime_first_run_low = 1;' in text
    reset = text.index('        runtime_first_run_low = 1;\n        runtime_first_run_low_from = "default";\n')
    read = text.index('if (launcher_kv_get( &kv, "first-run-low", low, sizeof(low) ))')
    assert reset < read
    assert 'runtime_first_run_low = strcmp( low, "0" ) && strcasecmp( low, "off" );' in text[read:read + 400]
    assert '"%.*sno-first-run-low.txt"' in first
    off_file = first.index('            runtime_first_run_low = 0;\n')
    # The step decides with the switch, the mark and the engine; each skip
    # says so and returns before anything is written.
    step = first.index('switch (first_run_step( runtime_first_run_low, marked, engine ))')
    assert off_file < step
    assert first.index('marked = mark[0] && !access( mark, F_OK );') < step
    for case in ('    case FIRST_RUN_SKIP_OFF:\n', '    case FIRST_RUN_SKIP_ENGINE:\n', '    case FIRST_RUN_SKIP_MARKED:\n'):
        at = first.index(case, step)
        assert first.index('log_line( "[FIRSTRUN]', at) < first.index('        return;\n', at) < \
            first.index('    }\n', step), case
    assert '[FIRSTRUN] engine not known' in first
    # The mark: beside the chosen program's settings, never in the game's files.
    assert 'launcher_program_settings_path( RUNTIME_DIR, settings_target, settings, sizeof(settings) )' in first
    assert 'first_run_mark_path( settings, mark, sizeof(mark) );' in first
    # Unity: the registry server's flag, only with its key known.
    unity = first.index('    if (engine == FIRST_RUN_UNITY)\n    {\n', step)
    assert first.index('if (!fill->enabled || !fill->unity[0])', unity) < first.index('fill->unity_screen = 1;', unity)
    # Unreal: the project's folder, %LOCALAPPDATA%, a failure not marked.
    assert 'first_run_unreal_seed( WINE_USER_DIR "/AppData/Local", project, major, what, sizeof(what) );' in first
    failed = first.index('if (result == FIRST_RUN_UNREAL_FAILED)')
    assert first.index('            return;\n', failed) < first.index('if (result == FIRST_RUN_UNREAL_KEPT)')
    mark = first.index('first_run_mark_write( mark, text )')
    assert mark > first.index('fill->unity_screen = 1;') and mark > failed
    # The engine: a Unity player first, else Unreal 4 or 5 by its resource.
    assert 'if (game_profile_unity_player( target, data, sizeof(data) )) engine = FIRST_RUN_UNITY;' in first
    major = block(text, 'static int runtime_unreal_major( const char *target )')
    assert 'const char *version_key[] = { "ProductVersion", NULL };' in major
    assert 'if (!unreal_engine_game( target, version )) return -1;\n    return first_run_unreal_major( version );' in major
    # After the registry fill names the Unity key, before the program runs.
    prepare = text.index('        runtime_registry_fill_prepare( target );\n        runtime_first_run( target );\n')
    assert prepare < text.index('status = runtime_prepare_arm64ec();', prepare)
    fill_prepare = block(text, 'static void runtime_registry_fill_prepare( const char *target )')
    assert 'memset( fill, 0, sizeof(*fill) );' in fill_prepare


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
runtime_checks(runtime)
print('the runtime: on by default, first-run-low=0 and no-first-run-low.txt, the mark beside the settings, '
      'Unity by the registry fill and Unreal by GameUserSettings.ini, before the program runs')

mutants = {
    'applied again when marked': ('    if (marked) return FIRST_RUN_SKIP_MARKED;', '    if (0 && marked) return FIRST_RUN_SKIP_MARKED;'),
    'the switch not read': ('    if (!enabled) return FIRST_RUN_SKIP_OFF;', '    if (0 && !enabled) return FIRST_RUN_SKIP_OFF;'),
    'any engine': ('    if (engine != FIRST_RUN_UNITY && engine != FIRST_RUN_UNREAL) return FIRST_RUN_SKIP_ENGINE;',
                   '    if (0 && engine != FIRST_RUN_UNITY) return FIRST_RUN_SKIP_ENGINE;'),
    'the mark inside the settings file': ('"%.*s" FIRST_RUN_MARK_SUFFIX, (int)(length - suffix)',
                                          '"%.*s" FIRST_RUN_MARK_SUFFIX, (int)length'),
    'UE5 taken for UE4': ('    if (product_version && strstr( product_version, "++UE5+" )) return 5;\n', ''),
    'UE5 in UE4\'s folder': ('        platforms[0] = "Windows";\n        return 1;',
                            '        platforms[0] = "WindowsNoEditor";\n        return 1;'),
    'an unknown version in one folder': ('    platforms[1] = "Windows";\n    return 2;', '    platforms[1] = "Windows";\n    return 1;'),
    'the program\'s name for the project': ('    n = snprintf( out, size, "%.*s", (int)len[3], part[3] );',
                                            '    n = snprintf( out, size, "%.*s", (int)len[0], part[0] );'),
    'any folder a Binaries': ('    if (len[2] != 8 || strncasecmp( part[2], "Binaries", 8 )) return 0;\n', ''),
    'Win32 not known': ('(strncasecmp( part[1], "Win64", 5 ) && strncasecmp( part[1], "Win32", 5 ))',
                        'strncasecmp( part[1], "Win64", 5 )'),
    'a settings file there written over': ('        if (!access( path, F_OK ))\n        {\n'
                                           '            snprintf( what, what_size, "%s\\\\Saved',
                                           '        if (0)\n        {\n'
                                           '            snprintf( what, what_size, "%s\\\\Saved'),
    'truncated instead of created': ('O_WRONLY | O_CREAT | O_EXCL', 'O_WRONLY | O_CREAT | O_TRUNC'),
    'a high shadow quality': ('"sg.ShadowQuality=0\\r\\n"', '"sg.ShadowQuality=3\\r\\n"'),
    'textures not lowered': ('"sg.TextureQuality=0\\r\\n"', '"sg.TextureQuality=2\\r\\n"'),
    '1080p': ('"ResolutionSizeX=1280\\r\\n"', '"ResolutionSizeX=1920\\r\\n"'),
    'no version, so the engine deletes it': ('           "Version=5\\r\\n";', '           "Version=0\\r\\n";'),
    'resolution scaled down': ('"sg.ResolutionQuality=100.000000\\r\\n"', '"sg.ResolutionQuality=50.000000\\r\\n"'),
    'exclusive full screen': ('"FullscreenMode=1\\r\\n"', '"FullscreenMode=0\\r\\n"'),
    'LF only': ('"[ScalabilityGroups]\\r\\n"', '"[ScalabilityGroups]\\n"'),
    'the folders not made': ('        if (mkdir( copy, 0777 ) && errno != EEXIST) return 0;\n', ''),
    'a failed folder taken as done': ('            snprintf( failed, sizeof(failed), "%s\\\\Saved\\\\Config\\\\%s not made (errno %d)", project, platforms[i],\n'
                                      '                      errno );\n            break;',
                                      '            continue;'),
    'the mark\'s line not written': ('    ok = fprintf( file, "%s\\n", text ) > 0;', '    ok = fputs( "\\n", file ) >= 0 && text;'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-').replace('\'', ''), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

runtime_mutants = {
    'off by default': ('static int runtime_first_run_low = 1;', 'static int runtime_first_run_low = 0;'),
    'not reset for the next game': ('        runtime_first_run_low = 1;\n        runtime_first_run_low_from = "default";\n', ''),
    'the setting not read': ('runtime_first_run_low = strcmp( low, "0" ) && strcasecmp( low, "off" );',
                             'runtime_first_run_low = 1;'),
    'the file in its folder not read': ('            runtime_first_run_low = 0;\n            runtime_first_run_low_from = "no-first-run-low.txt";\n',
                                        '            runtime_first_run_low_from = "no-first-run-low.txt";\n'),
    'the mark not looked at': ('    marked = mark[0] && !access( mark, F_OK );', '    marked = 0;'),
    'the mark not written': ('    else if (!first_run_mark_write( mark, text ))', '    else if (0)'),
    'a failure marked': ('            log_line( "[FIRSTRUN] Unreal: not applied, %%LOCALAPPDATA%%\\\\%s; tried again next run", what );\n            return;\n',
                         '            log_line( "[FIRSTRUN] Unreal: not applied, %%LOCALAPPDATA%%\\\\%s; tried again next run", what );\n'),
    'Unity without its key': ('        if (!fill->enabled || !fill->unity[0])\n', '        if (0)\n'),
    'Unity not told to the server': ('        fill->unity_screen = 1;\n', ''),
    'after the program starts': ('        runtime_registry_fill_prepare( target );\n        runtime_first_run( target );\n',
                                 '        runtime_registry_fill_prepare( target );\n'),
    'Unreal by name only': ('    if (!unreal_engine_game( target, version )) return -1;\n    return first_run_unreal_major( version );',
                            '    if (!unreal_engine_game( target, NULL )) return -1;\n    return first_run_unreal_major( version );'),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_checks(runtime.replace(old, new))
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')
print(f'First run check passed; scratch in {work}')
