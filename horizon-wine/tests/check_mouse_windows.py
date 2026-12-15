#!/usr/bin/env python3
"""The window under the mouse on Horizon (dlls/ntdll/unix/horizon.c:
horizon_server_collect_windows_from_point_locked for WindowFromPoint,
horizon_server_mouse_target_from_point_locked and
horizon_server_child_window_from_point_locked for where a mouse event goes,
horizon_server_mouse_button_state for the buttons' key state; the switch
mouse-windows-wine in runtime.c).

Three faults Carafe found (0210, 0211, 0212): the desktop window has an empty
rectangle here, so WindowFromPoint, which asks for the desktop's children at a
point, always got none; a mouse event went to the top-level window's thread
even when the child window under the point is another thread's, and win32u
drops a message for another thread's window; a button let go before the game
polled it left no "pressed since" bit (0x40) for GetAsyncKeyState.

Built on the host from horizon.c over a desktop with no rectangle, a main
window of thread 10 with a child drawing window of thread 20 (and its own
child), a sibling of thread 10, and a layered transparent overlay: first the
switch off (as before: no window at any point, the event to the main
window); then the windows under a point from the desktop down, the overlay
passed over; the event to the child's thread's highest window there, the main
window elsewhere; two siblings of other threads over each other: the one on
top, first in the list (horizon_server_link_window_locked keeps siblings in
z-order, top first), and the other once raised (the list
is the z-order already); the buttons' state as Wine's set_key_state leaves
it. The mouse path of the hardware message handler is checked in the source.
Each mutant must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
horizon0 = (unix / 'horizon.c').read_text(errors='surrogateescape')
runtime = (root / 'horizon-wine/source/runtime.c').read_text(errors='surrogateescape')


def function(source, head):
    """The definition of a function, past any prototypes of it."""
    start = source.index(head)
    while source.index(';', start) < source.index('{', start):
        start = source.index(head, start + 1)
    brace = source.index('{', start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


FIXTURE = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "horizon_keyboard.h"
@DEFINES@
struct horizon_rectangle { int left, top, right, bottom; };
struct horizon_user_window
{
    unsigned int handle, parent, tid, style, ex_style;
    struct horizon_rectangle window_rect, client_rect;
    struct horizon_user_window *next;
};
static struct horizon_user_window *horizon_windows;
static int traces;
static void wine_nx_runtime_trace( const char *msg ) { traces++; printf( "%s\n", msg ); }
static struct horizon_user_window *horizon_server_find_window_locked( unsigned int handle )
{
    struct horizon_user_window *w;
    for (w = horizon_windows; w; w = w->next) if (w->handle == handle) return w;
    return NULL;
}
static void horizon_server_map_point_raw_to_virt_locked( int *x, int *y ) { *x -= 1000; *y -= 1000; }
int wine_nx_mouse_windows_wine = 1;
@FUNCTIONS@

#define V HORIZON_WS_VISIBLE
static struct horizon_user_window windows[] =
{
    /* handle parent tid style ex_style window client: rectangles in the parent's client */
    { 0x20, 0,    1,  V, 0, {0, 0, 0, 0}, {0, 0, 0, 0} },                       /* desktop, no rectangle */
    { 0x30, 0x20, 10, V, 0, {0, 0, 1280, 720}, {0, 0, 1280, 720} },             /* main window */
    { 0x40, 0x30, 20, V, 0, {100, 100, 600, 400}, {100, 100, 600, 400} },       /* drawing window, its thread */
    { 0x50, 0x40, 20, V, 0, {110, 110, 150, 150}, {110, 110, 150, 150} },       /* its child */
    { 0x60, 0x30, 10, V, 0, {700, 0, 800, 100}, {700, 0, 800, 100} },           /* a sibling of the main thread */
    { 0x70, 0x20, 10, V, HORIZON_WS_EX_LAYERED | HORIZON_WS_EX_TRANSPARENT, {0, 0, 1280, 720}, {0, 0, 1280, 720} },
    { 0x80, 0x30, 30, 0, 0, {0, 0, 1280, 720}, {0, 0, 1280, 720} },             /* hidden, another thread */
    { 0x90, 0x30, 40, V, 0, {900, 300, 1000, 400}, {900, 300, 1000, 400} },     /* over the next one */
    { 0xa0, 0x30, 50, V, 0, {950, 350, 1050, 450}, {950, 350, 1050, 450} },     /* under it */
};

static unsigned int at( int x, int y, unsigned int *handles )
{
    unsigned int count = 0;
    horizon_server_collect_windows_from_point_locked( &windows[0], x, y, handles, 16, &count );
    return count;
}

int main( void )
{
    unsigned int i, handles[16], count;
    unsigned char thread[256] = {0}, desktop[256] = {0};

    for (i = 0; i + 1 < sizeof(windows) / sizeof(windows[0]); i++) windows[i].next = &windows[i + 1];
    horizon_windows = &windows[0];

    /* As before: nothing under any point, the event to the main window. */
    wine_nx_mouse_windows_wine = 0;
    assert( at( 220, 220, handles ) == 0 );
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1220, 1220 ) == &windows[1] );
    wine_nx_mouse_windows_wine = 1;

    /* WindowFromPoint: the child's child, the child, the main window, the desktop; not the overlay. */
    count = at( 220, 220, handles );
    printf( "at 220,220:" );
    for (i = 0; i < count; i++) printf( " %x", handles[i] );
    printf( "\n" );
    assert( count == 4 && handles[0] == 0x50 && handles[1] == 0x40 && handles[2] == 0x30 && handles[3] == 0x20 );
    count = at( 750, 50, handles );
    assert( count == 3 && handles[0] == 0x60 && handles[1] == 0x30 && handles[2] == 0x20 );
    count = at( 2000, 2000, handles );   /* off the screen: the desktop alone */
    assert( count == 1 && handles[0] == 0x20 );

    /* The event, at raw points (mapped 1000 left and up). */
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1220, 1220 ) == &windows[2] );
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1150, 1150 ) == &windows[2] );
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1750, 1050 ) == &windows[1] );
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1010, 1010 ) == &windows[1] );
    assert( !horizon_server_mouse_target_from_point_locked( NULL, 1220, 1220 ) );
    assert( traces == 1 );

    /* Siblings over each other: the one on top, first in the list, then the other raised over it. */
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1960, 1360 ) == &windows[7] );
    count = at( 960, 360, handles );
    assert( count == 4 && handles[0] == 0x90 && handles[1] == 0xa0 && handles[2] == 0x30 );
    windows[6].next = &windows[8]; windows[8].next = &windows[7]; windows[7].next = NULL;
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1960, 1360 ) == &windows[8] );
    count = at( 960, 360, handles );
    assert( count == 4 && handles[0] == 0xa0 && handles[1] == 0x90 && handles[2] == 0x30 );
    assert( horizon_server_mouse_target_from_point_locked( &windows[1], 1920, 1320 ) == &windows[7] );

    /* Buttons, as Wine's set_key_state: the desktop keeps 0x40 past the release. */
    horizon_server_mouse_button_state( thread, desktop, 0x01, 1 );
    assert( desktop[1] == 0xc1 && thread[1] == 0x81 );
    horizon_server_mouse_button_state( thread, desktop, 0x01, 0 );
    assert( desktop[1] == 0x41 && thread[1] == 0x01 );
    horizon_server_mouse_button_state( NULL, desktop, 0x01, 1 );
    assert( desktop[1] == 0xc0 && thread[1] == 0x01 );
    horizon_server_mouse_button_state( thread, desktop, 0x02, 0 );
    assert( !desktop[2] && !thread[2] );
    puts( "mouse windows: all cases pass" );
    return 0;
}
'''


def source(horizon):
    defines = '\n'.join(re.findall(r'^#define HORIZON_WS_(?:VISIBLE|DISABLED|MINIMIZE|EX_TRANSPARENT|EX_LAYERED) .*$',
                                   horizon, re.M))
    functions = '\n\n'.join(function(horizon, head) for head in (
        'static void horizon_server_offset_rect(',
        'static void horizon_server_window_screen_rects_locked(',
        'static int horizon_server_point_in_rect( const struct horizon_rectangle *rect, int x, int y )\n{',
        'static void horizon_server_collect_windows_from_point_locked(',
        'static struct horizon_user_window *horizon_server_child_window_from_point_locked(',
        'static struct horizon_user_window *horizon_server_mouse_target_from_point_locked(',
        'static void horizon_server_mouse_button_state(',
    ))
    decl = 'static int horizon_server_point_in_rect( const struct horizon_rectangle *rect, int x, int y );\n'
    return FIXTURE.replace('@DEFINES@', defines).replace('@FUNCTIONS@', decl + functions)


def run(work, label, horizon):
    c = work / f'{label}.c'
    c.write_text(source(horizon))
    cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wno-unused-function', '-fsanitize=address,undefined',
                            '-I', str(unix), str(c), '-o', str(work / label)], capture_output=True, text=True)
    if built.returncode:
        return False, built.stderr
    ran = subprocess.run([str(work / label)], capture_output=True, text=True, timeout=60)
    return ran.returncode == 0, ran.stdout + ran.stderr


work = Path(tempfile.mkdtemp(prefix='mouse-windows-'))
try:
    passed, output = run(work, 'mouse', horizon0)
    print(output, end='')
    assert passed, output
    mutants = [
        ('the desktop needs a rectangle', '    int root = !window->parent && wine_nx_mouse_windows_wine;',
         '    int root = 0;'),
        ('the switch not heard by WindowFromPoint', '    int root = !window->parent && wine_nx_mouse_windows_wine;',
         '    int root = !window->parent;'),
        ('a transparent overlay hit',
         '        if (wine_nx_mouse_windows_wine &&\n            (window->ex_style', '        if (0 &&\n            (window->ex_style'),
        ('another thread\'s child ignored', '    if (deep->tid == scope->tid) return scope;', '    return scope;'),
        ('the deepest window, not its thread\'s highest',
         '    for (window = deep; window->parent && (parent', '    for (window = deep; 0 && window->parent && (parent'),
        ('the switch not heard by the event', '    if (!scope || !wine_nx_mouse_windows_wine) return scope;',
         '    if (!scope) return scope;'),
        ('the point not mapped', '    horizon_server_map_point_raw_to_virt_locked( &x, &y );\n    deep =',
         '    deep ='),
        ('the bottom sibling under the point',
         '        return horizon_server_child_window_from_point_locked( child, x, y );\n',
         '        {\n'
         '            struct horizon_user_window *last = child, *other;\n'
         '            struct horizon_rectangle r, c;\n'
         '            for (other = child->next; other; other = other->next)\n'
         '            {\n'
         '                if (other->parent != parent->handle || !(other->style & HORIZON_WS_VISIBLE)) continue;\n'
         '                horizon_server_window_screen_rects_locked( other, &r, &c );\n'
         '                if (horizon_server_point_in_rect( &r, x, y )) last = other;\n'
         '            }\n'
         '            return horizon_server_child_window_from_point_locked( last, x, y );\n'
         '        }\n'),
        ('no pressed-since bit', '    horizon_keyboard_set( desktop_state, vk, down ? 0xc0 : 0 );',
         '    horizon_keyboard_set( desktop_state, vk, down ? 0x80 : 0 );'),
        ('set as before', '    horizon_keyboard_set( desktop_state, vk, down ? 0xc0 : 0 );',
         '    desktop_state[vk] = down ? 0x80 : 0;'),
    ]
    for label, old, new in mutants:
        assert horizon0.count(old) == 1, label
        passed, output = run(work, 'mutant', horizon0.replace(old, new))
        assert not passed, f'mutant passes: {label}'
        print(f'mutant fails as it should: {label}')
finally:
    shutil.rmtree(work, ignore_errors=True)

# The mouse path: a capture first, else the window asked for or the top-level
# one under the point, then the child's thread; the buttons through the helper.
send = function(horizon0, 'static int horizon_server_handle_send_hardware_message')
capture = send.index('if (input && input->capture) target = horizon_server_find_window_locked( input->capture );')
assert capture < send.index('if (!target)\n', capture) < \
    send.index('target = horizon_server_shallow_window_from_point_locked( x, y );', capture) < \
    send.index('target = horizon_server_mouse_target_from_point_locked( target, x, y );', capture) < \
    send.index('if (target) target_handle = target->handle;', capture)
assert 'horizon_server_mouse_button_state( input ? input->keystate : NULL, desktop->keystate,' in send
assert 'keystate[event->vk] =' not in send
assert 'extern int wine_nx_mouse_windows_wine __attribute__((weak));' in runtime
assert 'wine_nx_mouse_windows_wine = wine_nx_config_bool( &runtime_config, "mouse-windows-wine", 1 );' in runtime
print('The window under the mouse on Horizon: all cases and mutants pass')
