#!/usr/bin/env python3
"""Auto sync, chosen between runs (launcher_settings.h, launcher_sync_auto_next;
runtime.c, runtime_sync_auto_check; horizon.c, horizon_thread_limit_counts).
A game set to nothing is Auto: it starts with Standard, a run that reaches the
thread limit leaves sync-auto=horizon in its settings and the next one takes
Horizon, a run with Horizon whose server pool was refused a worker takes the
mark away. The settings host test (tests/launcher_settings.c) runs on the tree
and on mutants of the header; the runtime's, the launcher's and ntdll's parts
are read from the source, with mutants of them too."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='sync-auto-'))


def settings_test(name, header):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'source/launcher_settings.h').write_text(header)
    shutil.copy(hw / 'source/dxvk_releases.h', tree / 'source/dxvk_releases.h')
    shutil.copy(hw / 'tests/launcher_settings.c', tree / 'tests/launcher_settings.c')
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    str(tree / 'tests/launcher_settings.c'), '-o', str(tree / 'settings')], check=True)
    return subprocess.run([str(tree / 'settings')], capture_output=True, text=True, timeout=60).returncode


def block(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}\n', begin) + 3]


def source_checks(runtime, launcher, ntdll):
    # Auto by default, with no mark and no file; the game's settings over it,
    # the sync taken from them before the [SYNC] line.
    default = runtime.index('        runtime_sync_auto = 1;\n')
    assert runtime.index('        runtime_settings_path[0] = 0;\n') < default
    assert runtime.index('        runtime_sync_auto_mark = runtime_sync_auto_written = runtime_sync_auto_unity = '
                         'runtime_sync_auto_unreal = 0;\n') > default
    read = runtime.index('launcher_settings_read( &kv, &settings );', default)
    sync = runtime.index('            horizon_fast_sync_enabled = launcher_sync_horizon( &settings );\n', read)
    assert runtime.index('            runtime_sync_auto = settings.sync == LAUNCHER_SYNC_AUTO;\n', read) < \
        runtime.index('[SYNC] %s%s', sync)
    assert runtime.index('            runtime_sync_auto_mark = settings.sync_auto_horizon;\n', read) < \
        runtime.index('[SYNC] %s%s', sync)
    assert 'memcpy( runtime_settings_path, settings_path, sizeof(runtime_settings_path) );' in runtime[read:sync + 1800]
    # A Unity player that no run decided for starts with Horizon, said in the log.
    unity = runtime.index('            if (runtime_sync_auto && !settings.sync_auto_set)\n', read)
    assert sync < unity < runtime.index('game_profile_unity_player( target, unity_data, sizeof(unity_data) )', unity) < \
        runtime.index('horizon_fast_sync_enabled = runtime_sync_auto_mark = runtime_sync_auto_unity = 1;', unity) < \
        runtime.index('[SYNC] %s%s', read)
    assert 'if (runtime_sync_auto_unity)\n        log_line( "[SYNC] Auto: a Unity player' in runtime
    # An Unreal game too (games/unreal.h, tests/check_unreal.py), after the
    # bootstrapper is replaced by the game, said in a line of its own.
    unreal = runtime.index('                else if (runtime_unreal_game( target ))\n', unity)
    assert runtime.index('runtime_unreal_bootstrapper( target, sizeof(target), enabled );') < unity
    assert unreal < runtime.index('horizon_fast_sync_enabled = runtime_sync_auto_mark = runtime_sync_auto_unreal = 1;', unreal) < \
        runtime.index('            }\n', unreal) < runtime.index('[SYNC] %s%s', read)
    assert 'if (runtime_sync_auto_unreal)\n        log_line( "[SYNC] Auto: an Unreal game' in runtime
    probe = block(runtime, 'static int runtime_unreal_game( const char *target )')
    assert 'const char *keys[] = { "ProductVersion", NULL };' in probe
    assert probe.rstrip().endswith('return unreal_engine_game( target, version );\n}')
    # The check: only for Auto, once, only when the mark changes, kept in the
    # file, said in the log.
    check = block(runtime, 'static void runtime_sync_auto_check( void )')
    assert 'if (!runtime_sync_auto || runtime_sync_auto_written || !runtime_settings_path[0]) return;' in check
    assert 'next = launcher_sync_auto_next( horizon_fast_sync_enabled, limit_reached, pool_refused );' in check
    assert 'if (next == runtime_sync_auto_mark) return;' in check
    assert check.index('runtime_sync_auto_written = 1;') < check.index('launcher_kv_load(')
    assert ('!launcher_kv_load( &kv, runtime_settings_path ) || !launcher_sync_auto_store( &kv, next ) ||' in check and
            '!launcher_kv_save( &kv, runtime_settings_path )' in check)
    assert check.count('[SYNC] Auto: ') == 3 and 'the next run uses Horizon' in check and \
        'the next run uses Standard' in check
    # Looked at while the program runs and once more after the flusher ends.
    flusher = block(runtime, 'static void *log_flusher( void *arg )')
    assert '            runtime_sync_auto_check();\n' in flusher
    stop = block(runtime, 'static void stop_log_flusher( void )')
    assert stop.index('pthread_join( log_flusher_thread, NULL );') < stop.index('runtime_sync_auto_check();')
    # What it goes by: refusals, others refused and waits; the pool's refusals.
    counts = block(ntdll, 'void horizon_thread_limit_counts(')
    for counter in ('horizon_threads_refused', 'horizon_threads_others_refused', 'horizon_threads_waits,',
                    'horizon_server_pool.refused'):
        assert counter in counts, counter
    # The launcher: three choices in the enum's order, Auto when reset, the
    # mark shown with Auto and never written by the launcher.
    assert ('        row->choices = 3;\n        snprintf( row->value, sizeof(row->value), "%s",\n'
            '                  p->settings.sync == LAUNCHER_SYNC_HORIZON') in launcher
    assert '"Auto (Horizon)" : "Auto (Standard)"' in launcher
    assert 'if (action == UI_ACTION_RESET) p->settings.sync = LAUNCHER_SYNC_AUTO;' in launcher
    for label in ('AUTO].label, sizeof(items[0].label), "Auto"', 'STANDARD].label, sizeof(items[0].label), "Standard"',
                  'HORIZON].label, sizeof(items[0].label), "Horizon"'):
        assert label in launcher, label
    assert 'ui_settings_dropdown( ui, &list, items, 3, p->settings.sync );' in launcher
    assert 'sync-auto' not in launcher and 'sync_auto_horizon =' not in launcher


header = (hw / 'source/launcher_settings.h').read_text()
runtime = (hw / 'source/runtime.c').read_text()
launcher = (hw / 'source/launcher.c').read_text()
ntdll = (root / 'dlls/ntdll/unix/horizon.c').read_text()

assert settings_test('original', header) == 0, 'the settings host test fails'
source_checks(runtime, launcher, ntdll)
print('Auto sync: the default, a mark kept between runs by the runtime, shown by the launcher')

header_mutants = {
    'Standard by default': ('    settings->sync = LAUNCHER_SYNC_AUTO;\n    if (launcher_kv_get( kv, "sync"',
                            '    settings->sync = LAUNCHER_SYNC_STANDARD;\n    if (launcher_kv_get( kv, "sync"'),
    'standard never read': ('else if (!strcasecmp( value, "standard" )) settings->sync = LAUNCHER_SYNC_STANDARD;',
                            ''),
    'standard written as nothing': ('settings->sync == LAUNCHER_SYNC_STANDARD ? "standard" : NULL',
                                    'settings->sync == LAUNCHER_SYNC_STANDARD ? NULL : NULL'),
    'the mark never read': ('settings->sync_auto_horizon = settings->sync_auto_set && !strcasecmp( value, "horizon" );',
                            'settings->sync_auto_horizon = 0;'),
    'the mark taken as set when absent': ('settings->sync_auto_set = launcher_kv_get( kv, "sync-auto", value, sizeof(value) ) != NULL;',
                                          'settings->sync_auto_set = 1; launcher_kv_get( kv, "sync-auto", value, sizeof(value) );'),
    'the mark taken by Standard': ('(settings->sync == LAUNCHER_SYNC_AUTO && settings->sync_auto_horizon)',
                                   'settings->sync_auto_horizon'),
    'the mark written by the launcher': ('           launcher_kv_set( kv, "cpu", !settings->cpu_chosen ? NULL : settings->fex ? "fex" : "box64" ) &&',
                                         '           launcher_kv_set( kv, "sync-auto", NULL ) &&\n'
                                         '           launcher_kv_set( kv, "cpu", !settings->cpu_chosen ? NULL : settings->fex ? "fex" : "box64" ) &&'),
    'sync out of range written': ('        settings->sync < LAUNCHER_SYNC_AUTO || settings->sync > LAUNCHER_SYNC_HORIZON ||\n',
                                  ''),
    'Horizon kept after a pool refusal': ('    if (horizon) return !pool_refused;', '    if (horizon) return pool_refused || 1;'),
    'Standard kept at the limit': ('    return limit_reached != 0;', '    return limit_reached && 0;'),
    'Standard left without a reason': ('    return limit_reached != 0;', '    return limit_reached || 1;'),
    'the mark not stored': ('launcher_kv_set( kv, "sync-auto", horizon ? "horizon" : "standard" )',
                            'launcher_kv_set( kv, "sync-auto", horizon ? NULL : NULL )'),
    'Standard not written': ('launcher_kv_set( kv, "sync-auto", horizon ? "horizon" : "standard" )',
                             'launcher_kv_set( kv, "sync-auto", horizon ? "horizon" : NULL )'),
}
for name, (old, new) in header_mutants.items():
    assert header.count(old) == 1, name
    assert settings_test(name.replace(' ', '-'), header.replace(old, new)) != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

runtime_mutants = {
    'Auto off by default': ('        runtime_sync_auto = 1;\n', '        runtime_sync_auto = 0;\n'),
    'chosen sync taken as Auto': ('            runtime_sync_auto = settings.sync == LAUNCHER_SYNC_AUTO;\n', ''),
    'the mark not taken': ('            runtime_sync_auto_mark = settings.sync_auto_horizon;\n', ''),
    'written every time': ('    if (next == runtime_sync_auto_mark) return;\n', ''),
    'written more than once': ('    runtime_sync_auto_written = 1;\n', ''),
    'never looked at while running': ('            runtime_sync_auto_check();\n', ''),
    'not looked at the end': ('    log_flusher_running = 0;\n    runtime_sync_auto_check();\n',
                              '    log_flusher_running = 0;\n'),
    'the explicit Horizon ignored': ('horizon_fast_sync_enabled = launcher_sync_horizon( &settings );',
                                     'horizon_fast_sync_enabled = settings.sync_auto_horizon;'),
    'a Unity player not started on Horizon': ('horizon_fast_sync_enabled = runtime_sync_auto_mark = runtime_sync_auto_unity = 1;',
                                              'runtime_sync_auto_unity = 1;'),
    'every Unity run on Horizon': ('if (runtime_sync_auto && !settings.sync_auto_set)\n',
                                   'if (runtime_sync_auto)\n'),
    'an Unreal game not started on Horizon': ('horizon_fast_sync_enabled = runtime_sync_auto_mark = runtime_sync_auto_unreal = 1;',
                                              'runtime_sync_auto_unreal = 1;'),
    'an Unreal game\'s mark kept from the last run': ('runtime_sync_auto_unity = runtime_sync_auto_unreal = 0;\n',
                                                     'runtime_sync_auto_unity = 0;\n'),
    'the Unreal start not said': ('if (runtime_sync_auto_unreal)\n        log_line( "[SYNC] Auto: an Unreal game',
                                  'if (0)\n        log_line( "[SYNC] Auto: an Unreal game'),
    'the Unreal version not read': ('const char *keys[] = { "ProductVersion", NULL };',
                                    'const char *keys[] = { "ProductName", NULL };'),
    'the Unity start not said': ('if (runtime_sync_auto_unity)\n        log_line( "[SYNC] Auto: a Unity player',
                                 'if (0)\n        log_line( "[SYNC] Auto: a Unity player'),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        source_checks(runtime.replace(old, new), launcher, ntdll)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')

other_mutants = {
    'waits not counted': (ntdll, '                     __atomic_load_n( &horizon_threads_waits, __ATOMIC_RELAXED );',
                          '                     0;'),
    'pool refusals not counted': (ntdll, '    *pool_refused = __atomic_load_n( &horizon_server_pool.refused, __ATOMIC_RELAXED );',
                                  '    *pool_refused = 0;'),
    'two choices': (launcher, '        row->choices = 3;\n        snprintf( row->value, sizeof(row->value), "%s",\n'
                              '                  p->settings.sync == LAUNCHER_SYNC_HORIZON',
                    '        row->choices = 2;\n        snprintf( row->value, sizeof(row->value), "%s",\n'
                    '                  p->settings.sync == LAUNCHER_SYNC_HORIZON'),
    'reset to Standard': (launcher, 'if (action == UI_ACTION_RESET) p->settings.sync = LAUNCHER_SYNC_AUTO;',
                          'if (action == UI_ACTION_RESET) p->settings.sync = LAUNCHER_SYNC_STANDARD;'),
    'the mark not shown': (launcher, '"Auto (Horizon)" : "Auto (Standard)"', '"Auto" : "Auto"'),
}
for name, (text, old, new) in other_mutants.items():
    assert text.count(old) == 1, name
    args = [runtime, launcher, ntdll]
    args[[runtime, launcher, ntdll].index(text)] = text.replace(old, new)
    try:
        source_checks(*args)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: {name}')
        continue
    raise AssertionError(f'mutant survived: {name}')
print(f'Auto sync check passed; scratch in {work}')
