#!/usr/bin/env python3
"""The runtime's maximized start and windows that cannot be resized
(dlls/win32u/window.c, nx_startup_show_cmd).

The runtime starts every program with SW_SHOWMAXIMIZED, and the first showing
of a popup with a caption takes it. An SDL 3 window without a border and
without resizing (Mewgenics: STYLE_BORDERLESS_WINDOWED, 480x360) stays its
size when maximized and SDL 3 then refuses to resize it, so it never reaches
the screen's size. Built on the host from window.c: such a window is shown as
the program asked; a resizable one, an overlapped one and any start that is
not a maximize keep the startup command. The use in show_window is checked
in the source. Each mutant must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
window_c = (root / 'dlls/win32u/window.c').read_text()
work = Path(tempfile.mkdtemp(prefix='startup-show-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

TEST = r'''
#include <assert.h>
#include <stdio.h>
typedef int INT;
typedef unsigned int DWORD;
#define WS_POPUP         0x80000000u
#define WS_CAPTION       0x00C00000u
#define WS_SYSMENU       0x00080000u
#define WS_THICKFRAME    0x00040000u
#define WS_MINIMIZEBOX   0x00020000u
#define WS_MAXIMIZEBOX   0x00010000u
#define WS_CLIPSIBLINGS  0x04000000u
#define WS_CLIPCHILDREN  0x02000000u
#define WS_OVERLAPPEDWINDOW 0x00CF0000u
#define SW_SHOWNORMAL 1
#define SW_SHOWMAXIMIZED 3
#define SW_MAXIMIZE 3
#define SW_SHOW 5
#define SW_SHOWDEFAULT 10
%(function)s
int main( void )
{
    /* SDL 3's window without a border: Mewgenics' 0x86ca0000. */
    DWORD sdl_borderless = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;

    assert( sdl_borderless == 0x86ca0000u );
    assert( nx_startup_show_cmd( sdl_borderless, SW_SHOWMAXIMIZED, SW_SHOW ) == SW_SHOW );
    assert( nx_startup_show_cmd( sdl_borderless, SW_SHOWMAXIMIZED, SW_SHOWDEFAULT ) == SW_SHOWDEFAULT );
    /* Resizable: maximized, it fills the screen. */
    assert( nx_startup_show_cmd( sdl_borderless | WS_THICKFRAME | WS_MAXIMIZEBOX, SW_SHOWMAXIMIZED, SW_SHOW ) ==
            SW_SHOWMAXIMIZED );
    assert( nx_startup_show_cmd( sdl_borderless | WS_MAXIMIZEBOX, SW_SHOWMAXIMIZED, SW_SHOW ) == SW_SHOWMAXIMIZED );
    assert( nx_startup_show_cmd( sdl_borderless | WS_THICKFRAME, SW_SHOWMAXIMIZED, SW_SHOW ) == SW_SHOWMAXIMIZED );
    /* An ordinary window keeps the maximized start. */
    assert( nx_startup_show_cmd( WS_OVERLAPPEDWINDOW, SW_SHOWMAXIMIZED, SW_SHOW ) == SW_SHOWMAXIMIZED );
    assert( nx_startup_show_cmd( WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX), SW_SHOWMAXIMIZED,
                                 SW_SHOW ) == SW_SHOWMAXIMIZED );
    /* A start that is no maximize is used as before. */
    assert( nx_startup_show_cmd( sdl_borderless, SW_SHOWNORMAL, SW_SHOW ) == SW_SHOWNORMAL );
    puts( "startup show: a window that cannot be resized is not maximized at start, others are passed" );
    return 0;
}
'''


def function(text):
    match = re.search(r'^static INT nx_startup_show_cmd\( DWORD style, INT startup_cmd, INT cmd \)\n\{\n.*?^\}\n',
                      text, re.S | re.M)
    return match.group(0) if match else None


def used(text):
    return ('            cmd = nx_startup_show_cmd( style, startup_show_window, cmd );\n' in text and
            text.find('static INT nx_startup_show_cmd(') < text.find('static BOOL show_window( HWND hwnd, INT cmd )'))


def run(name, text):
    body = function(text)
    if not body:
        return False
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(TEST % {'function': body})
    if subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function', str(tree / 'test.c'),
                       '-o', str(tree / 'test')], capture_output=True).returncode:
        return False
    result = subprocess.run([str(tree / 'test')], capture_output=True, text=True)
    print(result.stdout, end='') if name == 'original' else None
    return result.returncode == 0


assert run('original', window_c), 'nx_startup_show_cmd fails its checks'
assert used(window_c), 'show_window does not use nx_startup_show_cmd'
print('window.c: show_window takes the startup command through it passed')

mutants = {
    'maximized all the same': ('        return cmd;\n    return startup_cmd;', '        return startup_cmd;\n    return startup_cmd;'),
    'resizable ones too': ('        !(style & (WS_THICKFRAME | WS_MAXIMIZEBOX)) &&\n', ''),
    'maximize box ignored': ('!(style & (WS_THICKFRAME | WS_MAXIMIZEBOX))', '!(style & WS_THICKFRAME)'),
    'overlapped ones too': ('    if ((style & (WS_POPUP | WS_CAPTION)) == (WS_POPUP | WS_CAPTION) &&\n', '    if (\n'),
    'any start dropped': ('        (startup_cmd == SW_SHOWMAXIMIZED || startup_cmd == SW_MAXIMIZE))', '        1)'),
    'not used': ('            cmd = nx_startup_show_cmd( style, startup_show_window, cmd );\n',
                 '            cmd = startup_show_window;\n'),
}
for name, (old, new) in mutants.items():
    assert window_c.count(old) == 1, name
    text = window_c.replace(old, new)
    assert not (run(name.replace(' ', '-'), text) and used(text)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'startup show check passed; scratch in {work}')
