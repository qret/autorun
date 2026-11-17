"""After the forwarders are rebuilt the launcher starts Autorun again in a new
process (appletRestartProgram), so the console sets the memory by the new
NACP; only after a rebuild that went through, only as an application, and once:
a note on the card stops a loop and goes when no forwarder is left outdated."""
from pathlib import Path
import re
import sys

SOURCE = Path(__file__).resolve().parents[1] / 'source'


def function(text, signature):
    start = text.index(signature)
    end = text.index('\n}\n', start)
    return text[start:end + 3]


def check(runtime, launcher):
    restart = function(runtime, 'static int launcher_restart_program( void )')
    guard = restart.find('if (!access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ))')
    note = restart.find('if (!write_line( RUNTIME_FORWARDER_RESTART_FILE, "1" )) return -1;')
    call = restart.find('rc = appletRestartProgram( NULL, 0 );')
    if guard < 0 or note < 0 or call < 0 or not guard < note < call:
        return 'the restart is not made once, noted before it'
    if '.restart_program = appletGetAppletType() == AppletType_Application ? launcher_restart_program : NULL,' not in runtime:
        return 'the restart is offered outside an application'
    stale = function(runtime, 'static int runtime_find_stale_forwarders( void )')
    if 'if (!count) remove( RUNTIME_FORWARDER_RESTART_FILE );' not in stale:
        return 'the note never goes, so a later rebuild could not restart'
    update = function(launcher, 'void launcher_forwarder_update_all(')
    if not re.search(r'if \(run_job\( ui, &job, status \) && options->restart_program\)\s*\{', update):
        return 'the restart does not wait for a rebuild that went through'
    if update.find('options->restart_program();') < update.find('Autorun now starts again to use it.'):
        return 'the restart comes before the user is told'
    if 'if (job.ok)' not in update or 'Start Autorun again from the HOME Menu to use it.' not in update:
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
            'if (run_job( ui, &job, status ) && options->restart_program)', 'if (options->restart_program)', 1)),
        'no loop guard': (runtime.replace('if (!access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ))',
                                          'if (0 && !access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ))', 1), launcher),
        'note never cleared': (runtime.replace('    if (!count) remove( RUNTIME_FORWARDER_RESTART_FILE );\n', '', 1), launcher),
        'restart as an applet': (runtime.replace(
            'appletGetAppletType() == AppletType_Application ? launcher_restart_program : NULL',
            'launcher_restart_program', 1), launcher),
        'no fallback word': (runtime, launcher.replace('    if (job.ok)\n', '    if (0)\n', 1)),
    }
    for name, (rt, ln) in mutants.items():
        if (rt, ln) == (runtime, launcher):
            print('FAIL mutant did not apply:', name)
            return 1
        if check(rt, ln) is None:
            print('FAIL mutant survived:', name)
            return 1
    print('Forwarder restart: once, after a rebuild, as an application (%d mutants caught)' % len(mutants))
    return 0


if __name__ == '__main__':
    sys.exit(main())
