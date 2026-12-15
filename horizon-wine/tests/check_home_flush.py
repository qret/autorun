#!/usr/bin/env python3
"""Closing a game from the HOME menu writes out what is held first
(source/home_flush.c, runtime.c).

home_flush.c is built on the host with tests/home_flush_test.c standing in
for the applet (LockExit, the message event, ReceiveMessage, UnlockExit, the
process's end), the steps it writes out and the runtime's log: the exit
request writes the pipelines, Mesa's queue (short of the card's reserve),
the registry and the card, says so, sends the log, lets the exit go and ends
the process after a grace; a card that hangs lets the exit go when the
budget is spent; a stop lets it go once and writes nothing; the focus
leaving writes out without Mesa's queue; a refused lock watches nothing; the
runtime's own way out leaves Mesa's queue to it; an event with nothing to
take does not spin; a stop during a close from HOME waits for it. Then
mutants of home_flush.c, each of which must fail a scenario.

The runtime's hooks and its start are taken from runtime.c and built with
stand-ins, and the runtime, the build and the suite are checked as text:
the setting, the start after the last restart for the layout, the stop on
every way back to the loader, before the threads' pages are counted."""
import concurrent.futures
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source_path = root / 'source' / 'home_flush.c'
source = source_path.read_text(encoding='utf-8')
harness = root / 'tests' / 'home_flush_test.c'
runtime = (root / 'source' / 'runtime.c').read_text(encoding='utf-8')
cmake = (root / 'CMakeLists.txt').read_text(encoding='utf-8')
suite = (root / 'check-runtime-console.sh').read_text(encoding='utf-8')
cc = os.environ.get('CC', 'cc')
work = Path(tempfile.mkdtemp(prefix='home-flush.', dir=os.environ.get('TMPDIR')))
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread', '-fsanitize=address,undefined',
         '-fno-omit-frame-pointer', '-g', '-DHOME_FLUSH_GRACE_MS=50', '-DHOME_FLUSH_TAIL_MS=100',
         '-DHOME_FLUSH_JOIN_MS=100', f'-I{root / "source"}']


def function(text, head):
    start = text.index(head)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def run(name, text, extra=()):
    """Builds home_flush.c as text with the harness and runs it; True if every
    scenario passed."""
    folder = work / re.sub(r'\W+', '_', name)
    folder.mkdir()
    (folder / 'home_flush.c').write_text(text, encoding='utf-8')
    binary = folder / 'test'
    built = subprocess.run([cc, *flags, *extra, str(harness), str(folder / 'home_flush.c'), '-o', str(binary)],
                           capture_output=True, text=True)
    if built.returncode:
        raise SystemExit(f'{name}: build failed\n{built.stderr}')
    ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)
    return ran.returncode == 0, ran.stdout + ran.stderr


ok, output = run('original', source)
print(output, end='')
assert ok, 'home_flush.c fails its scenarios'

