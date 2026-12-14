#!/usr/bin/env python3
"""The Direct3D 12 mark (source/d3d12_mark.h; runtime.c, runtime_exit_note,
runtime_d3d12_mark_take; launcher.c, start_program, the Direct3D renderer
row).

A game that closed because Wine's d3d12.dll met DXVK's dxgi.dll under
Direct3D DXVK (Resident Evil 2's newest build) leaves
<base>.wine-nx-d3d12.txt beside its settings file; its next runs take
Direct3D DXVK + VKD3D in place of DXVK, said in a [D3D12] line, with the VKD3D
the settings name or the newest on the card, which the launcher fetches as it
does for that renderer. d3d12-mark=0 or no-d3d12-mark.txt turns it off,
choosing the renderer again in Game Settings removes the mark, and the note
the launcher shows says what the next start does. For every game. Not left
by a run that showed a frame or ended on an exception's code (a game that
only asked for Direct3D 12 and went on with 11, then crashed), nor taken or
left for a game whose own settings choose Direct3D.

Runs tests/d3d12_mark.c on the header as it is and on mutants of it, and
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
header = (hw / 'source/d3d12_mark.h').read_text()
test = (hw / 'tests/d3d12_mark.c').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
launcher = (hw / 'source/launcher.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='d3d12-mark-'))


def run(name, text):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/d3d12_mark.h').write_text(text)
    (tree / 'tests/d3d12_mark.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-g',
                            str(tree / 'tests/d3d12_mark.c'), '-o', str(tree / 'd3d12_mark')],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0',
               UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(tree / 'd3d12_mark')], env=env, capture_output=True, text=True, timeout=60)


def block(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}\n', begin) + 3]


def runtime_checks(text, launcher_text):
    assert '#include "d3d12_mark.h"' in text
    # On by default, reset for each game; the mark's path beside the settings
    # file of the program chosen, the file in its folder turning it off.
    reset = text.index('        runtime_d3d12_mark_on = 1;\n        runtime_d3d12_mark[0] = 0;\n')
    prep = block(text, 'static void runtime_d3d12_mark_prepare( const char *target, const char *settings_path )')
    assert '"%.*s" D3D12_MARK_OFF_FILE' in prep and 'runtime_d3d12_mark_on = 0;' in prep
    assert 'd3d12_mark_path( settings_path, runtime_d3d12_mark, sizeof(runtime_d3d12_mark) );' in prep
    read = text.index('            launcher_settings_read( &kv, &settings );\n', reset)
    setting = text.index('if (launcher_kv_get( &kv, D3D12_MARK_SETTING, mark, sizeof(mark) ) && '
                         '!d3d12_mark_setting( mark ))', read)
    assert text.index('                {\n                    runtime_d3d12_mark_on = 0;\n'
                      '                    runtime_d3d12_mark_from = "d3d12-mark=0', setting) - setting < 100
    chosen = text.index('            runtime_d3d = settings.d3d;\n', read)
    versions = text.index('            memcpy( runtime_dxvk_version, settings.dxvk_version, '
                          'sizeof(runtime_dxvk_version) );\n', chosen)
    take = text.index('            runtime_d3d12_mark_take( target, settings_path );\n', versions)
    dxvk = text.index('            if (runtime_d3d != LAUNCHER_D3D_WINE)\n            {\n', take)
    profile = text.index('runtime_profile_dxvk( game_profile_find( target ), machine,', dxvk)
    assert setting < take < dxvk < profile
    # The take: the step with the switch and the choice, DXVK + VKD3D in place
    # of DXVK with the DXVK it can pair with, said in the log; the others said.
    fn = block(text, 'static void runtime_d3d12_mark_take( const char *target, const char *settings_path )')
    assert fn.index('runtime_d3d12_mark_prepare( target, settings_path );') < fn.index('d3d12_mark_read(')
    step = fn.index('    switch (d3d12_mark_step( marked, runtime_d3d12_mark_on, runtime_d3d == LAUNCHER_D3D_DXVK ))\n')
    for case in ('    case D3D12_MARK_NONE:\n', '    case D3D12_MARK_OFF:\n', '    case D3D12_MARK_CHOSEN:\n'):
        at = fn.index(case, step)
        assert fn.index('        return;\n', at) < fn.index('    }\n', step), case
        if case != '    case D3D12_MARK_NONE:\n':
            assert fn.index('log_line( "[D3D12]', at) < fn.index('        return;\n', at), case
    go = fn.index('    runtime_d3d = LAUNCHER_D3D_DXVK_VKD3D;\n', step)
    pair = fn.index('    if (runtime_dxvk_source == DXVK_SOURCE_SAREK ||\n', go)
    assert fn.index('        runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;\n        runtime_dxvk_version[0] = 0;\n', pair)
    assert fn.index('log_line( "[D3D12] %s from an earlier run (%s): Direct3D DXVK + VKD3D', go)
    # Left when the run closes so, once, with the launcher's note saying it.
    note = block(text, 'static void runtime_exit_note( void )')
    wanted = note.index('    if (d3d12_mark_wanted( code, refused, runtime_d3d == LAUNCHER_D3D_DXVK && !runtime_d3d12_game_api,\n'
                        '                           runtime_d3d12_mark_on, __atomic_load_n( &frame_last_tick, __ATOMIC_RELAXED ) != 0 ) &&\n'
                        '        runtime_d3d12_mark[0] &&')
    # The game's own Direct3D (game_settings_d3d_api) stays: not taken over
    # by the mark, nor marked; the launcher fetches no VKD3D for it.
    own = fn.index('    runtime_d3d12_game_api = runtime_target_machine( target, &machine ) ? 0 :\n'
                   '                             game_settings_d3d_api( WINE_ROOT, target, machine );\n')
    kept_own = fn.index('    if (marked && runtime_d3d12_mark_on && runtime_d3d12_game_api)\n    {\n', own)
    assert fn.index('        return;\n', kept_own) < step
    params = block(text, 'static RTL_USER_PROCESS_PARAMETERS *runtime_create_process_params(')
    assert '    if (api < 0) return NULL;\n    runtime_d3d12_game_api = api;\n' in params
    assert text.index('        runtime_d3d12_game_api = 0;\n', reset) - reset < 200
    made = note.index('horizon_exit_note( note, sizeof(note),')
    assert made < wanted
    written = note.index('write_line( runtime_d3d12_mark, text )', wanted)
    assert note.index('\n            d3d12_mark_note( note, sizeof(note), program ? program : "The game" );\n', written) < note.index('log_line( "[EXIT] the launcher will say: %s", note );')
    assert note.index('log_line( "[D3D12] %s: ', written)
    # The launcher: the renderer the start fetches, the row, the choice.
    start = block(launcher_text, 'static int start_program( struct launcher *l, struct program *p, char *target, size_t size )')
    marked = start.index('    if (p->settings.d3d == LAUNCHER_D3D_DXVK && program_d3d12_marked( l, p ))\n')
    prepare = start.index('    ready = p->settings.d3d == LAUNCHER_D3D_WINE || prepare_program_graphics( l, p );\n', marked)
    assert marked < start.index('        p->settings.d3d = LAUNCHER_D3D_DXVK_VKD3D;\n', marked) < prepare
    # The settings' renderer and DXVK back in memory whether the fetch went
    # well or not, before the start goes on.
    kept = start.index('    source = p->settings.dxvk_source;\n    strcpy( dxvk, p->settings.dxvk_version );\n')
    assert kept < marked
    back = start.index('    if ((int)p->settings.d3d != d3d)\n    {\n        p->settings.dxvk_source = source;\n'
                       '        strcpy( p->settings.dxvk_version, dxvk );\n    }\n    p->settings.d3d = d3d;\n'
                       '    if (!ready) return 0;\n', prepare)
    assert back < start.index('    save_library( l );\n', back)
    marked_fn = block(launcher_text, 'static int program_d3d12_marked( const struct launcher *l, const struct program *p )\n{')
    assert '    if (game_settings_d3d_api( l->options->runtime_dir, p->path, p->machine )) return 0;\n' in marked_fn
    assert 'file_exists( path )) return 0;\n    return 1;\n' in marked_fn and '!d3d12_mark_setting( value )) return 0;' in marked_fn
    assert 'D3D12_MARK_SETTING' in marked_fn and '"%s" D3D12_MARK_OFF_FILE' in marked_fn and \
        'if (!program_d3d12_mark_path( l, p, mark, sizeof(mark) ) || !file_exists( mark ) ||' in marked_fn
    row = launcher_text.index('ADD_ROW( ROW_D3D9, SECTION_GRAPHICS, "Direct3D renderer",')
    assert launcher_text.index('d3d12 ? " (Direct3D 12: DXVK + VKD3D)" : ""', row) - row < 1500
    assert launcher_text.index('(p->settings.d3d == LAUNCHER_D3D_DXVK_VKD3D || d3d12) &&', row) - row < 1500
    choose = launcher_text.index('        case ROW_D3D9:\n')
    forget = launcher_text.index('            program_d3d12_forget( l, p );\n', choose)
    assert forget < launcher_text.index('            p->settings.d3d = selected;\n', choose)
    over = block(launcher_text, 'static int dxvk_taken_over(')
    assert 'program_d3d12_marked( l, p )' in over


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
runtime_checks(runtime, launcher)
print('the runtime leaves the mark and takes DXVK + VKD3D by it; the launcher fetches it, shows it and forgets it')

mutants = {
    'a clean quit marked': ('    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;',
                            '    (void)exit_code;\n    return enabled && !framed && wine_adapter_refused && dxvk_only;'),
    'marked without the refusal': ('    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;',
                                   '    (void)wine_adapter_refused;\n    return enabled && exit_code && exit_code < 0xc0000000u && !framed && dxvk_only;'),
    'marked under any renderer': ('    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;',
                                  '    (void)dxvk_only;\n    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused;'),
    'switch ignored when written': ('    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;',
                                    '    (void)enabled;\n    return exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;'),
    # a game that only asked for Direct3D 12, went on with 11 and
    # drew, then crashed, was marked and took VKD3D from then on
    'marked after frames': ('    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;',
                            '    (void)framed;\n    return enabled && exit_code && exit_code < 0xc0000000u && wine_adapter_refused && dxvk_only;'),
    'marked on an exception\'s code': ('    return enabled && exit_code && exit_code < 0xc0000000u && !framed && wine_adapter_refused && dxvk_only;',
                                       '    return enabled && exit_code && !framed && wine_adapter_refused && dxvk_only;'),
    'switch ignored when read': ('    if (!enabled) return D3D12_MARK_OFF;\n', '    (void)enabled;\n'),
    'over the player\'s choice': ('    if (!dxvk_chosen) return D3D12_MARK_CHOSEN;\n', '    (void)dxvk_chosen;\n'),
    'choice before the switch': ('    if (!enabled) return D3D12_MARK_OFF;\n    if (!dxvk_chosen) return D3D12_MARK_CHOSEN;\n',
                                 '    if (!dxvk_chosen) return D3D12_MARK_CHOSEN;\n    if (!enabled) return D3D12_MARK_OFF;\n'),
    'off by default': ('    return !value || (strcmp( value, "0" ) && strcasecmp( value, "off" ));',
                       '    return value && strcmp( value, "0" ) && strcasecmp( value, "off" );'),
    'named as the memory mark': ('#define D3D12_MARK_SUFFIX          ".wine-nx-d3d12.txt"',
                                 '#define D3D12_MARK_SUFFIX          ".wine-nx-lowmem.txt"'),
    'mark beside any file': ('    if (length <= suffix || strcmp( settings_path + length - suffix, D3D12_MARK_SETTINGS_SUFFIX )) return 0;\n',
                             '    if (length <= suffix) return 0;\n'),
    'line end kept': ('out[strcspn( out, "\\r\\n" )] = 0;', 'out[strcspn( out, "\\n" )] = 0;'),
    'the note says nothing new': ('"Autorun runs it with DXVK + VKD3D; choosing', '"Autorun asks; choosing'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-').replace("'", ''), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

source_mutants = {
    'never taken': ('runtime', '            runtime_d3d12_mark_take( target, settings_path );\n', ''),
    'taken after the DXVK block': ('runtime',
        '            runtime_d3d12_mark_take( target, settings_path );\n            if (runtime_d3d != LAUNCHER_D3D_WINE)\n',
        '            if (runtime_d3d != LAUNCHER_D3D_WINE)\n'),
    'the setting not read': ('runtime', '                    runtime_d3d12_mark_on = 0;\n                    runtime_d3d12_mark_from = "d3d12-mark=0',
                             '                    runtime_d3d12_mark_from = "d3d12-mark=0'),
    'Sarek kept under VKD3D': ('runtime', '        runtime_dxvk_source = DXVK_SOURCE_OFFICIAL;\n        runtime_dxvk_version[0] = 0;\n',
                               ''),
    'never left': ('runtime', '    if (d3d12_mark_wanted( code, refused, runtime_d3d == LAUNCHER_D3D_DXVK && !runtime_d3d12_game_api,\n',
                   '    if (0 && d3d12_mark_wanted( code, refused, 1,\n'),
    'frames not looked at': ('runtime', 'runtime_d3d12_mark_on, __atomic_load_n( &frame_last_tick, __ATOMIC_RELAXED ) != 0 ) &&',
                             'runtime_d3d12_mark_on, 0 ) &&'),
    'marked over the game\'s own Direct3D 11': ('runtime', 'runtime_d3d == LAUNCHER_D3D_DXVK && !runtime_d3d12_game_api,',
                                                 'runtime_d3d == LAUNCHER_D3D_DXVK,'),
    'taken over the game\'s own Direct3D': ('runtime', '    if (marked && runtime_d3d12_mark_on && runtime_d3d12_game_api)\n',
                                             '    if (0)\n'),
    'the launcher fetches VKD3D over the game\'s own Direct3D': ('launcher',
        '    if (game_settings_d3d_api( l->options->runtime_dir, p->path, p->machine )) return 0;\n', ''),
    'the old note kept': ('runtime', '            d3d12_mark_note( note, sizeof(note),', '            0 && d3d12_mark_note( note, sizeof(note),'),
    'the launcher fetches DXVK only': ('launcher', '        p->settings.d3d = LAUNCHER_D3D_DXVK_VKD3D;\n', ''),
    'the launcher loses the settings\' DXVK': ('launcher', '        p->settings.dxvk_source = source;\n', ''),
    'the launcher keeps VKD3D on a failed fetch': ('launcher', '    p->settings.d3d = d3d;\n    if (!ready) return 0;\n',
                                                   '    if (!ready) return 0;\n    p->settings.d3d = d3d;\n'),
    'the row hides VKD3D\'s download': ('launcher', '(p->settings.d3d == LAUNCHER_D3D_DXVK_VKD3D || d3d12) &&',
                                        '(p->settings.d3d == LAUNCHER_D3D_DXVK_VKD3D) &&'),
    'the launcher keeps the mark on a choice': ('launcher', '            program_d3d12_forget( l, p );\n', ''),
    'the launcher ignores no-d3d12-mark.txt': ('launcher', '    if (n > 0 && (size_t)n < sizeof(path) - length && file_exists( path )) return 0;\n'
                                               '    return 1;\n', '    (void)n;\n    return 1;\n'),
    'the launcher ignores d3d12-mark=0': ('launcher', '        !d3d12_mark_setting( value )) return 0;\n', '        0) return 0;\n'),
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
print(f'Direct3D 12 mark check passed; scratch in {work}')
