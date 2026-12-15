#!/usr/bin/env python3
"""WM_SHOWWINDOW for the main window that show_window maximizes for the screen
(dlls/win32u/window.c: nx_show_sends_message and its use in show_window; the
switch show-message-on-maximize in runtime.c).

show_window turns SW_SHOW, SW_SHOWNORMAL and SW_SHOWDEFAULT of an ownerless
overlapped window into SW_SHOWMAXIMIZED, and Wine sends no WM_SHOWWINDOW for
SW_SHOWMAXIMIZED nor once the state changed, so a game that makes or shows its
drawing window in WM_SHOWWINDOW stayed black (Carafe 0208). Built on the host
from window.c: with the switch off, the promoted show gets no message (as up
to before); on, it gets the one its own command would; without promotion the
answer is Wine's condition for every command, visibility and state change; a
window already shown gets none. The use in show_window and the switch are
checked in the source. Each mutant must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
window_c0 = (root / 'dlls/win32u/window.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(errors='surrogateescape')


def function(source, head):
    start = source.index(head)
    brace = source.index('{', start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


TEST = r'''
#include <assert.h>
#include <stdio.h>
typedef int INT, BOOL;
typedef unsigned int UINT;
#define TRUE 1
#define FALSE 0
#define SW_HIDE 0
#define SW_SHOWNORMAL 1
#define SW_SHOWMAXIMIZED 3
#define SW_SHOW 5
#define SW_SHOWNA 8
#define SW_SHOWDEFAULT 10
#define SWP_STATECHANGED 0x8000
#define SWP_SHOWWINDOW 0x0040
int wine_nx_maximized_show_message = 1;
%(function)s
static BOOL wine( BOOL show_flag, BOOL was_visible, INT cmd, UINT swp )
{
    return (show_flag != was_visible || cmd == SW_SHOWNA) && cmd != SW_SHOWMAXIMIZED && !(swp & SWP_STATECHANGED);
}
int main( void )
{
    static const UINT swps[] = { 0, SWP_SHOWWINDOW, SWP_STATECHANGED | SWP_SHOWWINDOW };
    INT cmd;
    int s, v, w, sw;

    /* SW_SHOW of a hidden main window, maximized for the screen: its state changes. */
    wine_nx_maximized_show_message = 0;
    assert( !nx_show_sends_message( TRUE, FALSE, SW_SHOWMAXIMIZED, SWP_STATECHANGED | SWP_SHOWWINDOW, TRUE ) );
    wine_nx_maximized_show_message = 1;
    assert( nx_show_sends_message( TRUE, FALSE, SW_SHOWMAXIMIZED, SWP_STATECHANGED | SWP_SHOWWINDOW, TRUE ) );
    assert( nx_show_sends_message( TRUE, FALSE, SW_SHOWMAXIMIZED, 0, TRUE ) );
    /* Already shown: none, as for SW_SHOW of a visible window. */
    assert( !nx_show_sends_message( TRUE, TRUE, SW_SHOWMAXIMIZED, SWP_STATECHANGED, TRUE ) );
    /* Not promoted: Wine's answer, whatever the switch. */
    for (w = 0; w < 2; w++)
    {
        wine_nx_maximized_show_message = w;
        for (s = 0; s < 2; s++) for (v = 0; v < 2; v++) for (cmd = 0; cmd <= 11; cmd++)
            for (sw = 0; sw < 3; sw++)
                assert( nx_show_sends_message( s, v, cmd, swps[sw], FALSE ) == wine( s, v, cmd, swps[sw] ) );
    }
    assert( !nx_show_sends_message( TRUE, FALSE, SW_SHOWMAXIMIZED, SWP_SHOWWINDOW, FALSE ) );
    assert( nx_show_sends_message( TRUE, FALSE, SW_SHOW, SWP_SHOWWINDOW, FALSE ) );
    assert( nx_show_sends_message( FALSE, TRUE, SW_HIDE, 0, FALSE ) );
    puts( "WM_SHOWWINDOW: all cases pass" );
    return 0;
}
'''


def build_run(name, window_c):
    code = TEST % {'function': function(window_c, 'static BOOL nx_show_sends_message(')
                   .replace('__attribute__((weak))', '')}
    src = work / f'{name}.c'
    src.write_text(code)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wno-address', '-fsanitize=address,undefined', str(src),
                            '-o', str(work / name)], capture_output=True, text=True)
    if built.returncode:
        return False, built.stderr
    ran = subprocess.run([str(work / name)], capture_output=True, text=True, timeout=60)
    return ran.returncode == 0, ran.stdout + ran.stderr


work = Path(tempfile.mkdtemp(prefix='show-message-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
try:
    passed, output = build_run('show', window_c0)
    print(output, end='')
    assert passed, output
    body = function(window_c0, 'static BOOL nx_show_sends_message(')
    mutants = [
        ('no message when promoted',
         '    if (promoted && (!&wine_nx_maximized_show_message || wine_nx_maximized_show_message)) return TRUE;\n', ''),
        ('the switch not heard', '(!&wine_nx_maximized_show_message || wine_nx_maximized_show_message)', '1'),
        ('promoted, shown or not', '    if (show_flag == was_visible && cmd != SW_SHOWNA) return FALSE;\n'
         '    if (promoted && (!&wine_nx_maximized_show_message || wine_nx_maximized_show_message)) return TRUE;\n',
         '    if (promoted && (!&wine_nx_maximized_show_message || wine_nx_maximized_show_message)) return TRUE;\n'
         '    if (show_flag == was_visible && cmd != SW_SHOWNA) return FALSE;\n'),
        ('state change ignored', '    return cmd != SW_SHOWMAXIMIZED && !(swp & SWP_STATECHANGED);',
         '    return cmd != SW_SHOWMAXIMIZED;'),
    ]
    for label, old, new in mutants:
        assert body.count(old) == 1, label
        passed, output = build_run('mutant', window_c0.replace(body, body.replace(old, new)))
        assert not passed, f'mutant passes: {label}'
        print(f'mutant fails as it should: {label}')
finally:
    shutil.rmtree(work, ignore_errors=True)

# show_window: the promotion is marked, and the message asked of the helper.
show = function(window_c0, 'static BOOL show_window(')
promote = show.index('if (nx_fullscreen && (cmd == SW_SHOW || cmd == SW_SHOWNORMAL || cmd == SW_SHOWDEFAULT))')
assert show.index('cmd = SW_SHOWMAXIMIZED;', promote) < show.index('nx_promoted = TRUE;', promote) < \
    show.index('nx_show_sends_message( show_flag, was_visible, cmd, swp, nx_promoted )') < \
    show.index('send_message( hwnd, WM_SHOWWINDOW, show_flag, 0 );')
assert show.count('nx_promoted = TRUE;') == 1
assert 'int wine_nx_maximized_show_message = 1;' in runtime
assert 'wine_nx_maximized_show_message = wine_nx_config_bool( &runtime_config, "show-message-on-maximize", 1 );' \
    in runtime
print('WM_SHOWWINDOW of the maximized main window: all cases and mutants pass')
