#!/usr/bin/env python3
"""A window shown, or moved or resized while visible, has its visible
children painted (dlls/ntdll/unix/horizon.c, horizon_server_handle_set_window_pos
with horizon_server_redraw_children_locked), as Wine's server does: the text
and buttons of a message box or a dialog shown with its parent got no
WM_PAINT and were not drawn (carafe-nx 0090). The handler and the paint
helpers run on the host as they are in the source, over a dialog with a
static text, a button and a hidden control; then a few mutants fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()
work = Path(tempfile.mkdtemp(prefix='shown-children-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(text, head):
    start = text.index(head)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


defines = ''.join(line + '\n' for line in re.findall(
    r'^#define HORIZON_(?:SWP|RDW|WS|SET_WINPOS|STATUS)_[A-Z_]+ .*$', source, re.M))

fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

@DEFINES@
#define HORIZON_SWP_NOSIZE 0x0001
#define HORIZON_SWP_NOMOVE 0x0002

struct horizon_rectangle { int left, top, right, bottom; };
struct horizon_server_request_header { unsigned int req, request_size, reply_size; };
struct horizon_server_reply_header { unsigned int error; unsigned int reply_size; };
struct horizon_set_window_pos_request
{
    struct horizon_server_request_header header;
    unsigned short swp_flags;
    unsigned short paint_flags;
    unsigned int handle;
    unsigned int previous;
    struct horizon_rectangle window;
    struct horizon_rectangle client;
};
struct horizon_set_window_pos_reply
{
    struct horizon_server_reply_header header;
    unsigned int new_style;
    unsigned int new_ex_style;
    unsigned int surface_win;
};
struct horizon_user_window
{
    unsigned int handle, parent, style, ex_style;
    struct horizon_rectangle window_rect, client_rect, visible_rect, surface_rect, update_rect;
    unsigned int paint_flags, has_update_rect, needs_erase, needs_nonclient;
    struct horizon_user_window *next;
};
struct horizon_server_connection { int reply_fd; };

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_user_window *horizon_windows;
static void horizon_trace( const char *format, ... ) { (void)format; }
static struct horizon_user_window *horizon_server_find_window_locked( unsigned int handle )
{
    struct horizon_user_window *window;
    for (window = horizon_windows; window; window = window->next) if (window->handle == handle) return window;
    return NULL;
}
/* The paint wakes (horizon_server_publish_window_paint_locked) are check_paint_children.py's. */
static void horizon_server_publish_window_paint_locked( const struct horizon_user_window *window, int fresh )
{ (void)window; (void)fresh; }
static void horizon_server_link_window_locked( struct horizon_user_window *window, unsigned int previous )
{
    (void)window; (void)previous;
}
static int horizon_server_write_reply( int fd, const void *reply, size_t size, const void *data, size_t data_size )
{
    (void)fd; (void)reply; (void)size; (void)data; (void)data_size;
    return 0;
}
/* Screen rectangles: a child's are its parent's client origin on. */
static void horizon_server_window_screen_rects_locked( const struct horizon_user_window *window,
                                                       struct horizon_rectangle *window_rect,
                                                       struct horizon_rectangle *client_rect )
{
    const struct horizon_user_window *parent = window->parent ? horizon_server_find_window_locked( window->parent ) : NULL;
    int x = 0, y = 0;

    if (parent)
    {
        struct horizon_rectangle pw, pc;
        horizon_server_window_screen_rects_locked( parent, &pw, &pc );
        x = pc.left;
        y = pc.top;
    }
    *window_rect = window->window_rect;
    *client_rect = window->client_rect;
    window_rect->left += x; window_rect->right += x; window_rect->top += y; window_rect->bottom += y;
    client_rect->left += x; client_rect->right += x; client_rect->top += y; client_rect->bottom += y;
}
'''

test = r'''
static struct horizon_user_window dialog, text, button, hidden;

static void make( void )
{
    struct horizon_rectangle frame = { 100, 100, 400, 260 }, client = { 103, 125, 397, 257 };

    memset( &dialog, 0, sizeof(dialog) );
    memset( &text, 0, sizeof(text) );
    memset( &button, 0, sizeof(button) );
    memset( &hidden, 0, sizeof(hidden) );
    dialog.handle = 0x10; dialog.style = HORIZON_WS_CLIPCHILDREN;  /* a dialog is created hidden */
    dialog.window_rect = frame; dialog.client_rect = client;
    text.handle = 0x11; text.parent = 0x10; text.style = HORIZON_WS_VISIBLE;
    text.window_rect = text.client_rect = (struct horizon_rectangle){ 10, 10, 200, 40 };
    button.handle = 0x12; button.parent = 0x10; button.style = HORIZON_WS_VISIBLE;
    button.window_rect = (struct horizon_rectangle){ 100, 90, 180, 115 };
    button.client_rect = (struct horizon_rectangle){ 102, 92, 178, 113 };
    hidden.handle = 0x13; hidden.parent = 0x10;
    hidden.window_rect = hidden.client_rect = (struct horizon_rectangle){ 10, 50, 100, 70 };
    horizon_windows = &dialog; dialog.next = &text; text.next = &button; button.next = &hidden; hidden.next = NULL;
}

static void set_pos( unsigned short swp, struct horizon_rectangle window, struct horizon_rectangle client )
{
    struct horizon_set_window_pos_request request;
    struct horizon_server_connection connection = { -1 };

    memset( &request, 0, sizeof(request) );
    request.handle = dialog.handle;
    request.swp_flags = swp | HORIZON_SWP_NOZORDER;
    request.window = window;
    request.client = client;
    horizon_server_handle_set_window_pos( &connection, (const unsigned char *)&request, NULL, 0 );
}

static void clear_paint( void )
{
    dialog.has_update_rect = text.has_update_rect = button.has_update_rect = hidden.has_update_rect = 0;
    dialog.needs_nonclient = text.needs_nonclient = button.needs_nonclient = hidden.needs_nonclient = 0;
}

int main( void )
{
    /* Shown where it already is: the dialog and its visible controls are
     * painted, with their frames, at their place on the screen; the hidden
     * one is not. */
    make();
    set_pos( HORIZON_SWP_SHOWWINDOW | HORIZON_SWP_NOMOVE | HORIZON_SWP_NOSIZE, dialog.window_rect, dialog.client_rect );
    assert( dialog.style & HORIZON_WS_VISIBLE );
    assert( dialog.has_update_rect && dialog.needs_erase );
    assert( dialog.update_rect.left == 103 && dialog.update_rect.top == 125 );
    assert( text.has_update_rect && text.needs_nonclient && text.needs_erase );
    assert( text.update_rect.left == 113 && text.update_rect.top == 135 && text.update_rect.right == 303 );
    assert( button.has_update_rect && button.needs_nonclient );
    assert( button.update_rect.left == 203 && button.update_rect.top == 215 && button.update_rect.bottom == 240 );
    assert( !hidden.has_update_rect && !hidden.needs_nonclient );

    /* Shown with SWP_NOREDRAW: nothing. */
    make();
    set_pos( HORIZON_SWP_SHOWWINDOW | HORIZON_SWP_NOREDRAW, dialog.window_rect, dialog.client_rect );
    assert( !dialog.has_update_rect && !text.has_update_rect && !button.has_update_rect );

    /* Visible and moved: the controls again. */
    clear_paint();
    dialog.style |= HORIZON_WS_VISIBLE;
    set_pos( 0, (struct horizon_rectangle){ 120, 100, 420, 260 }, (struct horizon_rectangle){ 123, 125, 417, 257 } );
    assert( text.has_update_rect && button.has_update_rect && text.update_rect.left == 133 );

    /* Visible, and only its z-order or style touched: nothing to paint. */
    clear_paint();
    set_pos( HORIZON_SWP_NOMOVE | HORIZON_SWP_NOSIZE, dialog.window_rect, dialog.client_rect );
    assert( !dialog.has_update_rect && !text.has_update_rect && !button.has_update_rect );

    /* Hidden: nothing either. */
    clear_paint();
    set_pos( HORIZON_SWP_HIDEWINDOW, (struct horizon_rectangle){ 0, 0, 300, 160 },
             (struct horizon_rectangle){ 3, 25, 297, 157 } );
    assert( !(dialog.style & HORIZON_WS_VISIBLE) && !text.has_update_rect && !button.has_update_rect );
    printf( "shown window: its visible children painted when it is shown or moved, not when hidden or NOREDRAW\n" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    body = (function(text, 'static int horizon_server_rect_empty(') +
            function(text, 'static struct horizon_rectangle horizon_server_intersect_rect(') +
            function(text, 'static struct horizon_rectangle horizon_server_union_rect(') +
            function(text, 'static void horizon_server_mark_window_update_locked(') +
            function(text, 'static void horizon_server_redraw_children_locked(') +
            function(text, 'static int horizon_server_handle_set_window_pos('))
    (tree / 'test.c').write_text(fixture.replace('@DEFINES@', defines) + body + test)
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-O1', '-g',
                    str(tree / 'test.c'), '-o', str(tree / 'test')], check=True)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


result = run('original', source)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

handler = function(source, 'static int horizon_server_handle_set_window_pos(')
mutants = {
    'children not painted': ('            horizon_server_redraw_children_locked( window, win_screen, HORIZON_RDW_ALLCHILDREN );\n', ''),
    'only on a move': ('(geometry_changed || !was_visible) &&', 'geometry_changed &&'),
    'painted when nothing changed': ('(geometry_changed || !was_visible) &&', ''),
    'NOREDRAW ignored': ('(window->style & HORIZON_WS_VISIBLE) &&\n            !(request->swp_flags & HORIZON_SWP_NOREDRAW))\n        {\n            struct horizon_rectangle win_screen, client_screen;\n\n            horizon_server_window_screen_rects_locked( window, &win_screen, &client_screen );\n            if (!was_visible)',
                         '(window->style & HORIZON_WS_VISIBLE))\n        {\n            struct horizon_rectangle win_screen, client_screen;\n\n            horizon_server_window_screen_rects_locked( window, &win_screen, &client_screen );\n            if (!was_visible)'),
    'the shown window itself not painted': ('            if (!was_visible) horizon_server_mark_window_update_locked( window, client_screen, 1 );\n', ''),
    'clipped children left out': ('HORIZON_RDW_ALLCHILDREN );\n            horizon_trace', '0 );\n            horizon_trace'),
}
for name, (old, new) in mutants.items():
    assert handler.count(old) == 1, name
    result = run(name.replace(' ', '-'), source.replace(handler, handler.replace(old, new)))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'shown window children check passed; scratch in {work}')
