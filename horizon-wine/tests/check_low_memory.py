#!/usr/bin/env python3
"""Low memory: our DXVK's 32 MB chunks for every game, and a game that ran
out of memory starting its next run on our DXVK with smaller textures
(source/low_memory.h; runtime.c, runtime_low_memory_dxvk,
runtime_dxvk_chunk_default, runtime_low_memory_check; launcher.c,
dxvk_taken_over).

One remedy for every game short of
memory, not a profile for each. A run that runs out leaves a mark beside the
game's settings file, written once from the log flusher, its end or the crash
watch -- never from the fault handler, never through the heap; the next run
on DXVK takes DXVK 3.1.1-autorun with the profile's lines and a [LOWMEM]
line; low-memory=0, no-low-memory.txt and game-fix=0 turn it off. Every
game on our DXVK gets dxvk.maxChunkSize = 32 unless a line chose a size.

The mark only when the graphics are a notable part of what ran out --
Vulkan at 768 MB or more, or 128 MB more than its lowest of the last minute
(low_memory_graphics; Queen's Domain ran out with Vulkan at 529 MB and
steady, its mark gave 15 MB), low-memory=always marks any run. With Direct3D
DXVK + VKD3D neither a profile's DXVK nor the mark's goes over the DXVK
paired with VKD3D (the game draws through Direct3D 12). A run on DXVK that
did not write dxvk.conf with the program's settings writes it from the
game's own, or removes it, so DXVK never reads an earlier game's.

The shader prebuild foresees the release the game starts with by the
same choice (low_memory_dxvk_over in runtime_prebuild_predict_tag, with the
Direct3D of the DXVK block, game-fix, low-memory, no-low-memory.txt, the
mark, and the stand-in for a build gone): FlipWitch's mark put
3.1.1-autorun over its 3.2.1 and the prebuild took the file of 3.2.1


Runs tests/low_memory.c on the header as it is and on mutants of it, and
reads the runtime's and the launcher's part from the source, with mutants of
it too.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
header = (hw / 'source/low_memory.h').read_text()
test = (hw / 'tests/low_memory.c').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
launcher = (hw / 'source/launcher.c').read_text()
profiles = (hw / 'source/games/profiles.h').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='low-memory-'))


def run(name, text):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/low_memory.h').write_text(text)
    (tree / 'tests/low_memory.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-g',
                            str(tree / 'tests/low_memory.c'), '-o', str(tree / 'low_memory')],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0',
               UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(tree / 'low_memory')], env=env, capture_output=True, text=True, timeout=60)


def block(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}\n', begin) + 3]


def runtime_checks(text, launcher_text):
    assert '#include "low_memory.h"' in text
    # On by default, reset for each game before its settings; the file in its
    # folder read before them, and the setting only turns it off.
    assert 'static int runtime_low_memory = 1;' in text
    reset = text.index('        runtime_profile_dxvk_taken = 0;\n        runtime_low_memory = 1;\n'
                       '        runtime_low_memory_from = "default";\n        runtime_low_memory_dxvk_on = 0;\n')
    bootstrap = text.index('            runtime_unreal_bootstrapper( target, sizeof(target), enabled );\n', reset)
    prepare = text.index('        runtime_low_memory_prepare( target, settings_target );\n', bootstrap)
    load = text.index('            launcher_kv_load( &kv, settings_path ))\n', prepare)
    read = text.index('if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, low, sizeof(low) ) && !low_memory_setting( low ))',
                      load)
    assert '                    runtime_low_memory = 0;\n' in text[read:read + 200]
    game_fix = text.index('runtime_game_fix = strcmp( fix, "0" ) && strcasecmp( fix, "off" );', load)
    # A 32-bit game keeps its DXVK, said in the log, before the mark is taken;
    # the launcher shows it so too.
    take = block(text, 'static int runtime_low_memory_dxvk(')
    assert take.index('        !low_memory_machine_taken( machine ))\n') < take.index('    switch (low_memory_step(')
    assert 'a 32-bit game; DXVK " LOW_MEMORY_DXVK_VERSION " is not' in take
    assert '    if (!low || !low_memory_machine_taken( p->machine ) ||\n' in launcher_text
    prep = block(text, 'static void runtime_low_memory_prepare(')
    assert '"%.*s" LOW_MEMORY_OFF_FILE' in prep
    assert prep.index('            runtime_low_memory = 0;\n') < prep.index('    runtime_low_memory_mark[0] = 0;\n')
    assert 'launcher_program_settings_path( RUNTIME_DIR, settings_target, settings, sizeof(settings) )' in prep
    assert 'low_memory_mark_path( settings, runtime_low_memory_mark, sizeof(runtime_low_memory_mark) );' in prep
    # The DXVK block: the launcher's lines, a profile's, the mark's, the
    # version resolved, the chunk line, the options, the game's dxvk.conf,
    # the file DXVK reads.
    launcher_lines = text.index('                if (!launcher_dxvk_config( &settings, graphics.text, sizeof(graphics.text) ))\n',
                                read)
    profile = text.index('                    if (!runtime_profile_dxvk( game_profile_find( target ), machine,\n',
                         launcher_lines)
    low = text.index('                    if (!runtime_low_memory_dxvk( machine, graphics.text, sizeof(graphics.text) ))\n',
                     profile)
    resolve = text.index('                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, '
                         'runtime_dxvk_version, &selected );\n', low)
    chunk = text.index('                        !runtime_dxvk_chunk_default( selected.version, graphics.text, '
                       'sizeof(graphics.text) ))\n', resolve)
    options = text.index('dxvk_options_apply( &kv, runtime_dxvk_source, selected.version,', chunk)
    game = text.index('                        strcpy( slash + 1, "dxvk.conf" );\n', options)
    saved = text.index('launcher_kv_save( &graphics, WINE_USER_DIR "/AppData/Local/Autorun/dxvk.conf" )', game)
    assert game_fix < launcher_lines < profile < low < resolve < chunk < options < game < saved
    # A profile that took its DXVK says so.
    assert 'runtime_profile_dxvk_taken = 1;' in block(text, 'static int runtime_profile_dxvk(')
    # The prebuild foresees the same DXVK: the switches as the start reads
    # them, the Direct3D of the DXVK block, then the stand-in, then the version.
    predict = block(text, 'static void runtime_prebuild_predict_tag(')
    assert 'const struct game_profile *profile = game_profile_find( target );' in predict
    assert 'game_fix = strcmp( value, "0" ) && strcasecmp( value, "off" );' in predict
    assert 'if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, value, sizeof(value) ) && !low_memory_setting( value )) low = 0;' \
        in predict
    assert '"%.*s" LOW_MEMORY_OFF_FILE' in predict and '!access( off, F_OK )) low = 0;' in predict
    assert 'low_marked = low_memory_mark_path( settings_path, mark_path, sizeof(mark_path) ) &&\n' \
           '                     low_memory_mark_read( mark_path, reason, sizeof(reason) );' in predict
    block_d3d = predict.index('    d3d_block = d3d;')
    assert block_d3d < predict.index('    if (api) d3d = api == 11 ?') < predict.index('d3d = d3d_block = LAUNCHER_D3D_DXVK_VKD3D;')
    over_at = predict.index('    switch (low_memory_dxvk_over( d3d_block != LAUNCHER_D3D_DXVK, game_fix,\n')
    assert 'dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine,\n' \
           '                                                          profile->dxvk_version )' in predict
    assert 'low_marked && dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine,\n' \
           '                                                                        LOW_MEMORY_DXVK_VERSION )' in predict
    profile_case = predict.index('    case LOW_MEMORY_OVER_PROFILE:\n        source = DXVK_SOURCE_OFFICIAL;\n'
                                 '        snprintf( dxvk_version, sizeof(dxvk_version), "%s", profile->dxvk_version );\n', over_at)
    mark_case = predict.index('    case LOW_MEMORY_OVER_MARK:\n        source = DXVK_SOURCE_OFFICIAL;\n'
                              '        snprintf( dxvk_version, sizeof(dxvk_version), "%s", LOW_MEMORY_DXVK_VERSION );\n',
                              over_at)
    stand_in = predict.index('    dxvk_own_build_stand_in( &source, RUNTIME_DIR, machine, dxvk_version );\n', over_at)
    assert profile_case < stand_in and mark_case < stand_in < \
        predict.index('    dxvk_resolve_version( source, RUNTIME_DIR, machine, dxvk_version, &dxvk );\n', stand_in)
    # The mark's DXVK: the step with every switch, our DXVK only when on the
    # card, over the game's choice with a [LOWMEM] line, the lines added.
    low_fn = block(text, 'static int runtime_low_memory_dxvk(')
    assert 'low_memory_mark_read( runtime_low_memory_mark, reason, sizeof(reason) )' in low_fn
    assert 'dxvk_release_installed( DXVK_SOURCE_OFFICIAL, RUNTIME_DIR, machine,\n' \
           '                                                      LOW_MEMORY_DXVK_VERSION )' in low_fn
    step = low_fn.index('    switch (low_memory_step( marked, runtime_low_memory, runtime_game_fix, '
                        'runtime_profile_dxvk_taken, installed ))\n')
    for case in ('    case LOW_MEMORY_NONE:\n', '    case LOW_MEMORY_OFF:\n', '    case LOW_MEMORY_GAME_FIX:\n',
                 '    case LOW_MEMORY_PROFILE:\n', '    case LOW_MEMORY_NOT_ON_CARD:\n'):
        at = low_fn.index(case, step)
        assert low_fn.index('        return 1;\n', at) < low_fn.index('    }\n', step), case
        if case != '    case LOW_MEMORY_NONE:\n':
            assert low_fn.index('log_line( "[LOWMEM]', at) < low_fn.index('        return 1;\n', at), case
    over = low_fn.index('LOW_MEMORY_DXVK_VERSION " over the "', step)
    taken = low_fn.index('    runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;\n'
                         '    snprintf( runtime_dxvk_version, sizeof(runtime_dxvk_version), "%s", LOW_MEMORY_DXVK_VERSION );\n',
                         over)
    lines = low_fn.index('    if (!launcher_dxvk_config_add( conf, size, LOW_MEMORY_DXVK_CONF, '
                         'sizeof(LOW_MEMORY_DXVK_CONF) - 1 )) return 0;\n', taken)
    assert low_fn.index('log_line( "[LOWMEM] dxvk.conf gets %s", lines );', lines)
    # The chunk line: for our build only, unless a line chose a size.
    chunk_fn = block(text, 'static int runtime_dxvk_chunk_default(')
    wanted = chunk_fn.index('    if (!low_memory_chunk_wanted( runtime_dxvk_source == DXVK_SOURCE_OFFICIAL, version, conf )) '
                            'return 1;\n')
    added = chunk_fn.index('launcher_dxvk_config_add( conf, size, LOW_MEMORY_CHUNK_LINE, sizeof(LOW_MEMORY_CHUNK_LINE) - 1 )',
                           wanted)
    assert chunk_fn.index('log_line( "[DXVK] %s: dxvk.maxChunkSize = 32 for every game on our build', added)
    # The mark written: the fault handler only sets a flag; the flusher
    # every tick, its end and the crash watch before the note write it,
    # straight to the card, once.
    crash = block(text, 'const void *teb )\n{\n    static int crashed;')
    assert 'if (low == STALL_CRASH_MEMORY_OUT) __atomic_store_n( &runtime_low_memory_crash, 1, __ATOMIC_RELEASE );' \
        in crash
    assert 'runtime_low_memory_check()' not in crash
    flusher = block(text, 'static void *log_flusher( void *arg )')
    assert flusher.index('            runtime_report_memory( NULL, NULL );\n') < \
        flusher.index('        runtime_low_memory_check();\n') < flusher.index('        if (++ticks % 25 == 0)\n')
    stop = block(text, 'static void stop_log_flusher( void )')
    assert stop.index('    pthread_join( log_flusher_thread, NULL );\n') < stop.index('    runtime_low_memory_check();\n')
    watch = block(text, 'static void runtime_crash_watch( unsigned int step )')
    assert watch.index('    case STALL_CRASH_ASK_QUIT:\n        runtime_low_memory_check();\n') < \
        watch.index('crash_note_write( LAUNCH_NOTE, runtime_crash_note )')
    check = block(text, 'static void runtime_low_memory_check( void )\n{')
    off = check.index('    if (!runtime_low_memory || !runtime_low_memory_mark[0] ||\n'
                      '        __atomic_load_n( &runtime_low_memory_written, __ATOMIC_ACQUIRE )) return;\n')
    ran = check.index('    if (!low_memory_ran_out( lines, heap, given, crash )) return;\n', off)
    once = check.index('    if (!__atomic_compare_exchange_n( &runtime_low_memory_written, &expected, 1, 0,', ran)
    write = check.index('    if (card_write_direct( runtime_low_memory_mark, text, translated, line, sizeof(line) ))\n',
                        once)
    assert check.index('log_line( "[LOWMEM] %s: %s; the next run on DXVK', write)
    assert 'fopen' not in check and 'first_run_mark_write' not in check
    assert '        __atomic_store_n( &runtime_low_memory_written, 0, __ATOMIC_RELEASE );\n' in check
    assert 'runtime_memory_refusals' in check and 'wine_nx_native_heap_refusals( &last )' in check
    assert 'wine_nx_native_ballast_given()' in check
    # The graphics asked before the mark is written: no mark, said once, and
    # looked at again; low-memory=always reads before.
    graphics = check.index('    graphics = low_memory_graphics( vulkan, lowest, runtime_low_memory_always );\n', ran)
    assert check.index('    lowest = low_memory_vulkan_lowest( samples, count, vulkan );\n', ran) < graphics < once
    small = check.index('    if (graphics == LOW_MEMORY_GRAPHICS_SMALL)\n', graphics)
    said = check.index('if (!__atomic_exchange_n( &runtime_low_memory_small_said, 1, __ATOMIC_ACQ_REL ))', small)
    assert small < said < check.index('log_line( "[LOWMEM] memory ran out (', said) < \
        check.index('        return;\n    }\n', said) < once
    assert 'vulkan, vulkan - lowest, graphics_why[graphics] );' in check
    vk = block(text, 'static unsigned int runtime_vulkan_mb( void )')
    assert 'wine_nx_vulkan_total_bytes( NULL ) >> 20' in vk
    sample = block(text, 'static void runtime_low_memory_sample( void )\n{')
    assert 'runtime_low_memory_vulkan[at % LOW_MEMORY_VULKAN_SAMPLES], runtime_vulkan_mb()' in sample
    tick = flusher.index('            if (ticks % 50 == 0)\n            {\n')
    assert flusher.index('                runtime_low_memory_sample();\n', tick) - tick < 400
    assert ('        runtime_low_memory_always = 0;\n        runtime_low_memory_small_said = 0;\n'
            '        runtime_low_memory_vulkan_count = 0;\n') in text[reset:reset + 400]
    always = text.index('                else if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, low, sizeof(low) ) && '
                        'low_memory_setting_always( low ))\n                    runtime_low_memory_always = 1;\n', read)
    assert always < launcher_lines
    # With VKD3D neither a profile's DXVK nor the mark's, said in the log.
    profile_fn = block(text, 'static int runtime_profile_dxvk(')
    vkd3d = profile_fn.index('    if (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)\n    {\n        log_line( "[PROFILE] %s: Direct3D DXVK + VKD3D')
    assert vkd3d < profile_fn.index('        return 1;\n', vkd3d) < profile_fn.index('    if (!runtime_game_fix)\n') < \
        profile_fn.index('    runtime_profile_dxvk_taken = 1;\n')
    low_vkd3d = low_fn.index('    if (marked && runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)\n    {\n        log_line( "[LOWMEM]')
    assert low_vkd3d < low_fn.index('        return 1;\n', low_vkd3d) < step
    assert text.index('            runtime_d3d = settings.d3d;\n', read) < launcher_lines
    # dxvk.conf: written with the settings, said so; else written from the
    # game's own on a run on DXVK, after Direct3D is final, before the payload.
    assert text.index('                runtime_dxvk_conf_written = 1;\n', saved) - saved < 300
    assert '        runtime_dxvk_conf_written = 0;\n' in text[reset - 200:reset + 400]
    create = block(text, 'static RTL_USER_PROCESS_PARAMETERS *runtime_create_process_params(')
    final = create.index('    if (api) runtime_d3d = api == 11 ? LAUNCHER_D3D_DXVK : LAUNCHER_D3D_DXVK_VKD3D;\n')
    on_dxvk = create.index('    if (runtime_d3d != LAUNCHER_D3D_WINE)\n    {\n', final)
    fallback = create.index('        if (!runtime_dxvk_conf_written)\n            runtime_dxvk_conf_fallback( target,', on_dxvk)
    assert fallback < create.index('runtime_dxvk_stand_in( main_image_info.Machine );', on_dxvk)
    fb = block(text, 'static void runtime_dxvk_conf_fallback( const char *target, const char *why )')
    assert fb.index('strcpy( slash + 1, "dxvk.conf" );') < fb.index('launcher_dxvk_config_add( graphics.text,') < \
        fb.index('    graphics.size = strlen( graphics.text );\n') < \
        fb.index('launcher_kv_save( &graphics, WINE_USER_DIR "/AppData/Local/Autorun/dxvk.conf" )') < \
        fb.index('    runtime_dxvk_conf_written = 1;\n') < fb.index('log_line( "[DXVK] %s: dxvk.conf written with %s')
    assert '    graphics.text[0] = 0;\n' in fb
    # The launcher shows the DXVK the game gets.
    over_fn = block(launcher_text, 'static int dxvk_taken_over(')
    assert 'if (p->settings.d3d == LAUNCHER_D3D_WINE || p->settings.d3d == LAUNCHER_D3D_DXVK_VKD3D ||' in over_fn
    assert over_fn.index('if (launcher_kv_get( &kv, "game-fix", value, sizeof(value) ))') < \
        over_fn.index('    if (!game_fix) return DXVK_OVER_NONE;\n')
    assert 'if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, value, sizeof(value) )) low = low_memory_setting( value );' \
        in over_fn
    assert '"%s" LOW_MEMORY_OFF_FILE' in over_fn
    assert 'if (n > 0 && (size_t)n < sizeof(path) - length && file_exists( path )) low = 0;' in over_fn
    assert '    if (!low || !low_memory_machine_taken( p->machine ) ||\n' \
           '        !low_memory_mark_path( settings, mark, sizeof(mark) ) || !file_exists( mark ) ||\n' \
           '        !dxvk_release_installed( DXVK_SOURCE_OFFICIAL, runtime_dir, p->machine, LOW_MEMORY_DXVK_VERSION ))\n' \
        in over_fn
    row = launcher_text.index('                int over = dxvk_taken_over( l, p, &over_version );\n')
    version_row = launcher_text.index('ADD_ROW( ROW_DXVK_VERSION, SECTION_GRAPHICS, "DXVK version",', row)
    shown = launcher_text.index('over == DXVK_OVER_LOW_MEMORY ? "low memory" : "game profile", chosen );', version_row)
    assert shown - row < 3000


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
runtime_checks(runtime, launcher)
# The mark's DXVK and lines are those of the profiles of Replaced and Resident Evil 2.
profile_line = '"3.1.1-autorun", "d3d11.downscaleTextures = 512\\nd3d11.downscaleLevels = 2\\ndxvk.maxChunkSize = 32\\n" },'
assert profiles.count(profile_line) == 2
assert '#define LOW_MEMORY_DXVK_VERSION    "3.1.1-autorun"\n' in header
assert '#define LOW_MEMORY_DXVK_CONF       "d3d11.downscaleTextures = 512\\nd3d11.downscaleLevels = 2\\n' \
       'dxvk.maxChunkSize = 32\\n"\n' in header

mutants = {
    'any refusal is running out': ('    if (refusal_lines && (heap_refusals || reserve_given)) return 1;\n',
                                   '    (void)reserve_given;\n    if (refusal_lines) return 1;\n'),
    'the reserve alone is running out': ('    if (refusal_lines && (heap_refusals || reserve_given)) return 1;\n',
                                         '    if (refusal_lines || reserve_given) return 1;\n'),
    'the reserve not counted': ('    if (refusal_lines && (heap_refusals || reserve_given)) return 1;\n',
                                '    (void)reserve_given;\n    if (refusal_lines && heap_refusals) return 1;\n'),
    'any crash for memory': ('    return crash_out && heap_refusals;\n', '    return crash_out;\n'),
    'a crash not counted': ('    return crash_out && heap_refusals;\n', '    (void)crash_out;\n    return 0;\n'),
    'switch after the profile': ('    if (!enabled) return LOW_MEMORY_OFF;\n    if (!game_fix) return LOW_MEMORY_GAME_FIX;\n'
                                 '    if (profile_taken) return LOW_MEMORY_PROFILE;\n',
                                 '    if (profile_taken) return LOW_MEMORY_PROFILE;\n'
                                 '    if (!enabled) return LOW_MEMORY_OFF;\n    if (!game_fix) return LOW_MEMORY_GAME_FIX;\n'),
    'game-fix ignored': ('    if (!game_fix) return LOW_MEMORY_GAME_FIX;\n', '    (void)game_fix;\n'),
    'taken without the card': ('    if (!installed) return LOW_MEMORY_NOT_ON_CARD;\n', '    (void)installed;\n'),
    'off by default': ('    return !value || (strcmp( value, "0" ) && strcasecmp( value, "off" ));',
                       '    return value && strcmp( value, "0" ) && strcasecmp( value, "off" );'),
    'off only as 0': ('(strcmp( value, "0" ) && strcasecmp( value, "off" ))', '(strcmp( value, "0" ))'),
    'mark named as the first run\'s': ('#define LOW_MEMORY_MARK_SUFFIX     ".wine-nx-lowmem.txt"',
                                       '#define LOW_MEMORY_MARK_SUFFIX     ".wine-nx-firstrun.txt"'),
    'mark beside any file': ('    if (length <= suffix || strcmp( settings_path + length - suffix, LOW_MEMORY_SETTINGS_SUFFIX )) return 0;\n',
                             '    if (length <= suffix) return 0;\n'),
    'line end kept': ('        n = strcspn( out, "\\r\\n" );', '        n = strcspn( out, "\\n" );'),
    'Sarek\'s rebuild taken': ('    return official && length > suffix', '    (void)official;\n    return length > suffix'),
    'a release taken for ours': ('!strcmp( version + length - suffix, LOW_MEMORY_OWN_SUFFIX )', '1'),
    'option told by its start': ('            if (*p == \'=\') return 1;\n', '            return 1;\n'),
    'first line only': ('        line = strchr( line, \'\\n\' );\n        if (line) line++;\n', '        line = NULL;\n'),
    'chunks over a chosen size': (' && !low_memory_conf_sets( conf, LOW_MEMORY_CHUNK_OPTION );', ' && conf != NULL;'),
    'chunks of 64 MB': ('#define LOW_MEMORY_CHUNK_LINE      "dxvk.maxChunkSize = 32\\n"',
                        '#define LOW_MEMORY_CHUNK_LINE      "dxvk.maxChunkSize = 64\\n"'),
    'a 32-bit game taken': ('    return machine == LOW_MEMORY_MACHINE;\n', '    (void)machine;\n    return 1;\n'),
    'the graphics not asked': ('    if (always) return LOW_MEMORY_GRAPHICS_ALWAYS;\n', '    if (always || 1) return LOW_MEMORY_GRAPHICS_ALWAYS;\n'),
    'always not heard': ('    if (always) return LOW_MEMORY_GRAPHICS_ALWAYS;\n', '    (void)always;\n'),
    'Vulkan large at 1 GB': ('#define LOW_MEMORY_VULKAN_MB         768', '#define LOW_MEMORY_VULKAN_MB         1024'),
    'Vulkan large at 512 MB': ('#define LOW_MEMORY_VULKAN_MB         768', '#define LOW_MEMORY_VULKAN_MB         512'),
    'growth not counted': ('    if (vulkan_mb > lowest_mb && vulkan_mb - lowest_mb >= LOW_MEMORY_VULKAN_GROWTH_MB)\n',
                           '    if (lowest_mb && 0)\n'),
    'growth counted when it fell': ('    if (vulkan_mb > lowest_mb && vulkan_mb - lowest_mb >= LOW_MEMORY_VULKAN_GROWTH_MB)\n',
                                    '    if (vulkan_mb - lowest_mb >= LOW_MEMORY_VULKAN_GROWTH_MB)\n'),
    'growth of 8 MB is enough': ('#define LOW_MEMORY_VULKAN_GROWTH_MB  128', '#define LOW_MEMORY_VULKAN_GROWTH_MB  8'),
    'the samples not read': ('    for (i = 0; i < count; i++) if (samples[i] < lowest) lowest = samples[i];\n', '    (void)samples; (void)i;\n'),
    'more samples than kept': ('    if (count > LOW_MEMORY_VULKAN_SAMPLES) count = LOW_MEMORY_VULKAN_SAMPLES;\n    for (i = 0;',
                               '    for (i = 0;'),
    'always as on': ('    return value && !strcasecmp( value, LOW_MEMORY_ALWAYS );', '    return value && strcmp( value, "0" );'),
    'over with VKD3D': ('    if (vkd3d || !game_fix) return LOW_MEMORY_OVER_NONE;\n',
                        '    (void)vkd3d;\n    if (!game_fix) return LOW_MEMORY_OVER_NONE;\n'),
    'over with game-fix=0': ('    if (vkd3d || !game_fix) return LOW_MEMORY_OVER_NONE;\n',
                             '    if (vkd3d) return LOW_MEMORY_OVER_NONE;\n'),
    'the mark over the profile': ('    if (profile_on_card) return LOW_MEMORY_OVER_PROFILE;\n    if (!low_memory_machine_taken',
                                  '    if (profile_on_card && !marked) return LOW_MEMORY_OVER_PROFILE;\n'
                                  '    if (profile_on_card) return LOW_MEMORY_OVER_MARK;\n    if (!low_memory_machine_taken'),
    'over a 32-bit game': ('    if (!low_memory_machine_taken( machine )) return LOW_MEMORY_OVER_NONE;\n',
                           '    (void)machine;\n'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-').replace("'", ''), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

source_mutants = {
    'the runtime takes a 32-bit game': ('runtime', '        !low_memory_machine_taken( machine ))\n', '        0)\n'),
    'the launcher shows a 32-bit game taken': ('launcher', '    if (!low || !low_memory_machine_taken( p->machine ) ||\n',
                                               '    if (!low ||\n'),
    'the mark written from the fault handler': ('runtime',
        '    if (low == STALL_CRASH_MEMORY_OUT) __atomic_store_n( &runtime_low_memory_crash, 1, __ATOMIC_RELEASE );\n',
        '    if (low == STALL_CRASH_MEMORY_OUT) runtime_low_memory_check();\n'),
    'the flusher does not look': ('runtime', '        runtime_low_memory_check();\n        if (++ticks % 25 == 0)\n',
                                  '        if (++ticks % 25 == 0)\n'),
    'the crash watch does not look': ('runtime', '    case STALL_CRASH_ASK_QUIT:\n        runtime_low_memory_check();\n',
                                      '    case STALL_CRASH_ASK_QUIT:\n'),
    'the mark through the heap': ('runtime',
        '    if (card_write_direct( runtime_low_memory_mark, text, translated, line, sizeof(line) ))\n',
        '    if (first_run_mark_write( runtime_low_memory_mark, text ))\n'),
    'written more than once': ('runtime',
        '    if (!__atomic_compare_exchange_n( &runtime_low_memory_written, &expected, 1, 0,',
        '    if (expected && !__atomic_compare_exchange_n( &runtime_low_memory_written, &expected, 1, 0,'),
    'the setting turns it on over the file': ('runtime',
        'if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, low, sizeof(low) ) && !low_memory_setting( low ))',
        'if (launcher_kv_get( &kv, LOW_MEMORY_SETTING, low, sizeof(low) ))'),
    'game-fix not asked': ('runtime',
        '    switch (low_memory_step( marked, runtime_low_memory, runtime_game_fix, runtime_profile_dxvk_taken, installed ))\n',
        '    switch (low_memory_step( marked, runtime_low_memory, 1, runtime_profile_dxvk_taken, installed ))\n'),
    'the mark after the version is resolved': ('runtime',
        '                    if (!runtime_low_memory_dxvk( machine, graphics.text, sizeof(graphics.text) ))\n'
        '                    {\n'
        '                        log_line( "[DXVK] the low-memory settings exceed the configuration limit" );\n'
        '                        return return_to_launcher();\n'
        '                    }\n'
        '                    runtime_dxvk_stand_in( machine );\n'
        '                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );\n',
        '                    runtime_dxvk_stand_in( machine );\n'
        '                    dxvk_resolve_version( runtime_dxvk_source, RUNTIME_DIR, machine, runtime_dxvk_version, &selected );\n'
        '                    if (!runtime_low_memory_dxvk( machine, graphics.text, sizeof(graphics.text) ))\n'
        '                    {\n'
        '                        log_line( "[DXVK] the low-memory settings exceed the configuration limit" );\n'
        '                        return return_to_launcher();\n'
        '                    }\n'),
    'no chunk line': ('runtime',
        '                    if (selected.installed &&\n'
        '                        !runtime_dxvk_chunk_default( selected.version, graphics.text, sizeof(graphics.text) ))\n',
        '                    if (0)\n'),
    'the mark\'s lines left out': ('runtime',
        '    if (!launcher_dxvk_config_add( conf, size, LOW_MEMORY_DXVK_CONF, sizeof(LOW_MEMORY_DXVK_CONF) - 1 )) return 0;\n',
        ''),
    'the profile never said taken': ('runtime', '    runtime_profile_dxvk_taken = 1;\n', ''),
    'the launcher ignores the mark': ('launcher', 'low_memory_mark_path( settings, mark, sizeof(mark) ) || !file_exists( mark ) ||',
                                      'low_memory_mark_path( settings, mark, sizeof(mark) ) ||'),
    'a mark whatever the graphics': ('runtime', '    if (graphics == LOW_MEMORY_GRAPHICS_SMALL)\n', '    if (0)\n'),
    'no Vulkan samples': ('runtime', '                runtime_low_memory_sample();\n', ''),
    'always never read': ('runtime', '                    runtime_low_memory_always = 1;\n', ''),
    'the profile over VKD3D': ('runtime', '    if (runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)\n    {\n        log_line( "[PROFILE]',
                               '    if (0)\n    {\n        log_line( "[PROFILE]'),
    'the mark over VKD3D': ('runtime', '    if (marked && runtime_d3d == LAUNCHER_D3D_DXVK_VKD3D)\n',
                            '    if (marked && 0)\n'),
    'the launcher shows VKD3D taken over': ('launcher', ' || p->settings.d3d == LAUNCHER_D3D_DXVK_VKD3D ||', ' ||'),
    'dxvk.conf never written without settings': ('runtime',
        '        if (!runtime_dxvk_conf_written)\n            runtime_dxvk_conf_fallback( target,',
        '        if (0)\n            runtime_dxvk_conf_fallback( target,'),
    'written with the settings never said': ('runtime', '                runtime_dxvk_conf_written = 1;\n', ''),
    'the fallback keeps the last lines': ('runtime', '    graphics.text[0] = 0;\n    snprintf( game_conf,',
                                          '    snprintf( game_conf,'),
    'the launcher ignores no-low-memory.txt': ('launcher',
        'if (n > 0 && (size_t)n < sizeof(path) - length && file_exists( path )) low = 0;', '(void)n;'),
    'the prebuild ignores the mark': ('runtime', '    switch (low_memory_dxvk_over( d3d_block != LAUNCHER_D3D_DXVK, game_fix,\n',
                                      '    switch (low_memory_dxvk_over( d3d_block != LAUNCHER_D3D_DXVK, game_fix, 0 &&\n'),
    'the prebuild takes the final Direct3D': ('runtime', '    d3d_block = d3d;', '    d3d_block = LAUNCHER_D3D_DXVK;'),
    'the prebuild ignores no-low-memory.txt': ('runtime', '!access( off, F_OK )) low = 0;', '!access( off, F_OK )) {}'),
    'the prebuild without the stand-in': ('runtime',
        '    dxvk_own_build_stand_in( &source, RUNTIME_DIR, machine, dxvk_version );\n    dxvk_resolve_version( source,',
        '    dxvk_resolve_version( source,'),
}
for name, (which, old, new) in source_mutants.items():
    texts = {'runtime': runtime, 'launcher': launcher}
    assert texts[which].count(old) == 1, name
    texts[which] = texts[which].replace(old, new)
    try:
        runtime_checks(texts['runtime'], texts['launcher'])
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: {name}')
    else:
        raise AssertionError(f'mutant survived: {name}')
print(f'low memory check passed; scratch in {work}')
