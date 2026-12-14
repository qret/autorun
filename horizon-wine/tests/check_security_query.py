#!/usr/bin/env python3
"""The Horizon server answers get_security_object as wineserver answers it for
an object without a security descriptor: success and sd_len 0, after the
handle and its rights are checked (dlls/ntdll/unix/horizon.c,
horizon_server_handle_get_security_object; horizon_file_access.h,
horizon_security_get_access). It was an unimplemented request, so
NtQuerySecurityObject -- GetSecurityInfo, GetKernelObjectSecurity,
GetFileSecurity, GetUserObjectSecurity -- failed for every game, and
Chromium's sandbox (NW.js: Welcome to Elderfield) stopped on the DACL of
its window station.

The wire layouts are compiled on the host against the offsets
server/request_handlers.h asserts for wineserver's, the request number is
checked against include/wine/server_protocol.h's enum, the handler is cut out
of horizon.c and run on the host with the header, and ntdll's
NtQuerySecurityObject is read for the empty descriptor it makes of sd_len 0.
Each of a few mutants must fail.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
horizon = (unix / 'horizon.c').read_text()
header = (unix / 'horizon_file_access.h').read_text()
security = (unix / 'security.c').read_text()
wine_server = (root / 'server/handle.c').read_text()
protocol = (root / 'include/wine/server_protocol.h').read_text()
handlers = (root / 'server/request_handlers.h').read_text()
work = Path(tempfile.mkdtemp(prefix='security-query-', dir=os.environ.get('TMPDIR')))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

ours = {
    'get_security_object_request': 'horizon_get_security_object_request',
    'get_security_object_reply': 'horizon_get_security_object_reply',
}


def layout_asserts():
    lines = []
    for wine, name in ours.items():
        found = re.findall(r'C_ASSERT\( offsetof\(struct %s, (\w+)\) == (\d+) \);' % wine, handlers)
        assert found, wine
        for field, value in found:
            lines.append(f'_Static_assert( offsetof(struct {name}, {field}) == {value}, "{wine} {field}" );')
        size = re.search(r'C_ASSERT\( sizeof\(struct %s\) == (\d+) \);' % wine, handlers)
        lines.append(f'_Static_assert( sizeof(struct {name}) == {size.group(1)}, "{wine} size" );')
    return '\n'.join(lines)


def cut(text, start):
    body = text[text.index(start):]
    return body[:body.index('\n}\n') + 3]


def struct(text, name):
    body = text[text.index(f'struct {name}\n{{'):]
    return body[:body.index('};') + 2]


harness = r'''
#include <assert.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#define HORIZON_STATUS_SUCCESS 0u
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_STATUS_ACCESS_DENIED 0xc0000022u
#define HORIZON_CURRENT_THREAD_HANDLE 0xfffffffeu
#define HORIZON_CURRENT_PROCESS_HANDLE 0xffffffffu
enum { HORIZON_SERVER_OBJECT_THREAD, HORIZON_SERVER_OBJECT_PROCESS, HORIZON_SERVER_OBJECT_FILE,
       HORIZON_SERVER_OBJECT_WINSTATION, HORIZON_SERVER_OBJECT_EVENT };
struct horizon_server_request_header { int req; unsigned int request_size; unsigned int reply_size; };
struct horizon_server_reply_header { unsigned int error; unsigned int reply_size; };
struct horizon_server_object { int type; unsigned int file_access; };
struct horizon_server_handle_entry { unsigned int handle, access; struct horizon_server_object *object; };
struct horizon_server_connection { int reply_fd; };
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
/* GENERIC_READ mapped (horizon_file_map_access), FILE_READ_DATA alone; a
 * winstation and an event, whose rights the server does not record. */
static struct horizon_server_object file_read = { HORIZON_SERVER_OBJECT_FILE, 0x00120089u };
static struct horizon_server_object file_data = { HORIZON_SERVER_OBJECT_FILE, 0x00000001u };
static struct horizon_server_object file_sacl = { HORIZON_SERVER_OBJECT_FILE, 0x01120089u };
static struct horizon_server_object process = { HORIZON_SERVER_OBJECT_PROCESS, 0 };
static struct horizon_server_object thread = { HORIZON_SERVER_OBJECT_THREAD, 0 };
static struct horizon_server_object winstation = { HORIZON_SERVER_OBJECT_WINSTATION, 0 };
static struct horizon_server_object event = { HORIZON_SERVER_OBJECT_EVENT, 0 };
static struct horizon_server_handle_entry entries[] = {
    { 0x10, 0, &file_read }, { 0x14, 0, &file_data }, { 0x18, 0, &file_sacl },
    { 0x1c, 0x001fffffu, &process }, { 0x20, 0x1000u, &process },
    { 0x24, 0x00020048u, &thread }, { 0x28, 0x0040u, &thread },
    { 0x2c, 0, &winstation }, { 0x30, 0, &event } };
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    assert( pthread_mutex_trylock( &horizon_server_objects_mutex ) );   /* held */
    for (unsigned int i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
        if (entries[i].handle == handle) return &entries[i];
    return NULL;
}
static unsigned char written[64];
static size_t written_data;
static int horizon_server_write_reply( int fd, const void *reply, size_t reply_size, const void *data, size_t data_size )
{
    (void)fd; (void)data;
    assert( reply_size <= sizeof(written) );
    memset( written, 0xcc, sizeof(written) );
    memcpy( written, reply, reply_size );
    written_data = data_size;
    return 0;
}
static unsigned int traced;
static char trace_line[512];
static void wine_nx_runtime_trace( const char *line )
{
    traced++;
    snprintf( trace_line, sizeof(trace_line), "%s", line );
}
@@HEADER@@
@@REQUEST@@
@@REPLY@@
@@LAYOUT@@
@@CUT@@
static const struct horizon_get_security_object_reply *ask( unsigned int handle, unsigned int info )
{
    struct horizon_server_connection c = { 3 };
    struct horizon_get_security_object_request request;

    memset( &request, 0, sizeof(request) );
    request.header.req = 234;
    request.header.reply_size = 512;
    request.handle = handle;
    request.security_info = info;
    horizon_server_handle_get_security_object( &c, (const unsigned char *)&request );
    assert( !pthread_mutex_trylock( &horizon_server_objects_mutex ) );   /* let go */
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return (const void *)written;
}
#define OWNER 0x1u
#define GROUP 0x2u
#define DACL 0x4u
#define SACL 0x8u
#define LABEL 0x10u
int main(void)
{
    const struct horizon_get_security_object_reply *r;

    /* Chromium's sandbox: the DACL of its window station. */
    r = ask( 0x2c, DACL );
    assert( r->header.error == 0 && r->sd_len == 0 && r->header.reply_size == 0 && !written_data );
    assert( traced == 1 && strstr( trace_line, "[SECURITY] first get_security_object: handle=0000002c info=4 "
                                               "status=00000000" ) );
    /* GetSecurityInfo of an event, owner to DACL; the label. */
    r = ask( 0x30, OWNER | GROUP | DACL );
    assert( r->header.error == 0 && r->sd_len == 0 );
    r = ask( 0x30, LABEL );
    assert( r->header.error == 0 && r->sd_len == 0 );
    /* GetFileSecurity: a file opened with GENERIC_READ (READ_CONTROL in it)... */
    r = ask( 0x10, OWNER | GROUP | DACL );
    assert( r->header.error == 0 && r->sd_len == 0 );
    /* ...one opened for its data alone, not; the SACL only with its right. */
    r = ask( 0x14, DACL );
    assert( r->header.error == HORIZON_STATUS_ACCESS_DENIED && r->sd_len == 0 );
    r = ask( 0x10, DACL | SACL );
    assert( r->header.error == HORIZON_STATUS_ACCESS_DENIED );
    r = ask( 0x18, DACL | SACL );
    assert( r->header.error == 0 );
    /* Processes and threads by the rights their handles were given. */
    r = ask( 0x1c, OWNER | DACL );
    assert( r->header.error == 0 );
    r = ask( 0x20, DACL );
    assert( r->header.error == HORIZON_STATUS_ACCESS_DENIED );
    r = ask( 0x24, DACL );
    assert( r->header.error == 0 );
    r = ask( 0x28, DACL );
    assert( r->header.error == HORIZON_STATUS_ACCESS_DENIED );
    /* The pseudo-handles of this process and thread have every right. */
    r = ask( HORIZON_CURRENT_PROCESS_HANDLE, DACL );
    assert( r->header.error == 0 && r->sd_len == 0 );
    r = ask( HORIZON_CURRENT_THREAD_HANDLE, OWNER );
    assert( r->header.error == 0 );
    /* A handle that is not one. */
    r = ask( 0x44, DACL );
    assert( r->header.error == HORIZON_STATUS_INVALID_HANDLE && r->sd_len == 0 );
    /* Said once in the run. */
    assert( traced == 1 );
    puts( "get_security_object: an empty descriptor for each object, rights checked where kept, said once" );
    return 0;
}
'''


def run(name, horizon_text, header_text):
    tree = work / name
    tree.mkdir()
    source = (harness.replace('@@HEADER@@', header_text)
              .replace('@@REQUEST@@', struct(horizon_text, 'horizon_get_security_object_request'))
              .replace('@@REPLY@@', struct(horizon_text, 'horizon_get_security_object_reply'))
              .replace('@@LAYOUT@@', layout_asserts())
              .replace('@@CUT@@', cut(horizon_text, 'static int horizon_server_handle_get_security_object(')))
    (tree / 'test.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', '-pthread', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


def request_number(name):
    body = protocol[protocol.index('enum request\n{'):]
    body = body[:body.index('};')]
    return re.findall(r'REQ_(\w+),', body).index(name)


def wired(text):
    """The request number is wineserver's, and it goes to its handler."""
    number = re.search(r'#define HORIZON_REQ_GET_SECURITY_OBJECT (\d+)\n', text)
    case = ('        case HORIZON_REQ_GET_SECURITY_OBJECT:\n'
            '            status = horizon_server_handle_get_security_object( connection, message );')
    return (bool(number) and int(number.group(1)) == request_number('get_security_object') and
            text.count(case) == 1 and
            'HORIZON_REQ_GET_SECURITY_OBJECT == REQ_get_security_object' in text)


