#!/usr/bin/env python3
"""The log on the card (runtime.c, launcher.c, launcher_settings.h): off unless
settings.json log or the game's own log= turns it on. Off, log_line writes into
a stream that keeps nothing, the game's log and its watch file are not opened,
and the crash note does not depend on it. On from the launcher or the game's
settings, the runtime's log goes back to the card.

Read from the sources, then mutants of them, each of which must fail: on by
default, the setting not read before the first line, the game's log opened
while off, the launcher's or the game's choice not followed, the key not
kept in the game's settings."""
from pathlib import Path

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
texts = {name: (source / name).read_text() for name in ('runtime.c', 'launcher.c', 'launcher_settings.h', 'launcher.h')}


def function(text, head):
    at = text.index(head)
    end = text.index('\n}\n', at)
    return text[at:end]


def problems(t):
    runtime, launcher, settings, header = t['runtime.c'], t['launcher.c'], t['launcher_settings.h'], t['launcher.h']
    found = []
    main = function(runtime, 'int main( int argc, char **argv )')
    early = 'runtime_log_on = wine_nx_config_bool( &runtime_config, "log", 0 );'
    open_ = 'log_file = runtime_log_on ? fopen( RUNTIME_LOGS "/autorun_runtime.log", "w" ) : log_nowhere();'
    if early not in main or open_ not in main or main.index(early) > main.index(open_):
        found.append('the setting is not read, off by default, before the log opens')
    if 'runtime_log_on = config_bool( "log", 0, "log.txt", 0 );' not in main:
        found.append('settings.json does not get log, off')
    if 'return (int)size;' not in function(runtime, 'static int log_nowhere_write('):
        found.append('the stream that keeps nothing refuses lines')
    game = function(runtime, 'static void open_game_log( const char *target )')
    if 'runtime_log_to_card( runtime_log_on );\n    if (!log_file || !runtime_log_on) return;' not in game:
        found.append("the game's log opened while the log is off")
    card = function(runtime, 'static void runtime_log_to_card( int on )')
    if 'log_file = next;' not in card or 'fclose' in card:
        found.append('the log not switched, or the old file closed under other threads')
    if ('runtime_log_on = options.log;\n        runtime_log_to_card( runtime_log_on );' not in main or
            'wine_nx_config_set_bool( &runtime_config, "log", options.log );' not in main or
            '.log = runtime_log_on,' not in main):
        found.append("the launcher's choice not followed or kept")
    if 'if (settings.log >= 0) runtime_log_on = settings.log;' not in main:
        found.append("the game's own setting not followed")
    if ('settings->log = launcher_setting_state( kv, "log" );' not in settings or
            'launcher_kv_set( kv, "log", states[settings->log + 1] ) &&' not in settings):
        found.append("log not kept in the game's settings")
    if ('case SET_LOG: l->options->log = !l->options->log; break;' not in launcher or
            'int *state = id == ROW_LOG ? &p->settings.log :' not in launcher or
            '    int log;\n' not in header):
        found.append('no Log row in the launcher')
    if '[SET_LOG] = SET_SECTION_DIAGNOSTICS,' not in launcher or \
            '[SET_VERBOSE] = SET_SECTION_DIAGNOSTICS, [SET_PROFILE] = SET_SECTION_DIAGNOSTICS,' not in launcher:
        found.append('Log, Verbose traces and Profiler not under Diagnostics in the settings')
    if 'crash_note_write( LAUNCH_NOTE, runtime_crash_note )' not in runtime or \
            'runtime_log_on' in function(runtime, 'static int crash_note_write('):
        found.append('the crash note depends on the log')
    return found


assert not problems(texts), problems(texts)
print('log switch: off by default, nothing to the card while off, the game and the launcher decide, the note kept')

mutants = {
    'on by default': ('runtime.c', 'wine_nx_config_bool( &runtime_config, "log", 0 );', 'wine_nx_config_bool( &runtime_config, "log", 1 );'),
    'settings.json on by default': ('runtime.c', 'config_bool( "log", 0, "log.txt", 0 );', 'config_bool( "log", 1, "log.txt", 0 );'),
    'always to the card': ('runtime.c', ': log_nowhere();\n    if (log_file)', ': fopen( RUNTIME_LOGS "/autorun_runtime.log", "w" );\n    if (log_file)'),
    'lines refused': ('runtime.c', '    return (int)size;\n', '    return 0;\n'),
    "game's log while off": ('runtime.c', '    if (!log_file || !runtime_log_on) return;\n', '    if (!log_file) return;\n'),
    'old file closed': ('runtime.c', '    log_file = next;\n', '    fclose( log_file );\n    log_file = next;\n'),
    "launcher's choice ignored": ('runtime.c', '        runtime_log_on = options.log;\n', ''),
    "game's setting ignored": ('runtime.c', '            if (settings.log >= 0) runtime_log_on = settings.log;\n', ''),
    'not saved for the game': ('launcher_settings.h', '           launcher_kv_set( kv, "log", states[settings->log + 1] ) &&\n', ''),
    'Log outside Diagnostics': ('launcher.c', '[SET_LOG] = SET_SECTION_DIAGNOSTICS,', '[SET_LOG] = SET_SECTION_DEFAULTS,'),
    'no row': ('launcher.c', '        case SET_LOG: l->options->log = !l->options->log; break;\n', ''),
}
for name, (file, old, new) in mutants.items():
    assert texts[file].count(old) == 1, name
    changed = dict(texts)
    changed[file] = texts[file].replace(old, new, 1)
    assert problems(changed), f'mutant passes: {name}'
    print(f'mutant fails: {name}')
print('log switch: ok')
