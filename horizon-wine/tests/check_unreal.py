#!/usr/bin/env python3
"""Unreal Engine games (source/games/unreal.h; runtime.c).

The bootstrapper <Name>.exe only checks the Windows components and starts
<Name>/Binaries/Win64/<Name>-Win64-Shipping.exe as a second process, which
Horizon refuses (Queen's Domain). Chosen to start, it is replaced by that
game when the game is there and the bootstrapper's version resource names
it BootstrapPackagedGame; unreal-shipping=0 in its settings keeps it, and its
settings stay the ones that apply (runtime_settings_target).

Unreal Engine 3 says nothing of itself in its version resource: a program in
<Root>/Binaries[/Win32|/Win64] with a <Folder>/Cooked* beside it is one
(unreal3_engine_game), and its first run in Auto starts with Horizon as UE4's
and UE5's do (DmC reached the 96 threads under Standard).

Runs tests/unreal.c on the header as it is and on mutants of it, and reads
the runtime's part from the source, with mutants of it too.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
header = (hw / 'source/games/unreal.h').read_text()
test = (hw / 'tests/unreal.c').read_text()
runtime = (hw / 'source/runtime.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='unreal-'))


def run(name, text):
    tree = work / name
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/games/unreal.h').write_text(text)
    (tree / 'tests/unreal.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-g',
                            str(tree / 'tests/unreal.c'), '-o', str(tree / 'unreal')], capture_output=True, text=True)
    if built.returncode:
        return built
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'unreal')], env=env, capture_output=True, text=True, timeout=60)


def block(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}\n', begin) + 3]


def runtime_checks(text):
    swap = block(text, 'static int runtime_unreal_bootstrapper( char *target, size_t size, int enabled )')
    # The game must be there, and the bootstrapper named so, before anything changes.
    there = swap.index('if (!unreal_shipping_beside( target, shipping, sizeof(shipping) ) || access( shipping, F_OK )) return 0;')
    named = swap.index('if (!unreal_bootstrapper_named( product, original )) return 0;')
    kept = swap.index('    if (!enabled)\n    {\n        log_line( "[UNREAL]')
    assert there < named < kept < swap.index('snprintf( target, size, "%s", shipping );')
    assert '[UNREAL] %s is Unreal\'s bootstrapper, which checks' in swap and 'unreal-shipping=0' in swap
    # Before the settings are read, which are the chosen program's.
    # (a step of a launch chain takes the settings of the program that asked for it, runtime_chain_owner_or)
    start = text.index('        snprintf( runtime_settings_target, sizeof(runtime_settings_target), "%s", '
                       'runtime_chain_owner_or( target ) );\n')
    call = text.index('            runtime_unreal_bootstrapper( target, sizeof(target), enabled );\n', start)
    assert text.index('launcher_kv_get( &kv, "unreal-shipping", keep, sizeof(keep) )', start) < call
    assert 'enabled = strcmp( keep, "0" ) && strcasecmp( keep, "off" );' in text[start:call]
    settings = text.index('        if (settings_target[1] != \':\' &&\n'
                          '            launcher_program_settings_path( RUNTIME_DIR, settings_target, settings_path, '
                          'sizeof(settings_path) ) &&\n            launcher_kv_load( &kv, settings_path ))', call)
    assert settings < text.index('            launcher_settings_read( &kv, &settings );', settings)
    # UE3 in Auto: after UE4/UE5, only when no run decided, said in its own line.
    auto = text.index('            if (runtime_sync_auto && !settings.sync_auto_set)\n')
    ue3 = text.index('                else if (unreal3_engine_game( target, runtime_sync_auto_unreal3, '
                     'sizeof(runtime_sync_auto_unreal3) ))\n', auto)
    assert text.index('                else if (runtime_unreal_game( target ))\n', auto) < ue3
    assert text.index('                    horizon_fast_sync_enabled = runtime_sync_auto_mark = 1;\n', ue3) - ue3 < 200
    assert text.index('        runtime_sync_auto_unreal3[0] = 0;\n') < auto
    line = text.index('    if (runtime_sync_auto_unreal3[0])\n        log_line( "[SYNC] Auto: an Unreal Engine 3 game')
    assert line > text.index('[SYNC] %s%s', auto) and 'Sync Standard in the game\'s settings keeps' in text[line:line + 400]
    # FEX's options and the memory notes go by the same settings.
    for signature in ('static size_t runtime_fex_environment( const char *target, char *buffer, size_t size )',
                      'static void runtime_cmem_memory_path_for( const char *target )'):
        assert '    if (runtime_settings_target[0]) target = runtime_settings_target;\n' in block(text, signature), signature


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
runtime_checks(runtime)
print('the runtime starts the game in the bootstrapper\'s place, with the bootstrapper\'s settings')

mutants = {
    'the folder left out': ('"%.*s%.*s%cBinaries', '"%.*s%cBinaries'),
    'any extension': ('|| strcasecmp( dot, ".exe" ) ||', '||'),
    'a cut path taken': ('    return n > 0 && (size_t)n < size;', '    return n > 0;'),
    'only the slash': ("    if (back && (!slash || back > slash))", "    if (0)"),
    'any program a bootstrapper': ('(product_name && !strncasecmp( product_name, "BootstrapPackagedGame", 21 ))', '1'),
    'UE5 not known': ('|| strstr( product_version, "++UE5+" )', ''),
    'the version not read': ('if (product_version && (strstr( product_version, "++UE4+" ) || strstr( product_version, "++UE5+" ))) return 1;',
                             'if (0) return 1;'),
    'any version an Unreal one': ('(strstr( product_version, "++UE4+" ) || strstr( product_version, "++UE5+" ))',
                                  '*product_version'),
    'the Shipping name not looked at': ("!strcasecmp( path + len - suffix, UNREAL_SHIPPING_SUFFIX );", "0;"),
    'the Shipping name without a game name': ("len > suffix && path[len - suffix - 1] != '/' && path[len - suffix - 1] != '\\\\' &&",
                                             "len >= suffix &&"),
    'UE3 root anywhere': ('    else return 0;\n    /* The root ends', '    else top = 1;\n    /* The root ends'),
    'UE3 only Win32': ('(!strncasecmp( part[1], "Win32", 5 ) || !strncasecmp( part[1], "Win64", 5 ))',
                       '!strncasecmp( part[1], "Win32", 5 )'),
    'UE3 Binaries itself not taken': ('    if (len[1] == 8 && !strncasecmp( part[1], "Binaries", 8 )) top = 1;\n    else if',
                                      '    if (0) top = 1;\n    else if'),
    'UE3 a drive taken': ("    if (n <= 0 || target[n - 1] == ':') return 0;\n", "    if (n <= 0) return 0;\n"),
    'UE3 any folder cooked': ('    return name && !strncasecmp( name, "Cooked", 6 );', '    return name && name[0] != \'.\';'),
    'UE3 a file taken for a folder': ('        if (!(folder = opendir( path ))) continue;\n',
                                      '        if (!strncasecmp( entry->d_name, "Cooked", 6 )) { snprintf( where, size, "%s", entry->d_name ); '
                                      'found = 1; break; }\n        if (!(folder = opendir( path ))) continue;\n'),
    'UE3 by layout alone': ('return unreal3_root( target, root, sizeof(root) ) && unreal3_cooked_beside( root, where, size );',
                            'return unreal3_root( target, root, sizeof(root) );'),
    'the original name not read': ('(original_filename && !strncasecmp( original_filename, "BootstrapPackagedGame", 21 ))', '0'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
runtime_mutants = {
    'no game looked for': ('|| access( shipping, F_OK )) return 0;', ') return 0;'),
    'any program replaced': ('    if (!unreal_bootstrapper_named( product, original )) return 0;\n', ''),
    'no switch': ('    if (!enabled)\n    {\n        log_line( "[UNREAL]', '    if (0)\n    {\n        log_line( "[UNREAL]'),
    'the switch not read': ('enabled = strcmp( keep, "0" ) && strcasecmp( keep, "off" );', 'enabled = 1;'),
    'the game\'s own settings': ('            launcher_program_settings_path( RUNTIME_DIR, settings_target, settings_path, sizeof(settings_path) ) &&\n'
                                 '            launcher_kv_load( &kv, settings_path ))',
                                 '            launcher_program_settings_path( RUNTIME_DIR, target, settings_path, sizeof(settings_path) ) &&\n'
                                 '            launcher_kv_load( &kv, settings_path ))'),
    'UE3 not asked': ('                else if (unreal3_engine_game( target, runtime_sync_auto_unreal3, sizeof(runtime_sync_auto_unreal3) ))\n'
                      '                    horizon_fast_sync_enabled = runtime_sync_auto_mark = 1;\n', ''),
    'UE3 not said': ('    if (runtime_sync_auto_unreal3[0])\n        log_line( "[SYNC] Auto: an Unreal Engine 3 game',
                     '    if (0)\n        log_line( "[SYNC] Auto: an Unreal Engine 3 game'),
    'FEX by the game\'s settings': ('    if (runtime_settings_target[0]) target = runtime_settings_target;\n    if (target[1] != \':\' &&\n',
                                   '    if (target[1] != \':\' &&\n'),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_checks(runtime.replace(old, new))
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')
print(f'Unreal check passed; scratch in {work}')