MUTANTS = (
    ('exit not let go after the write-out',
     '    hf_unlock();\n    /* The system ends the process once the exit goes', '    /* The system ends the process once the exit goes'),
    ('no budget: waits for the write-out for good',
     'done = hf_job_wait( hf.budget_ms - left );', 'done = hf_job_wait( HOME_FLUSH_FOREVER );'),
    ('registry not written', '        if (&horizon_registry_flush) horizon_registry_flush();\n', ''),
    ('pipelines not written', '        if (&wine_nx_pipeline_record_flush) wine_nx_pipeline_record_flush();\n', ''),
    ('no tail: the [HOME] line and the log left behind',
     '        if (hf_post( HF_JOB_TAIL )) hf_job_wait( HOME_FLUSH_TAIL_MS );\n', ''),
    ('no reserve for the card after Mesa\'s queue',
     'deadline > now + HOME_FLUSH_CARD_RESERVE_MS ?\n                             (unsigned int)(deadline - now - HOME_FLUSH_CARD_RESERVE_MS) : 0',
     'deadline > now ?\n                             (unsigned int)(deadline - now) : 0'),
    ('card before Mesa\'s queue',
     '    if (job == HF_JOB_FULL && &wine_nx_mesa_cache_drain',
     '    if (&wine_nx_sd_cache_flush) wine_nx_sd_cache_flush();\n    if (job == HF_JOB_FULL && &wine_nx_mesa_cache_drain'),
    ('process not ended after the grace', '    hf_sleep_ms( HOME_FLUSH_GRACE_MS );\n    hf_exit_process();\n',
     '    hf_sleep_ms( HOME_FLUSH_GRACE_MS );\n'),
    ('no grace before the process ends', '    hf_sleep_ms( HOME_FLUSH_GRACE_MS );\n    hf_exit_process();\n',
     '    hf_exit_process();\n'),
    ('stop does not let the exit go', '    hf_unlock();\n    __atomic_store_n( &hf.state, HF_OFF, __ATOMIC_RELEASE );\n    hf_log( "[HOME] watch ended',
     '    __atomic_store_n( &hf.state, HF_OFF, __ATOMIC_RELEASE );\n    hf_log( "[HOME] watch ended'),
    ('exit let go twice', 'if (__atomic_exchange_n( &hf.locked, 0, __ATOMIC_ACQ_REL ) && !hf_applet_unlock())',
     'if ((__atomic_exchange_n( &hf.locked, 0, __ATOMIC_ACQ_REL ) || 1) && !hf_applet_unlock())'),
    ('an empty wake spins', '        if (!got) hf_sleep_ms( HOME_FLUSH_IDLE_WAKE_MS );\n', ''),
    ('a refused lock ignored', '    if (!hf_applet_lock())\n', '    if (!hf_applet_lock() && 0)\n'),
    ('held only after the lock', '    __atomic_store_n( &hf.locked, 1, __ATOMIC_RELEASE );\n    if (!hf_applet_lock())\n',
     "    if (!hf_applet_lock() || (__atomic_store_n( &hf.locked, 1, __ATOMIC_RELEASE ), 0))\n"),

    ('Mesa\'s queue waited for on the runtime\'s way out',
     ' && !__atomic_load_n( &hf.quitting, __ATOMIC_ACQUIRE ))', ')'),
    ('nothing written as the focus leaves', 'hf_post( HF_JOB_LIGHT ))', '0)'),
    ('written out as the focus comes back', 'focus != HOME_FLUSH_IN_FOCUS &&', 'focus &&'),
    ('a stop during the close does not wait for it',
     '        hf_sleep_ms( hf.budget_ms + HOME_FLUSH_TAIL_MS + HOME_FLUSH_GRACE_MS + 1000 );\n', ''),
    ('the close goes on after a stop began',
     '    if (!__atomic_compare_exchange_n( &hf.state, &(int){ HF_WATCHING }, HF_EXITING',
     '    if (0 && !__atomic_compare_exchange_n( &hf.state, &(int){ HF_WATCHING }, HF_EXITING'),
)


def mutant(case):
    name, old, new = case
    assert source.count(old) == 1, f'mutant does not apply: {name}'
    # A mutant may leave a helper unused; the scenarios are to catch it.
    passed, out = run(name, source.replace(old, new, 1), ('-Wno-unused-function',))
    return name, passed, out


with concurrent.futures.ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS', '4'))) as pool:
    for name, passed, out in pool.map(mutant, MUTANTS):
        assert not passed, f'mutant survived: {name}\n{out}'
        print(f'mutant fails as it should: {name}')

