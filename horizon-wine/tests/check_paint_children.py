#!/usr/bin/env python3
"""The paint of a Win32 window's child controls on Horizon (dlls/ntdll/unix/horizon.c:
horizon_server_parent_paints_first_locked in the paint dispatch of get_message,
horizon_server_publish_window_paint_locked from horizon_server_mark_window_update_locked,
redraw_window, get_update and set_window_pos, and the children marked again when
a parent takes its region in get_update; the switch paint-children in runtime.c).

Settings windows and launchers made as dialogs showed their controls only once
input came (Carafe 0178, 0179, 0183, 0184): a child got WM_PAINT before its
parent, which then painted over it; new paint work changed no wake bit of a
queue that had one, so a thread waiting for messages did not look.

Built on the host from horizon.c, with the message queue header as it is and
the queue's refresh counted: a frame of thread 1 with a button and a list of
its own, a child of the list, and a child of thread 2. First the switch off (a
child paints with its parent pending; marking wakes nobody, as before);
then the parent first, the window asked for as the limit, another thread's
parent no bar, a hidden parent no bar; a mark touches the paint bit even when
it is set and refreshes the queue; the children under a parent's region are
marked again (and not under a parent that clips them). The uses in the
handlers are checked in the source. Each mutant must fail."""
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
#include "horizon_msg_queue.h"
@DEFINES@
struct horizon_rectangle { int left, top, right, bottom; };
struct horizon_user_window
{
    unsigned int handle, parent, tid, style;
    struct horizon_rectangle window_rect, client_rect, update_rect;
    int has_update_rect, has_internal_paint, needs_erase, needs_nonclient;
    struct horizon_user_window *next;
};
static struct horizon_user_window *horizon_windows;
static struct horizon_msgqs horizon_msg_queues;
static int refreshed[3];
static unsigned long long horizon_server_timer_clock( void ) { return 7; }
static void horizon_server_refresh_queue_locked( struct horizon_msgq *queue, unsigned long long now )
{
    assert( now == 7 && queue->tid < 3 );
    refreshed[queue->tid]++;
}
static struct horizon_user_window *horizon_server_find_window_locked( unsigned int handle )
{
    struct horizon_user_window *w;
    for (w = horizon_windows; w; w = w->next) if (w->handle == handle) return w;
    return NULL;
}
int wine_nx_paint_children = 1;
@FUNCTIONS@

#define V HORIZON_WS_VISIBLE
static struct horizon_user_window windows[] =
{
    { 0x10, 0,    1, V, {0, 0, 640, 480}, {0, 0, 640, 480} },      /* frame */
    { 0x20, 0x10, 1, V, {10, 10, 110, 40}, {10, 10, 110, 40} },    /* button */
    { 0x30, 0x10, 1, V, {10, 50, 310, 450}, {10, 50, 310, 450} },  /* list */
    { 0x40, 0x30, 1, V, {5, 5, 50, 50}, {5, 5, 50, 50} },          /* the list's child */
    { 0x50, 0x10, 2, V, {400, 10, 600, 200}, {400, 10, 600, 200} },/* another thread's child */
};
#define W( h ) horizon_server_find_window_locked( h )

static void clear( void )
{
    unsigned int i;
    for (i = 0; i < sizeof(windows) / sizeof(windows[0]); i++)
        windows[i].has_update_rect = windows[i].has_internal_paint = windows[i].needs_erase = 0;
    memset( refreshed, 0, sizeof(refreshed) );
}

