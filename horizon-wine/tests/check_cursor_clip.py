#!/usr/bin/env python3
"""The cursor stays on the program's screen (carafe-nx 0100, 0101): with no
clip win32u's NtUserClipCursor (dlls/win32u/input.c) clips to the virtual
screen, which is the game's display mode fitted in the console's with black
bars around it, rather than the server's whole screen; and the server's
set_cursor (dlls/ntdll/unix/horizon.c, horizon_server_handle_set_cursor)
moves a cursor outside a new clip inside it, as Wine's server does. The
handler runs on the host as it is in the source; win32u's part is read from
it. Then a few mutants fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
input_c = (root / 'dlls/win32u/input.c').read_text()
work = Path(tempfile.mkdtemp(prefix='cursor-clip-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(text, head):
    start = text.index(head)
    end = text.index('\n{', start) + 2
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


defines = ''.join(line + '\n' for line in re.findall(r'^#define HORIZON_(?:SET_CURSOR|STATUS)_[A-Z_]+ .*$',
                                                    horizon, re.M))
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

@DEFINES@
struct horizon_rectangle { int left, top, right, bottom; };
struct horizon_server_request_header { unsigned int req, request_size, reply_size; };
struct horizon_server_reply_header { unsigned int error; unsigned int reply_size; };
struct horizon_set_cursor_request
{
    struct horizon_server_request_header header;
    unsigned int flags;
    unsigned int handle;
    int show_count;
    int x;
    int y;
    struct horizon_rectangle clip;
};
struct horizon_set_cursor_reply
{
    struct horizon_server_reply_header header;
    unsigned int prev_handle;
    int prev_count;
    int prev_x;
    int prev_y;
    int new_x;
    int new_y;
    struct horizon_rectangle new_clip;
    unsigned int last_change;
};
struct horizon_shared_cursor { int x; int y; unsigned int last_change; struct horizon_rectangle clip; };
struct horizon_desktop_shm { unsigned int flags; struct horizon_shared_cursor cursor; };
struct horizon_input_shm { unsigned int cursor; int cursor_count; };
struct horizon_shared_object { unsigned long long id; struct horizon_desktop_shm shm; };
struct horizon_obj_locator { unsigned long long offset; };
struct horizon_server_connection { int reply_fd; unsigned int tid; };

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_input_shm input_shm;
static struct horizon_desktop_shm desktop_shm;
static unsigned int now = 1000;
static struct horizon_set_cursor_reply last_reply;
static struct horizon_input_shm *horizon_server_input_shared_locked( unsigned int tid ) { (void)tid; return &input_shm; }
static struct horizon_desktop_shm *horizon_server_desktop_shared_locked( struct horizon_obj_locator *locator )
{
    locator->offset = 0;
    return &desktop_shm;
}
static unsigned int horizon_server_input_time( void ) { return now; }
static void horizon_server_flush_input_locked( struct horizon_input_shm *input ) { (void)input; }
static void horizon_server_flush_session_range_locked( unsigned long long offset, size_t size ) { (void)offset; (void)size; }
static int horizon_server_write_reply( int fd, const void *reply, size_t size, const void *data, size_t data_size )
{
    (void)fd; (void)data; (void)data_size;
    memcpy( &last_reply, reply, size < sizeof(last_reply) ? size : sizeof(last_reply) );
    return 0;
}
'''

test = r'''
static void set_cursor( unsigned int flags, int x, int y, struct horizon_rectangle clip )
{
    struct horizon_set_cursor_request request;
    struct horizon_server_connection connection = { -1, 1 };

    memset( &request, 0, sizeof(request) );
    request.flags = flags;
    request.x = x;
    request.y = y;
    request.clip = clip;
    horizon_server_handle_set_cursor( &connection, (const unsigned char *)&request );
}

int main( void )
{
    /* 1024x768 fitted in 1280x720: 960x720 with bars of 160 on each side. */
    const struct horizon_rectangle game = { 160, 0, 1120, 720 }, none = { 0, 0, 0, 0 };

    desktop_shm.cursor.clip = (struct horizon_rectangle){ 0, 0, 1280, 720 };
    desktop_shm.cursor.x = 40;   /* on the left bar */
    desktop_shm.cursor.y = 300;
    desktop_shm.cursor.last_change = 1;
    set_cursor( HORIZON_SET_CURSOR_CLIP, 0, 0, game );
    assert( desktop_shm.cursor.x == 160 && desktop_shm.cursor.y == 300 );
    assert( desktop_shm.cursor.last_change == now );
    assert( last_reply.new_x == 160 && last_reply.new_y == 300 && last_reply.new_clip.left == 160 );

    /* The far edges are one short of the clip's right and bottom. */
    now = 2000;
    desktop_shm.cursor.x = 1279;
    desktop_shm.cursor.y = 719;
    set_cursor( HORIZON_SET_CURSOR_CLIP, 0, 0, (struct horizon_rectangle){ 160, 100, 1120, 600 } );
    assert( desktop_shm.cursor.x == 1119 && desktop_shm.cursor.y == 599 && desktop_shm.cursor.last_change == 2000 );
    desktop_shm.cursor.y = 20;
    set_cursor( HORIZON_SET_CURSOR_CLIP, 0, 0, (struct horizon_rectangle){ 160, 100, 1120, 600 } );
    assert( desktop_shm.cursor.y == 100 );

    /* Inside already: not moved, and its time is left alone. */
    now = 3000;
    desktop_shm.cursor.x = 500;
    desktop_shm.cursor.y = 400;
    desktop_shm.cursor.last_change = 7;
    set_cursor( HORIZON_SET_CURSOR_CLIP, 0, 0, game );
    assert( desktop_shm.cursor.x == 500 && desktop_shm.cursor.y == 400 && desktop_shm.cursor.last_change == 7 );

    /* The whole screen: inside it. */
    set_cursor( HORIZON_SET_CURSOR_NOCLIP, 0, 0, none );
    assert( desktop_shm.cursor.clip.right == 1280 && desktop_shm.cursor.x == 500 );

    /* An empty clip moves nothing; nor does a request without a clip. */
    desktop_shm.cursor.clip = game;
    desktop_shm.cursor.x = 40;
    set_cursor( HORIZON_SET_CURSOR_COUNT, 0, 0, none );
    assert( desktop_shm.cursor.x == 40 );
    set_cursor( HORIZON_SET_CURSOR_CLIP, 0, 0, none );
    assert( desktop_shm.cursor.x == 40 );
    printf( "cursor clip: a cursor outside a new clip is moved inside it, edges one short, nothing else moved\n" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(fixture.replace('@DEFINES@', defines) +
                                 function(text, 'static int horizon_server_handle_set_cursor(') + test)
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-O1', '-g',
                    str(tree / 'test.c'), '-o', str(tree / 'test')], check=True)
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


def win32u_checks(text):
    clip = function(text, 'BOOL WINAPI NtUserClipCursor(')
    switch = clip.index('#ifdef __SWITCH__\n')
    assert clip.index('    if (rect)\n') < switch < clip.index('    SERVER_START_REQ( set_cursor )')
    part = clip[switch:clip.index('#endif\n', switch)]
    assert part[len('#ifdef __SWITCH__\n'):].strip().startswith('/*') and '    else\n    {\n' in part
    assert 'new_rect = map_rect_virt_to_raw( get_virtual_screen_rect( dpi, MDT_DEFAULT ), dpi );' in part
    assert 'rect = &new_rect;' in part


result = run('original', horizon)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
win32u_checks(input_c)
print('cursor clip: no clip in win32u is the program\'s screen')

handler = function(horizon, 'static int horizon_server_handle_set_cursor(')
mutants = {
    'not moved': ('                desktop->cursor.x = x;\n                desktop->cursor.y = y;\n', ''),
    'right edge on the clip': ('x = desktop->cursor.clip.right - 1;', 'x = desktop->cursor.clip.right;'),
    'top not kept': ('            if (y < desktop->cursor.clip.top) y = desktop->cursor.clip.top;\n', ''),
    'time not changed': ('                desktop->cursor.last_change = horizon_server_input_time();\n            }', '            }'),
    'every request moves it': ('if ((request->flags & (HORIZON_SET_CURSOR_CLIP | HORIZON_SET_CURSOR_NOCLIP)) &&\n            desktop',
                               'if (desktop'),
    'an empty clip moves it': ('&&\n            desktop->cursor.clip.left < desktop->cursor.clip.right &&\n            desktop->cursor.clip.top < desktop->cursor.clip.bottom)',
                               ')'),
}
for name, (old, new) in mutants.items():
    assert handler.count(old) == 1, name
    result = run(name.replace(' ', '-'), horizon.replace(handler, handler.replace(old, new)))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
clip = function(input_c, 'BOOL WINAPI NtUserClipCursor(')
old = clip[clip.index('#ifdef __SWITCH__\n'):clip.index('#endif\n', clip.index('#ifdef __SWITCH__\n')) + len('#endif\n')]
try:
    win32u_checks(input_c.replace(old, ''))
except (AssertionError, ValueError):
    print('mutant fails as it should: win32u, no clip left to the server')
else:
    raise AssertionError('mutant survived: win32u, no clip left to the server')
print(f'cursor clip check passed; scratch in {work}')