# The runtime's side, built with stand-ins: the hooks and the start.
RUNTIME_TEST = r'''
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "home_flush.h"

enum { AppletType_Application = 0, AppletType_LibraryApplet = 2 };
static int applet_type, runtime_home_flush, starts, flushes, locked_out;
static unsigned int started_budget;
static const struct home_flush_hooks *started_hooks;
static char last_line[400];
static FILE *log_file, *game_log_file;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

static int appletGetAppletType( void ) { return applet_type; }
static void log_line( const char *fmt, ... ) __attribute__((format(printf,1,2)));
static void log_line( const char *fmt, ... )
{
    va_list args;
    va_start( args, fmt );
    vsnprintf( last_line, sizeof(last_line), fmt, args );
    va_end( args );
}
static int log_lock_bounded( void )
{
    if (locked_out) return 0;
    pthread_mutex_lock( &log_mutex );
    flushes++;
    return 1;
}
int wine_nx_home_flush_start( const struct home_flush_hooks *hooks, unsigned int budget_ms )
{
    starts++;
    started_hooks = hooks;
    started_budget = budget_ms;
    return 1;
}

PIECES

int main( void )
{
    runtime_home_flush = 1;
    applet_type = AppletType_LibraryApplet;
    runtime_home_flush_start();
    if (starts) { printf( "started as a library applet\n" ); return 1; }
    applet_type = AppletType_Application;
    runtime_home_flush = 0;
    runtime_home_flush_start();
    if (starts) { printf( "started with home-flush off\n" ); return 1; }
    runtime_home_flush = 1;
    runtime_home_flush_start();
    if (starts != 1 || started_budget != HOME_FLUSH_BUDGET_MS || !strstr( last_line, "[HOME] watching" ))
    { printf( "not started as an application: %d %u %s\n", starts, started_budget, last_line ); return 1; }
    started_hooks->log( "[HOME] a line" );
    if (strcmp( last_line, "[HOME] a line" )) { printf( "the log hook lost the line\n" ); return 1; }
    started_hooks->log_flush();
    if (flushes != 1 || pthread_mutex_trylock( &log_mutex )) { printf( "the log's lock not taken and given back\n" ); return 1; }
    pthread_mutex_unlock( &log_mutex );
    locked_out = 1;
    started_hooks->log_flush();
    printf( "runtime hooks: passed\n" );
    return 0;
}
'''


def runtime_pieces_pass(text):
    test = work / 'runtime_pieces.c'
    body = '\n'.join(function(text, head) for head in (
        'static void home_flush_log( const char *line )',
        'static void home_flush_log_flush( void )',
        'static void runtime_home_flush_start( void )'))
    test.write_text(RUNTIME_TEST.replace('PIECES', body), encoding='utf-8')
    binary = work / 'runtime_pieces'
    built = subprocess.run([cc, *flags, '-Wno-unused-function', str(test), '-o', str(binary)],
                           capture_output=True, text=True)
    if built.returncode:
        print(built.stderr)
        return False
    ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
    print(ran.stdout, end='')
    return ran.returncode == 0


