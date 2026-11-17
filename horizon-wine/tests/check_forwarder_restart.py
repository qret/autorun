"""After the forwarders are rebuilt the launcher starts Autorun again in a new
process (appletRestartProgram), so the console sets the memory by the new
NACP: when at least one was rebuilt, only as an application, and once (a note
on the card stops a loop and goes when no forwarder is left outdated). One the
console would not let us rebuild is set aside, not tried and warned about at
every start."""
from pathlib import Path
import sys

SOURCE = Path(__file__).resolve().parents[1] / 'source'


def function(text, signature):
    start = text.index(signature)
    end = text.index('\n}\n', start)
    return text[start:end + 3]


def check(runtime, launcher):
    restart = function(runtime, 'static int launcher_restart_program( void )')
    nothing = restart.find('if (!runtime_forwarders_updated) return -1;')
    guard = restart.find('if (!access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ))')
    note = restart.find('if (!write_line( RUNTIME_FORWARDER_RESTART_FILE, "1" )) return -1;')
    call = restart.find('rc = appletRestartProgram( NULL, 0 );')
    if nothing < 0:
        return 'the restart goes on with nothing rebuilt'
    if guard < 0 or note < 0 or call < 0 or not nothing < guard < note < call:
        return 'the restart is not made once, noted before it'
    if '.restart_program = appletGetAppletType() == AppletType_Application ? launcher_restart_program : NULL,' not in runtime:
        return 'the restart is offered outside an application'
    stale = function(runtime, 'static int runtime_find_stale_forwarders( void )')
    if 'if (!count) remove( RUNTIME_FORWARDER_RESTART_FILE );' not in stale:
        return 'the note never goes, so a later rebuild could not restart'
    rebuild = function(runtime, 'static int launcher_update_forwarders( char *report, size_t size )')
    if 'if (rc) runtime_forwarder_skip( stale->id );' not in rebuild or 'else runtime_forwarders_updated++;' not in rebuild:
        return 'a forwarder that could not be rebuilt is not set aside, or one that was is not counted'
    if 'if (runtime_forwarder_skipped( id )) return 0;' not in function(runtime, 'static int runtime_forwarder_stale('):
        return 'a forwarder set aside is tried again at every start'
    update = function(launcher, 'void launcher_forwarder_update_all(')
    gate = 'if (options->restart_program && options->forwarders_rebuilt && options->forwarders_rebuilt())'
    if gate not in update:
        return 'the restart does not wait for a forwarder that was rebuilt'
    if update.find('options->restart_program();') < update.find('Autorun now starts again to use it.'):
        return 'the restart comes before the user is told'
    if update.count('options->forwarders_rebuilt()') < 2 or 'Start Autorun again from the HOME Menu to use it.' not in update:
        return 'no word when the restart was refused'
    return None


def main():
    runtime = (SOURCE / 'runtime.c').read_text(encoding='utf-8')
    launcher = (SOURCE / 'launcher_forwarder.c').read_text(encoding='utf-8')
    error = check(runtime, launcher)
    if error:
        print('FAIL', error)
        return 1
    mutants = {
        'restart without a rebuild': (runtime, launcher.replace(
            'if (options->restart_program && options->forwarders_rebuilt && options->forwarders_rebuilt())',
            'if (options->restart_program)', 1)),
        'restart with nothing rebuilt': (runtime.replace('    if (!runtime_forwarders_updated) return -1;', '', 1), launcher),
        'no loop guard': (runtime.replace('if (!access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ))',
                                          'if (0 && !access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ))', 1), launcher),
        'note never cleared': (runtime.replace('    if (!count) remove( RUNTIME_FORWARDER_RESTART_FILE );\n', '', 1), launcher),
        'restart as an applet': (runtime.replace(
            'appletGetAppletType() == AppletType_Application ? launcher_restart_program : NULL',
            'launcher_restart_program', 1), launcher),
        'failure not set aside': (runtime.replace('        if (rc) runtime_forwarder_skip( stale->id );\n', '', 1), launcher),
        'set aside but tried again': (runtime.replace('    if (runtime_forwarder_skipped( id )) return 0;\n', '', 1), launcher),
        'no fallback word': (runtime, launcher.replace(
            'Start Autorun again from the HOME Menu to use it.', 'Start it.', 1)),
    }
    for name, (rt, ln) in mutants.items():
        if (rt, ln) == (runtime, launcher):
            print('FAIL mutant did not apply:', name)
            return 1
        if check(rt, ln) is None:
            print('FAIL mutant survived:', name)
            return 1
    print('Forwarder restart: after any rebuild, once, as an application; failures set aside (%d mutants caught)'
          % len(mutants))
    return 0


if __name__ == '__main__':
    sys.exit(main())
