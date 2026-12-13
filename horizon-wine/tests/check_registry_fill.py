#!/usr/bin/env python3
"""The registry server's filling of a copied game's keys
(dlls/ntdll/unix/horizon_registry_fill.h, used by horizon_registry_server.h):
a key under Software the game asks for and lacks is made when one of its
names names it, persistent, and a value it asks for in such a key is written
when its name or its key says what it holds; others' keys, values already
there and serials are left alone. A Unity player's key, named by its
app.info, is the game's, and the quality level it lacks there is the first
(DWORD 0, a [UNITY] line); on the game's first run (first_run.h) its
screen size and mode it lacks are 1280x720 in a full-screen window (a
[FIRSTRUN] Unity: line). Runs tests/registry_server.c (test_fill) as
it is, then makes sure each of a few mutants of the two headers fails it, and
that runtime.c gives the server the game's names before the game starts and
leaves Zero Hour to its own fix.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
server = (unix / 'horizon_registry_server.h').read_text()
fill = (unix / 'horizon_registry_fill.h').read_text()
test = (root / 'horizon-wine/tests/registry_server.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
work = Path(tempfile.mkdtemp(prefix='registry-fill-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
         '-fsanitize=address,undefined', '-fno-omit-frame-pointer', f'-I{root / "include"}']
if 'clang' not in Path(cc).name:
    flags += ['-Wno-misleading-indentation', '-Wno-format-truncation']

# runtime.c: the names go to the server after the other games' registry fixes
# and the values of a GOG game's install script (check_gog_script.py), and
# before the program runs; registry-fill=0 and Zero Hour keep it off.
prepare = runtime[runtime.index('static void runtime_registry_fill_prepare'):]
prepare = prepare[:prepare.index('\n}\n')]
peb = runtime.index('log_line( "[PEB] image=%s nt=\\\\??\\\\%s", dos_path, dos_path );')
before = '        runtime_dxhr_settings( target );\n        runtime_gog_registry( target );\n'
assert runtime.index('        runtime_registry_fill_prepare( target );\n', peb) == \
    runtime.index(before, peb) + len(before)
assert 'extern struct horizon_registry_fill horizon_registry_fill;' in runtime
assert 'if (!runtime_registry_fill_game)' in prepare
assert 'generals_folder_kind' in prepare and 'GENERALS_FOLDER_ZH' in prepare
for key in ('"CompanyName"', '"ProductName"', '"InternalName"', '"OriginalFilename"', '"ProductVersion"'):
    assert key in prepare, key
assert 'fill->enabled = 1;' in prepare
# A Unity player's key from its app.info, read once the fill is on, before
# it is enabled, and enough alone when no other name was found.
unity = runtime[runtime.index('static void runtime_unity_quality('):]
unity = unity[:unity.index('\n}\n')]
assert 'if (!game_profile_unity_player( target, data, sizeof(data) )) return;' in unity
assert 'snprintf( path, sizeof(path), "%s/app.info", data );' in unity
assert 'if (!horizon_fill_unity( fill, text, len ))' in unity
assert prepare.index('if (!runtime_registry_fill_game)') < prepare.index('    runtime_unity_quality( target, fill );\n') < \
    prepare.index('    if (!fill->count && !fill->unity[0])\n') < prepare.rindex('fill->enabled = 1;')
assert prepare.rindex('fill->enabled = 1;') > prepare.rindex('horizon_fill_add(')
settings = (root / 'horizon-wine/source/launcher_settings.h').read_text()
assert 'settings->registry_fill = launcher_setting_state( kv, "registry-fill" ) != 0;' in settings
assert 'launcher_kv_set( kv, "registry-fill", settings->registry_fill ? NULL : "0" )' in settings


def run(name, server_text, fill_text):
    tree = work / name
    (tree / 'dlls/ntdll/unix').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir(parents=True)
    (tree / 'scratch').mkdir()
    for header in ('horizon_registry.h', 'horizon_registry_wire.h', 'horizon_registry_paths.h',
                   'horizon_runtime_paths.h', 'horizon_wic_registry.h'):
        (tree / 'dlls/ntdll/unix' / header).write_text((unix / header).read_text())
    (tree / 'dlls/ntdll/unix/horizon_registry_server.h').write_text(server_text)
    (tree / 'dlls/ntdll/unix/horizon_registry_fill.h').write_text(fill_text)
    (tree / 'horizon-wine/tests/registry_server.c').write_text(test)
    built = subprocess.run([cc, *flags, str(tree / 'horizon-wine/tests/registry_server.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True)


result = run('original', server, fill)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert 'Registry fill:' in result.stdout

# (file, [(old, new), ...]): 's' the server, 'f' the fill header.
mutants = {
    'no Hungarian prefix': ('f', [('static const char *const hungarian[] = { "str", "sz", "s" };',
                                   'static const char *const hungarian[] = { "str", "sz", "x" };')]),
    'any lowercase start a prefix': ('f', [("value[prefix] >= 'A' && value[prefix] <= 'Z'", "value[prefix]")]),
    'the prefix read without its capital': ('f', [('return horizon_fill_value_kind( value + prefix );',
                                                   'return horizon_fill_value_kind( value + prefix + 1 );')]),
    'any key the game\'s': ('f', [('    return owner;\n}', '    return 1;\n}')]),
    'the company owns its other games': ('f', [('if (!fill->names[i].product && (components > 1 || *end)) continue;',
                                                'if (!fill->names[i].product && !components) continue;')]),
    'Windows\' branches not left out': ('f', [('    if (horizon_fill_noise( rest )) return 0;\n', '')]),
    'Wow6432Node not looked through': ('f', [('    if (!strncasecmp( rest, "Wow6432Node\\\\", 12 )) rest += 12;\n', '')]),
    'The kept': ('f', [('(text[3] == \' \' || text[3] == \'_\' || text[3] == \'-\')) i = 4;', '0) i = 4;')]),
    'generic names taken': ('f', [('if (!strcmp( name, generic[i] )) return 1;', 'if (!strcmp( name, generic[i] ) && 0) return 1;')]),
    'off taken for on': ('both', [('    if (!fill->enabled || !normal_size) return 0;', '    if (!normal_size) return 0;'),
                                  ('            horizon_registry_fill.enabled &&\n            horizon_registry_fill_key(',
                                   '            horizon_registry_fill_key('),
                                  ('        else if (status == HORIZON_REG_NAME_NOT_FOUND && horizon_registry_fill.enabled &&\n',
                                   '        else if (status == HORIZON_REG_NAME_NOT_FOUND &&\n')]),
    'values there written over': ('s', [('        else if (status == HORIZON_REG_NAME_NOT_FOUND && horizon_registry_fill.enabled &&\n'
                                         '                 horizon_registry_fill_value(',
                                         '        if (horizon_registry_fill.enabled &&\n                 horizon_registry_fill_value(')]),
    'serials guessed': ('f', [('    case HORIZON_FILL_SECRET: return -1;\n',
                               '    case HORIZON_FILL_SECRET: text = fill->folder; kind_name = "?"; break;\n')]),
    'serial named each time': ('s', [('if (horizon_registry_fill_refused[i] == hash) return 0;', 'if (0) return 0;')]),
    'keys made volatile': ('s', [('horizon_reg_create( &horizon_registry, base, name, at, attributes, 0, NULL, 0, &key );',
                                  'horizon_reg_create( &horizon_registry, base, name, at, attributes, '
                                  'HORIZON_REG_OPTION_VOLATILE, NULL, 0, &key );')]),
    'only the last part made': ('s', [('        if (at < len && (name[at / 2] != \'\\\\\' || name[at / 2 - 1] == \'\\\\\')) continue;\n',
                                       '        if (at < len) continue;\n')]),
    'Mafia\'s settings of another version': ('f', [('    0x14,                    /* the block\'s version */',
                                                     '    0x13,                    /* the block\'s version */')]),
    'Mafia windowed': ('f', [('    0x01,                    /* full screen */', '    0x00,                    /* full screen */')]),
    'known value for any key ending so': ('f', [('            (key < len && normal[len - key - 1] != \'\\\\\')) continue;',
                                                 '            0) continue;')]),
    'folder for a version': ('f', [('    case HORIZON_FILL_VERSION: text = fill->version;', '    case HORIZON_FILL_VERSION: text = fill->folder;')]),
    'Unity hash added, not xored': ('f', [('    while (*name) hash = hash * 33 ^ (unsigned char)*name++;',
                                          '    while (*name) hash = hash * 33 + (unsigned char)*name++;')]),
    'Unity quality the highest': ('f', [('        memset( data, 0, 4 );\n', '        memset( data, 0xff, 4 );\n')]),
    'Unity quality as a string': ('f', [('        *type = 4;  /* REG_DWORD */', '        *type = 1;')]),
    'Unity quality in any key': ('f', [('    return fill->unity[0] && !strcmp( normal, fill->unity ) && !strcasecmp( value, quality );',
                                        '    return fill->unity[0] && normal && !strcasecmp( value, quality );')]),
    'Unity saved level not said': ('s', [('        if (status == HORIZON_REG_SUCCESS)\n            horizon_registry_unity_saved(',
                                          '        if (0)\n            horizon_registry_unity_saved(')]),
    'Unity saved level said each time': ('s', [('    horizon_registry_unity_said = 1;\n    horizon_fill_unity_saved(',
                                                '    horizon_fill_unity_saved(')]),
    'Unity saved level read wrong': ('f', [('    level = data[0] | data[1] << 8', '    level = data[1] | data[1] << 8')]),
    'Unity key in the machine\'s hive': ('f', [('!strcmp( hive, "HKCU\\\\Software\\\\" ) && ', '')]),
    'Unity key not owned': ('f', [('    if (!owner && fill->unity[0] && ', '    if (0 && fill->unity[0] && ')]),
    'Unity product line taken whole': ('f', [('    if ((end = memchr( second, \'\\n\', rest ))) rest = end - second;\n', '')]),
    'Unity one line taken': ('f', [('    if (!end) return 0;\n    first = end - text;',
                                    '    if (!end) end = text + len;\n    first = end - text;')]),
    'Unity line tagged as the others': ('s', [('fill == 3 ? "[FIRSTRUN] Unity:" : fill > 1 ? "[UNITY]" : "[REGFILL]"',
                                               '"[REGFILL]"')]),
    'Unity screen on every run': ('f', [('    if (!fill->unity_screen || !fill->unity[0] || strcmp( normal, fill->unity )) return NULL;',
                                         '    if (!fill->unity[0] || strcmp( normal, fill->unity )) return NULL;')]),
    'Unity screen in any key': ('f', [('    if (!fill->unity_screen || !fill->unity[0] || strcmp( normal, fill->unity )) return NULL;',
                                       '    if (!fill->unity_screen || !fill->unity[0] || !normal) return NULL;')]),
    'Unity screen 1080p': ('f', [('{ "Screenmanager Resolution Height", 720,', '{ "Screenmanager Resolution Height", 1080,')]),
    'Unity screen exclusive': ('f', [('{ "Screenmanager Fullscreen mode", 1,', '{ "Screenmanager Fullscreen mode", 0,')]),
    'Unity screen byte order': ('f', [('        data[1] = (screen->data >> 8) & 0xff;\n', '        data[1] = 0;\n')]),
    'Unity screen by name without hash': ('f', [('        if (!strcasecmp( value, name )) return &values[i];',
                                                 '        if (!strncasecmp( value, name, strlen( values[i].name ) )) return &values[i];')]),
    'Unity screen counted as the quality level': ('s', [('    if (fill == 2) horizon_registry_unity_said = 1;',
                                                         '    if (fill > 1) horizon_registry_unity_said = 1;')]),
    'line written under the lock': ('s', [('    if (fill[0] && &wine_nx_runtime_trace) wine_nx_runtime_trace( fill );\n', ''),
                                          ('done:\n    pthread_mutex_unlock( &horizon_server_objects_mutex );\n',
                                           'done:\n    if (fill[0] && &wine_nx_runtime_trace) wine_nx_runtime_trace( fill );\n'
                                           '    pthread_mutex_unlock( &horizon_server_objects_mutex );\n')]),
}
for name, (which, changes) in mutants.items():
    server_text, fill_text = server, fill
    for old, new in changes:
        if which == 's' or (which == 'both' and server_text.count(old)):
            assert server_text.count(old) == 1, name
            server_text = server_text.replace(old, new)
        else:
            assert fill_text.count(old) == 1, name
            fill_text = fill_text.replace(old, new)
    result = run(name.replace(' ', '-').replace('\'', ''), server_text, fill_text)
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Registry fill check passed; scratch in {work}')