assert runtime_pieces_pass(runtime), 'the runtime\'s hooks or start fail'
for name, old, new in (
        ('started as a library applet', ' || appletGetAppletType() != AppletType_Application) return;', ') return;'),
        ('started with the setting off', 'if (!runtime_home_flush || ', 'if ('),
        ('log flushed without its lock', '    if (!log_lock_bounded()) return;\n', '')):
    text = runtime.replace(old, new, 1)
    assert text != runtime, f'mutant did not apply: {name}'
    assert not runtime_pieces_pass(text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


def stacks_checked(text):
    """Both threads log, and a log line may allocate and so reclaim through
    zstd on their stack: 256 KB, as the runtime's other such threads."""
    sizes = re.findall(r'hf_thread_start\( &hf\.\w+, hf_\w+_main, (\w+) \)', text)
    size = re.search(r'#define HOME_FLUSH_STACK \((\d+) \* 1024\)', text)
    return sizes == ['HOME_FLUSH_STACK'] * 2 and size is not None and int(size.group(1)) >= 256


assert stacks_checked(source), 'the threads of home_flush.c have small stacks'
for name, text in (('a small watch stack', source.replace('hf_watch_main, HOME_FLUSH_STACK', 'hf_watch_main, 0x8000', 1)),
                   ('small stacks', source.replace('#define HOME_FLUSH_STACK (256 * 1024)', '#define HOME_FLUSH_STACK (32 * 1024)', 1))):
    assert text != source, f'mutant did not apply: {name}'
    assert not stacks_checked(text), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


def text_checks(text, build, tests):
    """The runtime, the build and the suite around the module."""
    main = text[text.index('int main( int argc, char **argv )'):]
    leave = function(text, 'static int return_to_launcher( void )')
    clean = function(text, 'static int leave_cleanly( void )')
    start = main.find('    runtime_home_flush_start();\n')
    runtime_sources = build[build.index('add_executable(wine-nx-runtime'):]
    runtime_sources = runtime_sources[:runtime_sources.index(')')]
    return (start > 0 and start > main.rindex('runtime_restart_for_layout( target, why );') and
            start < main.index('    server_init_process(') and
            'runtime_home_flush = wine_nx_config_bool( &runtime_config, "home-flush", 1 );' in text and
            '#endif\n#include "home_flush.h"\n' in text and
            0 <= leave.find('    wine_nx_home_flush_quitting();\n') < leave.index('    write_out_mesa_cache();') and
            leave.index('    write_out_mesa_cache();') < leave.find('    wine_nx_home_flush_stop( "the program ended" );') <
            leave.index('    stop_log_flusher();') and
            leave.find('    wine_nx_home_flush_stop( "the program ended" );') < leave.index('memory_left_behind_ex( 1, &mine )') and
            0 <= clean.find('    wine_nx_home_flush_stop( "leaving" );') < clean.index('memory_left_behind( 0 )') and
            '    source/home_flush.c\n' in runtime_sources and
            'tests/check_home_flush.py' in tests)


assert text_checks(runtime, cmake, suite), 'the runtime, the build or the suite do not use home_flush.c as they should'
for name, text, build, tests in (
        ('started before the last restart for the layout',
         runtime.replace('    runtime_home_flush_start();\n', '', 1).replace(
             '    if (setjmp( quit_jump )) return return_to_launcher();\n',
             '    runtime_home_flush_start();\n    if (setjmp( quit_jump )) return return_to_launcher();\n', 1), cmake, suite),
        ('header only in a build with LSFG', runtime.replace('#endif\n#include "home_flush.h"\n', '#include "home_flush.h"\n#endif\n', 1),
         cmake, suite),
        ('setting not read', runtime.replace('"home-flush", 1 );', '"home-flush", 0 );', 1), cmake, suite),
        ('not stopped on the way to the launcher',
         runtime.replace('    wine_nx_home_flush_stop( "the program ended" );\n', '', 1), cmake, suite),
        ('stopped after the flusher', runtime.replace('    wine_nx_home_flush_stop( "the program ended" );\n', '', 1).replace(
            '    stop_log_flusher();\n#ifdef WINE_NX_SWAP_POC',
            '    stop_log_flusher();\n    wine_nx_home_flush_stop( "the program ended" );\n#ifdef WINE_NX_SWAP_POC', 1),
         cmake, suite),
        ('not stopped when leaving', runtime.replace('    wine_nx_home_flush_stop( "leaving" );\n', '', 1), cmake, suite),
        ('quitting not said', runtime.replace('    wine_nx_home_flush_quitting();\n', '', 1), cmake, suite),
        ('outside the build', runtime, cmake.replace('    source/home_flush.c\n', '', 1), suite),
        ('outside the suite', runtime, cmake, suite.replace('tests/check_home_flush.py', 'tests/check_none.py'))):
    assert (text, build, tests) != (runtime, cmake, suite), f'mutant did not apply: {name}'
    assert not text_checks(text, build, tests), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

print('check_home_flush: passed')
