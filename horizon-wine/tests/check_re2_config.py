#!/usr/bin/env python3
"""Resident Evil 2 on Direct3D DXVK + VKD3D: its re2_config.ini at its lowest
graphics settings (source/games/re2_config.h; runtime.c, runtime_re2_settings).

On Direct3D 12 the game ran out of memory in its first scene
In that mode every
setting that costs memory at its lowest or off, by the game's menu read by
us and its own lowest preset (re2_config_default.ini): 24 lines. Each run, game-config=0 or no-game-config.txt
turns it off, and Direct3D 11 is left to the game.

Runs tests/re2_config.c on the header as it is and on mutants of it, and reads
the runtime's part from the source, with mutants of it too."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
header = (hw / 'source/games/re2_config.h').read_text()
test = (hw / 'tests/re2_config.c').read_text()
runtime = (hw / 'source/runtime.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='re2-config-'))


def run(name, text):
    tree = work / name
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'source/games/re2_config.h').write_text(text)
    (tree / 'tests/re2_config.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-g',
                            str(tree / 'tests/re2_config.c'), '-o', str(tree / 're2_config')],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 're2_config')], env=env, capture_output=True, text=True, timeout=60)


def block(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}\n', begin) + 3]


def runtime_checks(text):
    settings = block(text, 'static void runtime_re2_settings( const char *target )')
    # Its program only, on Direct3D DXVK + VKD3D only, the game-config switch
    # first: a player who turned it off gets the file as it is.
    assert 'if (strcasecmp( path_basename( target ), "re2.exe" )) return;' in settings
    mode = settings.index('    if (runtime_d3d != LAUNCHER_D3D_DXVK_VKD3D)\n#endif\n    {\n')
    switch = settings.index('    if (!runtime_game_config)\n    {\n        log_line( "[PROFILE] Resident Evil 2: " RE2_CONFIG_FILE')
    switch_end = settings.index('        return;\n', switch)
    read = settings.index('if ((file = fopen( path, "rb" )))')
    assert mode < switch < read
    assert settings.index('"[PROFILE] Resident Evil 2: not on Direct3D DXVK + VKD3D', mode) < switch
    # The file beside the program; too large left alone; written whole beside
    # it, then put in its place, the old one back on a failure.
    assert 'snprintf( path, sizeof(path), "%s/" RE2_CONFIG_FILE, dir )' in settings
    assert 'if (size == sizeof(text))\n        {\n' in settings
    lowered = settings.index('result = re2_config_lower( text, size, lowered, sizeof(lowered), changes, sizeof(changes) );')
    assert settings.index('if (result < 0)\n    {\n', lowered) < settings.index('if (!result)\n    {\n', lowered)
    write = settings.index('if ((file = fopen( temporary, "wb" )))')
    assert lowered < write
    assert 'failed = fwrite( lowered, 1, size, file ) != size;' in settings
    assert 'failed |= fclose( file ) != 0;' in settings
    assert 'failed = (remove( backup ) && errno != ENOENT) || rename( path, backup );' in settings
    assert 'if (!failed) failed = rename( temporary, path ) != 0;' in settings
    assert 'if (failed && moved) rename( backup, path );' in settings
    assert 'if (!failed && !made)' in settings
    assert settings.index('        made = 0;\n') < lowered
    # What was done in the log, each line changed named.
    assert '"line(s): %s; the game\'s menu changes them until it closes, game-config=0 turns it off"' in settings
    # Before the program runs, after the settings the switch is read from.
    call = text.index('        runtime_opengl_diagnostics( target );\n        runtime_re2_settings( target );\n')
    params = text.index('        params = runtime_create_process_params( target, &main_nt_name, dos_path, sizeof(dos_path) );')
    assert params < call
    assert '#include "games/re2_config.h"' in text
    return switch_end


test_result = run('as-is', header)
print(test_result.stdout, end='')
assert test_result.returncode == 0, test_result.stdout + test_result.stderr
runtime_checks(runtime)
print('the runtime: re2.exe on DXVK + VKD3D only, game-config=0 first, the file replaced whole, logged, '
      'before the program runs')

mutants = {
    'image quality left high': ('{ "PCImage_Quality", "0" }', '{ "PCImage_Quality", "5" }'),
    'ray tracing left on': ('{ "PCRaytracingReflection", "0" }', '{ "PCRaytracingReflection", "1" }'),
    'shadow cache on': ('{ "PCShadowCacheEnable", "1" }', '{ "PCShadowCacheEnable", "0" }'),
    'the API written': ('    { "PCRenderingMethod", "1" },        /* Interlaced; 0 is Normal */\n',
                        '    { "PCRenderingMethod", "1" },        /* Interlaced; 0 is Normal */\n    { "PCDXver", "DirectX11" },\n'),
    'lens distortion on': ('{ "PCLensDistortion", "2" }', '{ "PCLensDistortion", "1" }'),
    'particle lighting high': ('{ "PCParticleLight", "1" }', '{ "PCParticleLight", "0" }'),
    'rendering method left normal': ('{ "PCRenderingMethod", "1" }', '{ "PCRenderingMethod", "0" }'),
    'anti-aliasing left': ('    { "PCAntiAliasing", "0" },           /* Off */\n', ''),
    'a setting forgotten': ('    { "PCVolumeLight", "0" },            /* Off */\n', ''),
    'case taken as it is': ('|| strncasecmp( key, want->key, key_length )) continue;', '|| strncmp( key, want->key, key_length )) continue;'),
    'a key by its start': ('if (strlen( want->key ) != key_length || ', 'if ('),
    'every section the game\'s': ('            if (in_section) had_section = 1;',
                                  '            in_section = 1;\n            if (in_section) had_section = 1;'),
    'lines missing not added': ('        if (seen[i]) continue;', '        if (seen[i] || 1) continue;'),
    'missing lines after the next section': (
        '            if (in_section &&\n                !re2_config_put_missing', '            if (0 &&\n                !re2_config_put_missing'),
    'no section made': ('        if (!had_section &&\n', '        if (0 &&\n'),
    'LF in a CRLF file': ('memchr( in, \'\\r\', in_size ) ? "\\r\\n" : "\\n"', '"\\n"'),
    'the line end lost': ('                                     length - (size_t)(value + value_length - line) )) return -1;',
                          '                                     0 )) return -1;'),
    'a line as it was counted': ('                changed++;\n', ''),
    'too small taken': ('    if (length >= size - *used) return 0;', '    if (length > size - *used) length = size - *used - 1;'),
    'the last line run on': ("        if (used && out[used - 1] != '\\n' && !re2_config_put", "        if (0 && !re2_config_put"),
    'written again when done': ('    if ((!had_section || in_section) && i < RE2_CONFIG_LOWEST_COUNT)',
                                '    if (!had_section || in_section)'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-').replace('\'', ''), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

runtime_mutants = {
    'any program': ('    if (strcasecmp( path_basename( target ), "re2.exe" )) return;\n', ''),
    'any Direct3D': ('    if (runtime_d3d != LAUNCHER_D3D_DXVK_VKD3D)\n#endif\n',
                     '    if (0)\n#endif\n'),
    'the switch not read': ('    if (!runtime_game_config)\n    {\n        log_line( "[PROFILE] Resident Evil 2: " RE2_CONFIG_FILE',
                            '    if (0)\n    {\n        log_line( "[PROFILE] Resident Evil 2: " RE2_CONFIG_FILE'),
    'written over in place': ('if ((file = fopen( temporary, "wb" )))', 'if ((file = fopen( path, "wb" )))'),
    'a short write taken': ('failed = fwrite( lowered, 1, size, file ) != size;', 'failed = 0; fwrite( lowered, 1, size, file );'),
    'the old file not moved aside': ('failed = (remove( backup ) && errno != ENOENT) || rename( path, backup );', 'failed = 0;'),
    'the old file not put back': ('if (failed && moved) rename( backup, path );', 'if (0) rename( backup, path );'),
    'not called': ('        runtime_opengl_diagnostics( target );\n        runtime_re2_settings( target );\n',
                   '        runtime_opengl_diagnostics( target );\n'),
    'a new file taken as there': ('        made = 0;\n', ''),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_checks(runtime.replace(old, new))
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')
print(f'RE2 config check passed; scratch in {work}')
