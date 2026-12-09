#!/usr/bin/env python3
"""Cut user32's DPI awareness functions out of dlls/user32/sysparams.c and
win32u's process context setter and getter out of dlls/win32u/sysparams.c,
and run them on the host (tests/user32_dpi_cache.c): a thread without a
context of its own asks win32u for the process's once, not before every
GetClientRect; a set by SetProcessDpiAwarenessContext or SetProcessDPIAware
is seen at once; a refused one changes nothing; an answer asked before a set
is never kept after it; threads that meet ask once between them.

The sources say why keeping it is right: win32u writes the process's context
in one place, an InterlockedCompareExchange from 0; its own setter runs in
NtUserInitializeClientPfnArrays, before user32's SYSPARAMS_Init; and every
setter in user32 goes through the one that forgets the kept value. Then each
of a few mutants must fail."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
user32 = (root / 'dlls/user32/sysparams.c').read_text()
user32_win = (root / 'dlls/user32/win.c').read_text()
user32_main = (root / 'dlls/user32/user_main.c').read_text()
user32_winproc = (root / 'dlls/user32/winproc.c').read_text()
win32u = (root / 'dlls/win32u/sysparams.c').read_text()
win32u_class = (root / 'dlls/win32u/class.c').read_text()
ntuser = (root / 'include/ntuser.h').read_text()
test = (root / 'horizon-wine/tests/user32_dpi_cache.c').read_text()


def function(text, head):
    start = text.index(head)
    return text[start:text.index('\n}\n', start) + 3]


def user32_cut(text):
    parts = [function(text, 'static UINT get_ntuser_dpi_context( DPI_AWARENESS_CONTEXT context )'),
             function(text, 'static BOOL is_valid_dpi_awareness_context( UINT context, UINT dpi )')]
    start = text.index('static RTL_SRWLOCK process_dpi_lock = RTL_SRWLOCK_INIT;')
    end = text.index('\n}\n', text.index('static BOOL set_process_dpi_awareness_context( UINT context )')) + 3
    parts.append(text[start:end])
    for head in ('UINT set_thread_dpi_awareness_context( UINT context )',
                 'BOOL WINAPI SetProcessDpiAwarenessContext( DPI_AWARENESS_CONTEXT context )',
                 'BOOL WINAPI SetProcessDPIAware(void)',
                 'DPI_AWARENESS_CONTEXT WINAPI GetThreadDpiAwarenessContext(void)',
                 'DPI_AWARENESS_CONTEXT WINAPI SetThreadDpiAwarenessContext( DPI_AWARENESS_CONTEXT context )'):
        parts.append(function(text, head))
    return '\n'.join(parts)


def win32u_cut(text):
    parts = ['static LONG dpi_context;\n',
             function(text, 'static BOOL is_valid_dpi_awareness_context( UINT context, UINT dpi )'),
             function(text, 'BOOL WINAPI NtUserSetProcessDpiAwarenessContext( ULONG context, ULONG unknown )'),
             function(text, 'ULONG WINAPI NtUserGetProcessDpiAwarenessContext( HANDLE process )')]
    cut = '\n'.join(parts)
    for name in ('is_valid_dpi_awareness_context', 'NtUserSetProcessDpiAwarenessContext',
                 'NtUserGetProcessDpiAwarenessContext', 'dpi_context'):
        cut = re.sub(r'\b' + name + r'\b', 'win32u_' + name, cut)
    return cut


def defines(text):
    start = text.index('#define MAKE_NTUSER_DPI_CONTEXT(')
    end = text.index('\n', text.index('#define NTUSER_DPI_PER_UNAWARE_GDISCALED'))
    return text[start:end + 1]


def source_checks():
    # win32u: the process's context is written in one place, once, from 0...
    assert win32u.count('static LONG dpi_context; /* process DPI awareness context */\n') == 1
    writes = [m.start() for m in re.finditer(r'&dpi_context\b', win32u)]
    assert len(writes) == 3
    assert win32u.count('InterlockedCompareExchange( &dpi_context, context, 0 )') == 1
    assert win32u.count('ReadNoFence( &dpi_context )') == 2
    # ...its own setter runs from sysparams_init, in init_user, once, from
    # NtUserInitializeClientPfnArrays...
    setters = [m.start() for m in re.finditer(r'NtUserSetProcessDpiAwarenessContext\(', win32u)]
    init = function(win32u, 'void sysparams_init(void)')
    assert len(setters) == 3 and win32u.count('NtUserSetProcessDpiAwarenessContext( NTUSER_DPI_', 0) == 2
    assert init.count('NtUserSetProcessDpiAwarenessContext(') == 2
    assert 'sysparams_init();' in function(win32u_class, 'static void init_user(void)')
    assert 'pthread_once( &init_once, init_user );' in \
        function(win32u_class, 'NTSTATUS WINAPI NtUserInitializeClientPfnArrays(')
    # ...which user32 calls before it reads or sets the process's context.
    attach = function(user32_main, 'static BOOL process_attach(void)')
    assert attach.index('winproc_init();') < attach.index('SYSPARAMS_Init();')
    assert 'NtUserInitializeClientPfnArrays( ptr_A, ptr_W, ptr_workers, user32_module );' in \
        function(user32_winproc, 'void winproc_init(void)')
    # user32: one setter and one asker of the process's context for itself, and
    # GetClientRect and GetWindowRect take the thread's through the kept one.
    assert user32.count('NtUserSetProcessDpiAwarenessContext(') == 1
    assert 'ret = NtUserSetProcessDpiAwarenessContext( context, 0 );' in \
        function(user32, 'static BOOL set_process_dpi_awareness_context( UINT context )')
    assert user32.count('NtUserGetProcessDpiAwarenessContext( GetCurrentProcess() )') == 1
    assert 'NtUserGetProcessDpiAwarenessContext( GetCurrentProcess() )' in \
        function(user32, 'static UINT get_process_dpi_awareness_context(void)')
    for other in sorted((root / 'dlls/user32').glob('*.c')):
        if other.name != 'sysparams.c':
            assert 'NtUserSetProcessDpiAwarenessContext' not in other.read_text(), other.name
    for head in ('BOOL WINAPI GetClientRect( HWND hwnd, RECT *rect )',
                 'BOOL WINAPI GetWindowRect( HWND hwnd, RECT *rect )'):
        assert 'NTUSER_DPI_CONTEXT_GET_DPI( (UINT_PTR)GetThreadDpiAwarenessContext() );' in function(user32_win, head)


work = Path(tempfile.mkdtemp(prefix='user32-dpi-'))
cc = os.environ.get('CC', 'cc')
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-pthread',
         '-fsanitize=address,undefined', '-fno-sanitize-recover=all']


def run(name, user32_text):
    tree = work / name
    tree.mkdir()
    (tree / 'user32_cut.c').write_text(user32_cut(user32_text))
    (tree / 'win32u_cut.c').write_text(win32u_cut(win32u))
    (tree / 'test.c').write_text(test.replace('NTUSER_DPI_DEFINES\n', defines(ntuser)))
    build = subprocess.run([cc, *flags, str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if build.returncode:
        return 'build', build.stdout + build.stderr
    ran = subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60,
                         env=dict(os.environ, UBSAN_OPTIONS='halt_on_error=1'))
    return ran.returncode, ran.stdout + ran.stderr


source_checks()
rc, out = run('original', user32)
sys.stdout.write(out)
if rc != 0:
    sys.exit(f'FAIL: the user32 DPI cache test does not pass ({rc})')

mutants = {
    'asked before every call': ('    return ULongToHandle( get_process_dpi_awareness_context() );',
                                '    return ULongToHandle( NtUserGetProcessDpiAwarenessContext( GetCurrentProcess() ) );'),
    'a set not forgotten': ('    ret = NtUserSetProcessDpiAwarenessContext( context, 0 );\n'
                            '    WriteRelease( &process_dpi_context, 0 );\n',
                            '    ret = NtUserSetProcessDpiAwarenessContext( context, 0 );\n'),
    'SetProcessDpiAwarenessContext past the kept value': (
        '    return set_process_dpi_awareness_context( value );',
        '    return NtUserSetProcessDpiAwarenessContext( value, 0 );'),
    'SetProcessDPIAware past the kept value': ('    set_process_dpi_awareness_context( NTUSER_DPI_SYSTEM_AWARE );',
                                              '    NtUserSetProcessDpiAwarenessContext( NTUSER_DPI_SYSTEM_AWARE, 0 );'),
    'a set outside the lock': (
        '    RtlAcquireSRWLockExclusive( &process_dpi_lock );\n    ret = NtUserSetProcessDpiAwarenessContext( context, 0 );\n'
        '    WriteRelease( &process_dpi_context, 0 );\n    RtlReleaseSRWLockExclusive( &process_dpi_lock );\n',
        '    ret = NtUserSetProcessDpiAwarenessContext( context, 0 );\n    WriteRelease( &process_dpi_context, 0 );\n'),
    'asked again under the lock': ('    if (!(context = process_dpi_context))\n', '    if (1)\n'),
    'SetThreadDpiAwarenessContext asks every time': (
        'prev = get_process_dpi_awareness_context() | NTUSER_DPI_CONTEXT_FLAG_PROCESS;',
        'prev = NtUserGetProcessDpiAwarenessContext( GetCurrentProcess() ) | NTUSER_DPI_CONTEXT_FLAG_PROCESS;'),
    "the thread's own context not first": ('    if (info->dpi_context) return ULongToHandle( info->dpi_context );\n',
                                           '    if (0 && info->dpi_context) return ULongToHandle( info->dpi_context );\n'),
}
caught = 0
for name, (old, new) in mutants.items():
    assert user32.count(old) == 1, name
    rc, out = run(re.sub(r'\W+', '-', name).strip('-'), user32.replace(old, new))
    if rc == 'build':
        sys.exit(f'FAIL: mutant "{name}" does not build:\n{out}')
    if rc == 0:
        print(f'MISSED: mutant "{name}" passes the test')
    else:
        caught += 1
        print(f'caught: {name}')
print(f'mutants caught: {caught} of {len(mutants)}')
if caught != len(mutants):
    sys.exit('FAIL: a mutant passed')
print(f'PASS user32 DPI cache (scratch: {work})')