# What the handler stands on: wineserver's answer for an object with no
# descriptor, and ntdll's empty descriptor of it.
server_get = wine_server[wine_server.index('DECL_HANDLER(get_security_object)'):]
server_get = server_get[:server_get.index('\n}\n')]
assert 'unsigned int access = READ_CONTROL;' in server_get and 'access |= ACCESS_SYSTEM_SECURITY;' in server_get
assert 'if (sd)' in server_get and 'reply->sd_len =' in server_get[server_get.index('if (sd)'):]
query = security[security.index('NTSTATUS WINAPI NtQuerySecurityObject('):]
query = query[:query.index('\n}\n')]
assert 'if (!buffer_size) memset( sd, 0, sizeof(*sd) );' in query
assert 'psd->Control = sd->control | SE_SELF_RELATIVE;' in query

result = run('original', horizon, header)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
assert wired(horizon)
print('request number, dispatch, wineserver\'s answer and ntdll\'s empty descriptor found')

mutants = {
    'any handle taken': ('horizon', '            reply.header.error = HORIZON_STATUS_INVALID_HANDLE;\n', '            ;\n'),
    'a file\'s rights not checked': ('horizon', 'case HORIZON_SERVER_OBJECT_FILE: granted = entry->object->file_access; break;',
                                     'case HORIZON_SERVER_OBJECT_FILE: granted = needed; break;'),
    'a process\'s rights not checked': ('horizon', '            case HORIZON_SERVER_OBJECT_PROCESS:\n', ''),
    'rights refused where none are kept': ('horizon', '            default: granted = needed; break;',
                                           '            default: granted = 0; break;'),
    'the pseudo-handles refused': ('horizon', 'if (request->handle != HORIZON_CURRENT_PROCESS_HANDLE && '
                                              'request->handle != HORIZON_CURRENT_THREAD_HANDLE)', 'if (1)'),
    'said at every request': ('horizon', 'if (!__atomic_exchange_n( &said, 1, __ATOMIC_RELAXED ))', 'if (1)'),
    'a descriptor length with no descriptor': (
        'horizon', '    memset( &reply, 0, sizeof(reply) );\n    if (request->handle != HORIZON_CURRENT_PROCESS_HANDLE',
        '    memset( &reply, 0, sizeof(reply) );\n    reply.sd_len = 20;\n'
        '    if (request->handle != HORIZON_CURRENT_PROCESS_HANDLE'),
    'no READ_CONTROL asked': ('header', 'return 0x00020000u | (security_info & 0x8u ? 0x01000000u : 0);',
                              'return 0x00000000u | (security_info & 0x8u ? 0x01000000u : 0);'),
    'the SACL without its right': ('header', 'return 0x00020000u | (security_info & 0x8u ? 0x01000000u : 0);',
                                   'return 0x00020000u | (security_info & 0x8u ? 0x00000000u : 0);'),
    'a reply field moved': ('horizon', '    struct horizon_server_reply_header header;\n    unsigned int sd_len;\n    char pad[4];',
                            '    struct horizon_server_reply_header header;\n    char pad[4];\n    unsigned int sd_len;'),
}
for name, (where, old, new) in mutants.items():
    text = horizon if where == 'horizon' else header
    assert text.count(old) == 1, f'{name}: {text.count(old)} matches'
    result = run(re.sub(r'\W+', '-', name), text.replace(old, new) if where == 'horizon' else horizon,
                 text.replace(old, new) if where == 'header' else header)
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'not dispatched': ('            status = horizon_server_handle_get_security_object( connection, message );\n', ''),
    'numbered as wineserver\'s next': ('#define HORIZON_REQ_GET_SECURITY_OBJECT 234\n',
                                       '#define HORIZON_REQ_GET_SECURITY_OBJECT 235\n'),
}.items():
    assert horizon.count(old) == 1, name
    assert not wired(horizon.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Security query check passed; scratch in {work}')
