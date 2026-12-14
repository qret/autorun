#!/usr/bin/env python3
"""A sync object of 0 in opengl32 (dlls/opengl32/unix_private.h, get_unix_sync).

Wolfenstein: The New Order calls glIsSync(0) on its render thread.
The PE side lets a 0 through (get_sync_from_handle: "*obj || !handle"), and the
unix thunk read sync->unix_handle of it: a fault at 0 inside the unix call,
which went to the game, and ARM64EC's unwinding of it never ended. Now 0 goes
to the driver as 0, which Mesa answers as the specification says: glIsSync
GL_FALSE, glClientWaitSync GL_WAIT_FAILED and GL_INVALID_VALUE, glGetSynciv
and glWaitSync GL_INVALID_VALUE. glDeleteSync(0) is silently ignored on the PE
side, where it set GL_INVALID_VALUE.

The real thunks run against a driver that answers as Mesa does; each mutant
must fail."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
private = (root / 'dlls/opengl32/unix_private.h').read_text()
thunks = (root / 'dlls/opengl32/unix_thunks.c').read_text()
unixlib = (root / 'dlls/opengl32/unixlib.h').read_text()
wgl = (root / 'dlls/opengl32/wgl.c').read_text()
pe_thunks = (root / 'dlls/opengl32/thunks.c').read_text()


def function(source, name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def struct(name):
    start = unixlib.index(f'struct {name}\n{{')
    return unixlib[start:unixlib.index('};', start) + 2]


SYNC_FUNCS = ['glClientWaitSync', 'glDeleteSync', 'glGetSynciv', 'glIsSync', 'glWaitSync']

# Every use of a program's sync in the unix thunks goes through get_unix_sync,
# and each of these functions has both a 64-bit and a WoW64 thunk that does.
uses = [m.start() for m in re.finditer(r'get_unix_sync\(', thunks)]
assert len(uses) == 2 * len(SYNC_FUNCS), len(uses)
for name in SYNC_FUNCS:
    assert f'get_unix_sync( params->sync )' in function(thunks, f'static NTSTATUS ext_{name}( void *args )')
    assert 'get_unix_sync( ULongToPtr(params->sync) )' in function(thunks, f'static NTSTATUS wow64_ext_{name}( void *args )')
assert not re.search(r'sync->unix_handle', thunks)
# Why a 0 gets there: the PE side passes it on.
assert 'return *obj || !handle;' in function(wgl, 'BOOL get_sync_from_handle( GLsync handle, GLsync *obj )')
assert 'if (!get_sync_from_handle( sync, &args.sync )) return 0;' in function(pe_thunks, 'static GLboolean WINAPI glIsSync( GLsync sync )')

get_unix_sync = function(private, 'static inline GLsync get_unix_sync( GLsync sync )')
unix_funcs = '\n'.join(function(thunks, f'static NTSTATUS ext_{n}( void *args )') for n in SYNC_FUNCS)
params = '\n'.join(struct(f'{n}_params') for n in SYNC_FUNCS)
delete_sync = function(wgl, 'void WINAPI glDeleteSync( GLsync sync )')

fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int GLenum, GLbitfield, GLuint;
typedef int GLint, GLsizei;
typedef unsigned char GLboolean;
typedef uint64_t GLuint64, UINT64;
typedef uintptr_t UINT_PTR;
typedef unsigned int NTSTATUS;
typedef void *HANDLE;
typedef struct __GLsync *GLsync;
struct __GLsync { UINT64 unix_handle; };
struct opengl_funcs;
typedef struct { const struct opengl_funcs *glTable; HANDLE glCurrentRC; } TEB;
#define STATUS_SUCCESS 0
#define STATUS_NOT_IMPLEMENTED 0xc0000002u
#define GL_FALSE 0
#define GL_TRUE 1
#define GL_INVALID_VALUE 0x0501
#define GL_WAIT_FAILED 0x911D
#define GL_ALREADY_SIGNALED 0x911A
#define GL_SYNC_STATUS 0x9114
#define WINAPI
#define TRACE(...) do { } while (0)
#define WARN(...) do { } while (0)

/* The driver, as Mesa's sync.c answers: an unknown sync, 0 among them, is no sync. */
#define REAL ((GLsync)(UINT_PTR)0x5150)
static GLenum driver_error;
static GLsync driver_got;
static int driver_calls;
static int known( GLsync sync ) { driver_got = sync; driver_calls++; return sync == REAL; }
static GLboolean mesa_IsSync( GLsync sync ) { return known( sync ) ? GL_TRUE : GL_FALSE; }
static GLenum mesa_ClientWaitSync( GLsync sync, GLbitfield flags, GLuint64 timeout )
{
    if (!known( sync )) { driver_error = GL_INVALID_VALUE; return GL_WAIT_FAILED; }
    return GL_ALREADY_SIGNALED;
}
static void mesa_DeleteSync( GLsync sync ) { if (!known( sync ) && sync) driver_error = GL_INVALID_VALUE; }
static void mesa_GetSynciv( GLsync sync, GLenum pname, GLsizei count, GLsizei *length, GLint *values )
{
    if (!known( sync )) { driver_error = GL_INVALID_VALUE; return; }
    values[0] = 1;
}
static void mesa_WaitSync( GLsync sync, GLbitfield flags, GLuint64 timeout )
{
    if (!known( sync )) driver_error = GL_INVALID_VALUE;
}
struct opengl_funcs
{
    GLenum (*p_glClientWaitSync)( GLsync, GLbitfield, GLuint64 );
    void (*p_glDeleteSync)( GLsync );
    void (*p_glGetSynciv)( GLsync, GLenum, GLsizei, GLsizei *, GLint * );
    GLboolean (*p_glIsSync)( GLsync );
    void (*p_glWaitSync)( GLsync, GLbitfield, GLuint64 );
};
static const struct opengl_funcs mesa = { mesa_ClientWaitSync, mesa_DeleteSync, mesa_GetSynciv, mesa_IsSync,
                                          mesa_WaitSync };
'''

pe_side = r'''
/* wgl.c's glDeleteSync around a table of one sync, handle 1. */
struct handle_entry { unsigned int handle; GLsync user_data; };
struct lists { int syncs; };
struct context { struct lists *lists; };
static struct lists the_lists;
static struct context the_context = { &the_lists };
static struct __GLsync client_sync = { (UINT_PTR)REAL };
static struct handle_entry the_entry = { 1, &client_sync };
static GLenum pe_error;
static int pe_unix_calls, freed;
static struct context *context_from_handle( HANDLE handle ) { return handle ? &the_context : NULL; }
static struct handle_entry *get_handle_ptr( int *table, GLsync handle )
{
    return (UINT_PTR)handle == 1 ? &the_entry : NULL;
}
static void set_gl_error( GLenum error ) { pe_error = error; }
static void free_client_sync( struct context *ctx, struct handle_entry *ptr ) { freed++; }
static NTSTATUS unix_delete_sync( struct glDeleteSync_params *args ) { pe_unix_calls++; return ext_glDeleteSync( args ); }
#define UNIX_CALL( func, args ) unix_delete_sync( args )
static TEB the_teb = { &mesa, (HANDLE)1 };
static TEB *NtCurrentTeb(void) { return &the_teb; }
'''

tests = r'''
static void reset(void) { driver_error = 0; driver_got = (GLsync)(UINT_PTR)-1; driver_calls = 0; }

int main(void)
{
    TEB teb = { &mesa, (HANDLE)1 };
    struct __GLsync real = { (UINT_PTR)REAL };
    GLint value = 0;
    GLsizei length;

    /* glIsSync(0): GL_FALSE from the driver, which got 0. */
    {
        struct glIsSync_params p = { &teb, NULL, 7 };
        reset();
        assert( ext_glIsSync( &p ) == STATUS_SUCCESS && p.ret == GL_FALSE );
        assert( driver_calls == 1 && driver_got == NULL && !driver_error );
        p.sync = &real;
        assert( ext_glIsSync( &p ) == STATUS_SUCCESS && p.ret == GL_TRUE && driver_got == REAL );
    }
    {
        struct glClientWaitSync_params p = { &teb, NULL, 0, 0, 0 };
        reset();
        assert( ext_glClientWaitSync( &p ) == STATUS_SUCCESS && p.ret == GL_WAIT_FAILED );
        assert( driver_got == NULL && driver_error == GL_INVALID_VALUE );
        p.sync = &real;
        assert( ext_glClientWaitSync( &p ) == STATUS_SUCCESS && p.ret == GL_ALREADY_SIGNALED );
    }
    {
        struct glGetSynciv_params p = { &teb, NULL, GL_SYNC_STATUS, 1, &length, &value };
        reset();
        assert( ext_glGetSynciv( &p ) == STATUS_SUCCESS && driver_got == NULL && driver_error == GL_INVALID_VALUE );
        p.sync = &real;
        assert( ext_glGetSynciv( &p ) == STATUS_SUCCESS && value == 1 );
    }
    {
        struct glWaitSync_params p = { &teb, NULL, 0, 0 };
        reset();
        assert( ext_glWaitSync( &p ) == STATUS_SUCCESS && driver_got == NULL && driver_error == GL_INVALID_VALUE );
    }
    {
        struct glDeleteSync_params p = { &teb, NULL };
        reset();
        assert( ext_glDeleteSync( &p ) == STATUS_SUCCESS && driver_got == NULL && !driver_error );
    }
    printf( "unix side: a sync of 0 reaches the driver as 0\n" );

    /* The PE side: glDeleteSync(0) is silently ignored; an unknown one is an error; a real one goes. */
    reset();
    glDeleteSync( NULL );
    assert( !pe_error && !pe_unix_calls && !freed );
    glDeleteSync( (GLsync)(UINT_PTR)7 );
    assert( pe_error == GL_INVALID_VALUE && !pe_unix_calls );
    pe_error = 0;
    glDeleteSync( (GLsync)(UINT_PTR)1 );
    assert( !pe_error && pe_unix_calls == 1 && freed == 1 && driver_got == REAL );
    printf( "PE side: glDeleteSync(0) silently ignored\n" );
    return 0;
}
'''


def source(p):
    return fixture + p['params'] + '\n' + p['get_unix_sync'] + '\n' + p['unix_funcs'] + pe_side + p['delete_sync'] + tests


def run(text, tmp, name):
    c_file = Path(tmp) / f'{name}.c'
    exe = Path(tmp) / name
    c_file.write_text(text)
    subprocess.run(['cc', '-std=gnu99', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-unused-function',
                    '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-o', str(exe), str(c_file)],
                   check=True)
    out = None if name == 'gl_sync' else subprocess.DEVNULL
    return subprocess.run([str(exe)], stdout=out, stderr=out).returncode == 0


pieces = dict(params=params, get_unix_sync=get_unix_sync, unix_funcs=unix_funcs, delete_sync=delete_sync)
mutants = [
    ('get_unix_sync', 'return sync ? (GLsync)(UINT_PTR)sync->unix_handle : NULL;',
     'return (GLsync)(UINT_PTR)sync->unix_handle;', 'a sync of 0 read as a client sync'),
    ('get_unix_sync', 'return sync ? (GLsync)(UINT_PTR)sync->unix_handle : NULL;',
     'return sync;', 'the client sync handed to the driver'),
    ('delete_sync', '    if (!sync) return;\n', '', 'glDeleteSync(0) an error'),
]

with tempfile.TemporaryDirectory() as tmp:
    if not run(source(pieces), tmp, 'gl_sync'):
        sys.exit('FAIL: sync objects of 0')
    for i, (piece, old, new, what) in enumerate(mutants):
        assert pieces[piece].count(old) == 1, (piece, old)
        mutated = dict(pieces)
        mutated[piece] = pieces[piece].replace(old, new)
        if run(source(mutated), tmp, f'mutant{i}'):
            sys.exit(f'FAIL: mutant "{what}" passed the test')
        print(f'mutant caught: {what}')
print('PASS: sync objects of 0 in opengl32')
