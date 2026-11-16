#!/usr/bin/env python3
"""Dialog boxes no one sees, behind the game's OpenGL or Vulkan surface, that
only say something are answered with their one button
(horizon-wine/source/dialog_answer.h, used by nx_answer_hidden_dialog in
dlls/win32u/winnx_drv.c): The Forest stood on a black screen behind its Steam
emulator's "Missing interface" box, one OK. dialog_lone_button runs on the
host over a message box, The Forest's box, its configuration dialog and
others; each of a few mutants must fail. winnx_drv.c must answer only with a
surface on the screen, unless dialog-ok=0, by clicking the button it found,
and log it; the setting must be read and kept.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'horizon-wine/source/dialog_answer.h').read_text()
driver = (root / 'dlls/win32u/winnx_drv.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
settings = (root / 'horizon-wine/source/launcher_settings.h').read_text()
work = Path(tempfile.mkdtemp(prefix='dialog-answer-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

answer = driver[driver.index('static void nx_answer_hidden_dialog( HWND hwnd )'):]
answer = answer[:answer.index('\n}\n')]
assert answer.index('wine_nx_screen_has_surface()') < answer.index('NtUserPostMessage')
assert 'if (&wine_nx_dialog_answer && !wine_nx_dialog_answer) return;' in answer
assert 'if (get_window_long( hwnd, GWL_STYLE ) & WS_CHILD) return;' in answer
assert 'get_class_long( hwnd, GCW_ATOM, FALSE ) != 32770' in answer
assert 'dialog_lone_button( kinds, styles, count )' in answer
# A C runtime's error box, OK and Cancel, is answered with OK only when it has
# no lone button, and its log line says so.
assert answer.index('dialog_lone_button( kinds, styles, count )') < \
    answer.index('dialog_crt_error_ok( title, kinds, styles, ids, count )')
assert 'a C runtime error that ends the program' in answer
assert 'NtUserPostMessage( hwnd, WM_COMMAND, MAKEWPARAM( id, BN_CLICKED ), (LPARAM)button );' in answer
assert '[DIALOG] answered by the runtime' in answer
assert '''    if (swp_flags & SWP_SHOWWINDOW)
    {
        nx_note_dialog( hwnd );
        nx_answer_hidden_dialog( hwnd );
    }''' in driver
assert 'int wine_nx_dialog_answer = 1;' in runtime
assert 'wine_nx_dialog_answer = settings.dialog_ok;' in runtime
assert 'settings->dialog_ok = launcher_setting_state( kv, "dialog-ok" ) != 0;' in settings
assert 'launcher_kv_set( kv, "dialog-ok", settings->dialog_ok ? NULL : "0" )' in settings

test = r'''
#include <assert.h>
#include <stdio.h>
#include "dialog_answer.h"
#define S DIALOG_CHILD_STATIC
#define B DIALOG_CHILD_BUTTON
#define O DIALOG_CHILD_OTHER
#define V DIALOG_WS_VISIBLE
#define N(a) (int)(sizeof(a) / sizeof(a[0]))
int main(void)
{
    /* MessageBox(MB_OK | MB_ICONERROR): icon, text, OK (BS_DEFPUSHBUTTON). */
    int box[] = { S, S, B };
    unsigned int box_styles[] = { V | 3, V, V | 1 };
    /* The Forest's "Missing interface": text and OK, with MessageBox's hidden
     * buttons of the other kinds it did not ask for. */
    int forest[] = { B, B, B, S };
    unsigned int forest_styles[] = { V | 1, 0, 0, V };
    /* OK and Cancel; Yes and No; a configuration dialog with a list. */
    int two[] = { S, B, B };
    unsigned int two_styles[] = { V, V | 1, V };
    int config[] = { O, B, B, S };
    unsigned int config_styles[] = { V, V | 1, V, V };
    /* OK with "Do not show again"; OK and a radio button; an edit field. */
    int check[] = { S, B, B };
    unsigned int check_styles[] = { V, V | 1, V | 3 };
    int radio[] = { B, B };
    unsigned int radio_styles[] = { V, V | 9 };
    int edit[] = { O, B };
    unsigned int edit_styles[] = { V, V | 1 };
    /* A frame around the text; an owner-drawn button; no button at all. */
    int framed[] = { B, S, B };
    unsigned int framed_styles[] = { V | 7, V, V };
    int drawn[] = { B };
    unsigned int drawn_styles[] = { V | 11 };
    int none[] = { S };
    unsigned int none_styles[] = { V };

    assert( dialog_lone_button( box, box_styles, N(box) ) == 2 );
    assert( dialog_lone_button( forest, forest_styles, N(forest) ) == 0 );
    assert( dialog_lone_button( two, two_styles, N(two) ) == -1 );
    assert( dialog_lone_button( config, config_styles, N(config) ) == -1 );
    assert( dialog_lone_button( check, check_styles, N(check) ) == -1 );
    assert( dialog_lone_button( radio, radio_styles, N(radio) ) == -1 );
    assert( dialog_lone_button( edit, edit_styles, N(edit) ) == -1 );
    assert( dialog_lone_button( framed, framed_styles, N(framed) ) == 2 );
    assert( dialog_lone_button( drawn, drawn_styles, N(drawn) ) == -1 );
    assert( dialog_lone_button( none, none_styles, N(none) ) == -1 );
    assert( dialog_lone_button( none, none_styles, 0 ) == -1 );
    /* A check box is a choice, not a button to press. */
    assert( dialog_lone_button( check + 1, check_styles + 1, 1 ) == 0 );
    assert( dialog_lone_button( check + 2, check_styles + 2, 1 ) == -1 );
    /* DmC's box: "Wine C++ Runtime Library", text, OK (id 1) and Cancel (id 2);
     * Microsoft's title; OK hidden; another title; no OK id; a check box id 1. */
    int crt[] = { S, B, B };
    unsigned int crt_styles[] = { V, V | 1, V };
    int crt_ids[] = { -1, 1, 2 };
    int crt_hidden_ids[] = { -1, 3, 1 };
    unsigned int crt_hidden_styles[] = { V, V | 1, 0 };
    unsigned int crt_check_styles[] = { V, V | 3, V };
    int crt_no_ok[] = { -1, 6, 7 };
    assert( dialog_crt_error_ok( "Wine C++ Runtime Library", crt, crt_styles, crt_ids, N(crt) ) == 1 );
    assert( dialog_crt_error_ok( "Microsoft Visual C++ Runtime Library", crt, crt_styles, crt_ids, N(crt) ) == 1 );
    assert( dialog_crt_error_ok( "Wine C++ Runtime Library", crt, crt_hidden_styles, crt_hidden_ids, N(crt) ) == -1 );
    assert( dialog_crt_error_ok( "Message", crt, crt_styles, crt_ids, N(crt) ) == -1 );
    assert( dialog_crt_error_ok( "C++ Runtime Library notes", crt, crt_styles, crt_ids, N(crt) ) == -1 );
    assert( dialog_crt_error_ok( "Wine C++ Runtime Library", crt, crt_styles, crt_no_ok, N(crt) ) == -1 );
    assert( dialog_crt_error_ok( "Wine C++ Runtime Library", crt, crt_check_styles, crt_ids, N(crt) ) == -1 );
    assert( dialog_crt_error_ok( NULL, crt, crt_styles, crt_ids, N(crt) ) == -1 );
    assert( dialog_crt_error_ok( "Library", crt, crt_styles, crt_ids, N(crt) ) == -1 );
    puts( "Hidden dialog boxes: one push button answered, a C runtime error with OK; "
          "choices, input and other controls left to wait passed" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'dialog_answer.h').write_text(text)
    (tree / 'test.c').write_text(test)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            f'-I{tree}', str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr

mutants = {
    'hidden children counted': ('if (!(styles[i] & DIALOG_WS_VISIBLE) || kinds[i] == DIALOG_CHILD_STATIC) continue;',
                                'if (kinds[i] == DIALOG_CHILD_STATIC) continue;'),
    'other controls ignored': ('        if (kinds[i] != DIALOG_CHILD_BUTTON) return -1;\n',
                               '        if (kinds[i] != DIALOG_CHILD_BUTTON) continue;\n'),
    'two buttons answered': ('if (type > 1 || lone >= 0) return -1;', 'if (type > 1) return -1;'),
    'check boxes taken for buttons': ('if (type > 1 || lone >= 0) return -1;', 'if (type > 3 || lone >= 0) return -1;'),
    'frames refused': ('        if (type == 7) continue;  /* BS_GROUPBOX, a frame */\n', ''),
    'the last button pressed': ('        lone = i;\n', '        lone = count - 1;\n'),
    'any long title a C runtime': ('if (title_length < length || strcmp( title + title_length - length, crt )) return -1;',
                                   'if (title_length < length) return -1;'),
    'Cancel pressed': ('ids[i] == DIALOG_IDOK)', 'ids[i] != DIALOG_IDOK)'),
    'hidden OK pressed': ('kinds[i] == DIALOG_CHILD_BUTTON && (styles[i] & DIALOG_WS_VISIBLE) &&',
                          'kinds[i] == DIALOG_CHILD_BUTTON &&'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Hidden dialog check passed; scratch in {work}')