int main( void )
{
    struct horizon_msgq q1 = { .tid = 1 }, q2 = { .tid = 2 };
    struct horizon_rectangle all = { 0, 0, 640, 480 }, left = { 0, 0, 200, 480 };
    unsigned int i;

    for (i = 0; i + 1 < sizeof(windows) / sizeof(windows[0]); i++) windows[i].next = &windows[i + 1];
    horizon_windows = &windows[0];
    q1.next = &q2;
    horizon_msg_queues.head = &q1;

    /* As before: the button paints with the frame pending; a mark wakes nobody. */
    wine_nx_paint_children = 0;
    clear();
    horizon_server_mark_window_update_locked( W(0x10), all, 1 );
    horizon_server_mark_window_update_locked( W(0x20), all, 1 );
    assert( !horizon_server_parent_paints_first_locked( W(0x20), NULL, 1 ) );
    assert( !refreshed[1] && !(q1.changed_bits & HORIZON_MSGQ_QS_PAINT) );
    wine_nx_paint_children = 1;

    /* The frame first; then the button. */
    clear();
    horizon_server_mark_window_update_locked( W(0x10), all, 1 );
    horizon_server_mark_window_update_locked( W(0x40), all, 1 );
    assert( horizon_server_parent_paints_first_locked( W(0x20), NULL, 1 ) );
    assert( horizon_server_parent_paints_first_locked( W(0x40), NULL, 1 ) );   /* the frame, two up */
    assert( !horizon_server_parent_paints_first_locked( W(0x10), NULL, 1 ) );
    /* The window asked for (get_win = the list) is the limit: the frame above it does not hold its child. */
    assert( !horizon_server_parent_paints_first_locked( W(0x40), W(0x10), 1 ) );
    W(0x30)->has_internal_paint = 1;
    assert( horizon_server_parent_paints_first_locked( W(0x40), W(0x10), 1 ) );
    /* Another thread's pending parent, or a hidden one, holds nothing. */
    W(0x10)->has_update_rect = 0;
    W(0x30)->has_internal_paint = 0;
    W(0x30)->tid = 2;
    W(0x30)->has_update_rect = 1;
    assert( !horizon_server_parent_paints_first_locked( W(0x40), NULL, 1 ) );
    W(0x30)->tid = 1;
    W(0x30)->style = 0;
    assert( !horizon_server_parent_paints_first_locked( W(0x40), NULL, 1 ) );
    W(0x30)->style = V;

    /* A mark wakes the window's thread, the paint bit touched even when set. */
    clear();
    q1.wake_bits = q1.changed_bits = HORIZON_MSGQ_QS_PAINT;
    q1.changed_bits = 0;
    horizon_server_mark_window_update_locked( W(0x20), all, 0 );
    assert( refreshed[1] == 1 && (q1.changed_bits & HORIZON_MSGQ_QS_PAINT) && !refreshed[2] );
    horizon_server_mark_window_update_locked( W(0x50), all, 0 );
    assert( refreshed[2] == 1 && (q2.changed_bits & HORIZON_MSGQ_QS_PAINT) );
    /* Not fresh, or a hidden window: refreshed, no bit touched. */
    q1.changed_bits = 0;
    horizon_server_publish_window_paint_locked( W(0x20), 0 );
    assert( refreshed[1] == 2 && !q1.changed_bits );
    W(0x20)->style = 0;
    horizon_server_publish_window_paint_locked( W(0x20), 1 );
    assert( refreshed[1] == 3 && !q1.changed_bits );
    W(0x20)->style = V;
    /* An empty region marks nothing and wakes nobody. */
    {
        struct horizon_rectangle none = { 5, 5, 5, 5 };
        horizon_server_mark_window_update_locked( W(0x20), none, 0 );
        assert( refreshed[1] == 3 );
    }

    /* The frame taking its region marks again the children under it (get_update, flags 0). */
    clear();
    horizon_server_redraw_children_locked( W(0x10), left, 0 );
    assert( W(0x20)->has_update_rect && W(0x30)->has_update_rect && W(0x40)->has_update_rect &&
            !W(0x50)->has_update_rect );
    clear();
    W(0x10)->style = V | HORIZON_WS_CLIPCHILDREN;
    horizon_server_redraw_children_locked( W(0x10), left, 0 );
    assert( !W(0x20)->has_update_rect && !W(0x30)->has_update_rect );
    puts( "paint of child controls: all cases pass" );
    return 0;
}
'''


def source(horizon):
    defines = '\n'.join(re.findall(r'^#define HORIZON_(?:WS_VISIBLE|WS_MINIMIZE|WS_CLIPCHILDREN|RDW_[A-Z]+) .*$',
                                   horizon, re.M))
    functions = '\n\n'.join(function(horizon, head) for head in (
        'static void horizon_server_offset_rect(',
        'static int horizon_server_rect_empty(',
        'static struct horizon_rectangle horizon_server_intersect_rect(',
        'static struct horizon_rectangle horizon_server_union_rect(',
        'static void horizon_server_window_screen_rects_locked(',
        'static int horizon_server_parent_paints_first_locked(',
        'static void horizon_server_publish_window_paint_locked(',
        'static void horizon_server_mark_window_update_locked(',
        'static void horizon_server_redraw_children_locked(',
    ))
    return FIXTURE.replace('@DEFINES@', defines).replace('@FUNCTIONS@', functions)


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


work = Path(tempfile.mkdtemp(prefix='paint-children-'))
try:
    passed, output = run(work, 'paint', horizon0)
    print(output, end='')
    assert passed, output
    mutants = [
        ('children before parents', '    if (!wine_nx_paint_children) return 0;\n    for (parent',
         '    return 0;\n    for (parent'),
        ('the limit ignored', '         parent && parent != stop;\n', '         parent;\n'),
        ('another thread\'s parent holds', '        if ((parent->style & HORIZON_WS_VISIBLE) && parent->tid == tid &&',
         '        if ((parent->style & HORIZON_WS_VISIBLE) &&'),
        ('a hidden parent holds', '        if ((parent->style & HORIZON_WS_VISIBLE) && parent->tid == tid &&',
         '        if (parent->tid == tid &&'),
        ('internal paint of a parent ignored', '            (parent->has_update_rect || parent->has_internal_paint))\n            return 1;',
         '            parent->has_update_rect)\n            return 1;'),
        ('a mark wakes nobody', '    horizon_server_publish_window_paint_locked( window, 1 );\n}', '}'),
        ('no fresh bit', '    if (fresh && (window->style & HORIZON_WS_VISIBLE)) horizon_msgq_touch( queue, HORIZON_MSGQ_QS_PAINT );\n',
         ''),
        ('the switch not heard by the wake',
         '    if (!wine_nx_paint_children || !(queue = horizon_msgq_find(', '    if (!(queue = horizon_msgq_find('),
    ]
    for label, old, new in mutants:
        assert horizon0.count(old) == 1, label
        passed, output = run(work, 'mutant', horizon0.replace(old, new))
        assert not passed, f'mutant passes: {label}'
        print(f'mutant fails as it should: {label}')
finally:
    shutil.rmtree(work, ignore_errors=True)

# The handlers: the dispatch asks for parents first with the window asked for as
# the limit; get_update marks the children again before it clears the region and
# wakes the thread after; redraw_window and set_window_pos wake it.
message = function(horizon0, 'static int horizon_server_handle_get_message(')
assert message.index('stop = parent->parent ? horizon_server_find_window_locked( parent->parent ) : NULL;') < \
    message.index('if (horizon_server_parent_paints_first_locked( window, stop, connection->tid )) continue;') < \
    message.index('reply.msg = HORIZON_WM_PAINT;')
update = function(horizon0, 'static int horizon_server_handle_get_update_region(')
again = update.index('horizon_server_redraw_children_locked( target, rect, 0 );')
assert 'if (wine_nx_paint_children && target->has_update_rect &&' in update[again - 200:again]
assert again < update.index('target->has_update_rect = 0;') < \
    update.index('horizon_server_publish_window_paint_locked( target, 0 );')
redraw = function(horizon0, 'static int horizon_server_handle_redraw_window(')
assert 'horizon_server_publish_window_paint_locked( window, !!(request->flags & HORIZON_RDW_INTERNALPAINT) );' in redraw
setpos = function(horizon0, 'static int horizon_server_handle_set_window_pos(')
assert 'horizon_server_publish_window_paint_locked( window, 0 );' in setpos
assert 'extern int wine_nx_paint_children __attribute__((weak));' in runtime
assert 'wine_nx_paint_children = wine_nx_config_bool( &runtime_config, "paint-children", 1 );' in runtime
print('Paint of child controls on Horizon: all cases and mutants pass')
