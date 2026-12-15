#!/usr/bin/env python3
"""A critical section's wait looked at while it lasts (cs-wait-slices).

DmC paused 5 s at a time: a thread waited for a critical section
whose flag was given while no alert reached it, and Wine's ntdll took the
flag only when its first 5 s ran out. The unix side
(dlls/ntdll/unix/sync.c, NtWaitForAlertByThreadId, and its header
horizon_cs_wait.h) finds such a wait's entry on the waiter's stack, sleeps
in slices of 50 ms, returns as a spurious wake once the flag was given, and
says a [CSWAIT] line, as it does for a section's wait that timed out.

On the host (tests/cs_wait.c): the header alone on a 32-bit and a 64-bit
guest's memory, then Wine's own critical sections and RtlWaitOnAddress
(dlls/ntdll/sync.c) over the unix side's alerts cut from the tree, an alert
or a wake lost on purpose: taken at once with the look, after Wine's 5 s and
its ERR without it, nothing said when nothing is lost, four threads through
lost alerts. The runtime's switch and line are checked in its source. Then
each of the mutants must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
paths = {
    'header': root / 'dlls/ntdll/unix/horizon_cs_wait.h',
    'unix': root / 'dlls/ntdll/unix/sync.c',
    'pe': root / 'dlls/ntdll/sync.c',
    'runtime': root / 'horizon-wine/source/runtime.c',
    'private': root / 'dlls/ntdll/unix/horizon_private.h',
}
sources = {name: path.read_text() for name, path in paths.items()}
harness = (root / 'horizon-wine/tests/cs_wait.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or shutil.which('gcc') or 'cc'
work = Path(tempfile.mkdtemp(prefix='cs-wait-', dir=os.environ.get('TMPDIR')))


def function(name, text):
    match = re.search(r'^(?!\s)[^\n;{}=]*\b' + re.escape(name) + r'\(', text, re.M)
    assert match, name
    end = text.index('{', match.end()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[match.start():end] + '\n'


def span(text, start_marker, end_marker):
    """From start_marker to the end of the line end_marker begins after it."""
    start = text.index(start_marker)
    end = text.index(end_marker, start) + len(end_marker)
    return text[start:end] + '\n'


def cuts(src):
    pe = src['pe']
    out = ['/* dlls/ntdll/sync.c */']
    out.append(span(pe, 'static void *no_debug_info_marker', function('wait_semaphore', pe).rstrip()))
    for name in ('RtlpWaitForCriticalSection', 'RtlpUnWaitCriticalSection', 'RtlEnterCriticalSection',
                 'RtlTryEnterCriticalSection', 'RtlLeaveCriticalSection'):
        out.append(function(name, pe))
    out.append(span(pe, 'struct futex_entry\n{', function('RtlWakeAddressSingle', pe).rstrip()))
    text = '\n'.join(out)
    # The alerts and the critical sections' wakes go through the hooks.
    assert text.count('if (tid) NtAlertThreadByThreadId( (HANDLE)(DWORD_PTR)tid );') == 1
    text = text.replace('if (tid) NtAlertThreadByThreadId(', 'if (tid) alert_hook(')
    assert text.count('        RtlWakeAddressSingle( lock );') == 1
    text = text.replace('        RtlWakeAddressSingle( lock );', '        wake_hook( lock );')

    unix = src['unix']
    glue = span(unix, '#ifdef __SWITCH__\n/* A critical section\'s wait, looked at while it lasts',
                '\n#endif\n')
    assert glue.count('#include "horizon_cs_wait.h"') == 1
    glue = glue.replace('#include "horizon_cs_wait.h"', src['header'])
    timeouts = span(unix, '#if defined(USE_FUTEX) || defined(HAVE_KQUEUE)\nstatic LONGLONG get_absolute_timeout',
                    '\n#endif\n')
    address_wait = span(unix, "#ifdef __SWITCH__\n/* RtlWaitOnAddress keeps its wait's entry", '\n#endif\n')
    return '\n'.join([text, '/* dlls/ntdll/unix/sync.c */', glue, function('NtAlertThreadByThreadId', unix),
                      timeouts, address_wait, function('NtWaitForAlertByThreadId', unix)])


def source_checks(src):
    runtime, unix, private = src['runtime'], src['unix'], src['private']
    checks = {
        'runtime: on by default': 'static int runtime_cs_wait_slices = 1;' in runtime and
                                  runtime.count('        runtime_cs_wait_slices = 1;\n') == 1,
        'runtime: the game\'s key':
            'if (launcher_kv_get( &kv, "cs-wait-slices", value, sizeof(value) ))\n'
            '                    runtime_cs_wait_slices = strcmp( value, "0" ) && strcasecmp( value, "off" );' in runtime,
        'runtime: given to ntdll, then said':
            runtime.count('    horizon_cs_wait_slices = runtime_cs_wait_slices;\n') == 1 and
            runtime.index('    horizon_cs_wait_slices = runtime_cs_wait_slices;\n') <
            runtime.index('"[INIT] a critical section\'s wait (cs-wait-slices): %s"'),
        'ntdll: the switch declared': 'extern int horizon_cs_wait_slices;' in private and
                                      '\nint horizon_cs_wait_slices;\n' in unix,
        'ntdll: off until the runtime says': not re.search(r'\nint horizon_cs_wait_slices\s*=\s*1', unix),
        'ntdll: every alert counted':
            '        __atomic_add_fetch( horizon_cs_wait_alert_count( tid ), 1, __ATOMIC_RELAXED );' in
            function('NtAlertThreadByThreadId', unix),
    }
    return [name for name, ok in checks.items() if not ok]


def build_and_run(src, tag, quiet=False):
    bad = source_checks(src)
    if bad:
        if not quiet:
            print('source check failed:', ', '.join(bad))
        return False, 'source: ' + ', '.join(bad)
    folder = work / tag
    folder.mkdir()
    (folder / 'cs_wait_cuts.c').write_text(cuts(src))
    (folder / 'cs_wait.c').write_text(harness)
    exe = folder / 'cs_wait'
    build = subprocess.run([cc, '-std=gnu11', '-O1', '-g', '-pthread', '-Wall', '-Wno-unused-function',
                            '-Wno-unused-variable', '-Werror=implicit-function-declaration',
                            '-I', str(folder), '-I', str(root / 'include'), str(folder / 'cs_wait.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    if build.returncode:
        if not quiet:
            print(build.stdout + build.stderr)
        return False, 'build failed'
    try:
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=180)
    except subprocess.TimeoutExpired:
        return False, 'timed out'
    if not quiet:
        print(run.stdout + run.stderr)
    return run.returncode == 0 and 'all ok' in run.stdout, (run.stdout + run.stderr).strip().splitlines()[-1:]


ok, why = build_and_run(sources, 'tree')
if not ok:
    raise SystemExit(f'FAIL: {why}')
print('tree: pass')

mutants = {
    'no slices': ('header', 'return look->on && left > HORIZON_CS_WAIT_SLICE_NS / 100 ? HORIZON_CS_WAIT_SLICE_NS / 100 : left;',
                  'return left;'),
    'given on any flag': ('unix', '    if (state.flag != 1) return 0;\n', ''),
    'switch ignored': ('unix', 'look->on = look->found && __atomic_load_n( &horizon_cs_wait_slices, __ATOMIC_RELAXED );',
                       'look->on = look->found;'),
    'not looked for at the start': ('unix', '    horizon_cs_wait_find( &horizon_cs_wait_memory, look );\n    look->on =',
                                    '    look->on ='),
    'slice end not looked at': ('unix', 'if (horizon_cs_wait_given( &look )) return_wait( STATUS_ALERTED );', '(void)0;'),
    'timed out unsaid': ('unix', '                horizon_cs_wait_timed_out( &look );\n', ''),
    'alerts not counted': ('unix', '        __atomic_add_fetch( horizon_cs_wait_alert_count( tid ), 1, __ATOMIC_RELAXED );\n', ''),
    'one link': ('header', '    if (!mem->readable( prev, pointer ) || horizon_cs_wait_word( mem, prev, pointer ) != entry) return 0;\n', ''),
    'any thread': ('header', '    if (mem->read32( entry + 3 * pointer ) != tid) return 0;\n', ''),
    'a handle taken for a flag': ('header', 'if (value > 1 ||', 'if (value > 2 ||'),
    'no waiter counted': ('header', '    if ((int32_t)mem->read32( section + pointer ) < 0) return 0;\n', ''),
    'off by default': ('runtime', 'static int runtime_cs_wait_slices = 1;', 'static int runtime_cs_wait_slices = 0;'),
    'key not read': ('runtime', 'launcher_kv_get( &kv, "cs-wait-slices"', 'launcher_kv_get( &kv, "cs-wait-slice"'),
}
failed = []
for index, (name, (which, old, new)) in enumerate(mutants.items()):
    src = dict(sources)
    assert src[which].count(old) == 1, (name, old)
    src[which] = src[which].replace(old, new)
    ok, why = build_and_run(src, f'm{index}', quiet=True)
    if ok:
        failed.append(name)
        print(f'mutant passes: {name}')
    else:
        print(f'mutant fails: {name} ({why})')
shutil.rmtree(work, ignore_errors=True)
if failed:
    raise SystemExit('FAIL: mutants passed: ' + ', '.join(failed))
print('PASS')
