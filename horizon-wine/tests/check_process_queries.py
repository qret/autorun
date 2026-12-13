#!/usr/bin/env python3
"""The Horizon server answers get_process_info, get_process_debug_info,
get_process_image_name and get_process_vm_counters for its process, as
wineserver does, and process_in_job for a process outside every job: they were "unimplemented Horizon server request"s, so
NtQueryInformationProcess on an opened handle of the process was
STATUS_NOT_IMPLEMENTED for its image name, debug port, priority, session,
times and memory, and Ultimate ASI Loader in Stranglehold read through the
NULL it got. IsProcessInJob failed on the same NOT_IMPLEMENTED, and Chromium
(NW.js: Welcome to Elderfield) stops on that failure.

The wire layouts are compiled on the host against the offsets
server/request_handlers.h asserts for wineserver's, and the request numbers
are checked against include/wine/server_protocol.h's enum. The handlers and
the process handle check are cut out of dlls/ntdll/unix/horizon.c and run on
the host with dlls/ntdll/unix/horizon_process_info.h; process.c's own parts
are read. Each of a few mutants must fail.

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
header = (unix / 'horizon_process_info.h').read_text()
process = (unix / 'process.c').read_text()
protocol = (root / 'include/wine/server_protocol.h').read_text()
handlers = (root / 'server/request_handlers.h').read_text()
work = Path(tempfile.mkdtemp(prefix='process-queries-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'

ours = {
    'get_process_info_request': 'horizon_get_process_info_request',
    'get_process_info_reply': 'horizon_get_process_info_reply',
    'get_process_debug_info_request': 'horizon_get_process_info_request',
    'get_process_debug_info_reply': 'horizon_get_process_debug_info_reply',
    'get_process_image_name_request': 'horizon_get_process_image_name_request',
    'get_process_image_name_reply': 'horizon_get_process_image_name_reply',
    'get_process_vm_counters_request': 'horizon_get_process_info_request',
    'get_process_vm_counters_reply': 'horizon_get_process_vm_counters_reply',
    'process_in_job_request': 'horizon_process_in_job_request',
}


def layout_asserts():
    lines = []
    for wine, horizon_name in ours.items():
        found = 0
        for field, value in re.findall(r'C_ASSERT\( offsetof\(struct %s, (\w+)\) == (\d+) \);' % wine, handlers):
            lines.append(f'_Static_assert( offsetof(struct {horizon_name}, {field}) == {value}, "{wine} {field}" );')
            found += 1
        size = re.search(r'C_ASSERT\( sizeof\(struct %s\) == (\d+) \);' % wine, handlers)
        assert size and (found or wine.endswith('_request')), wine
        lines.append(f'_Static_assert( sizeof(struct {horizon_name}) == {size.group(1)}, "{wine} size" );')
    return '\n'.join(lines)


def cut(text, start):
    body = text[text.index(start):]
    return body[:body.index('\n}\n') + 3]


harness = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
typedef unsigned short WCHAR;
typedef unsigned long ULONG_PTR;
typedef struct { unsigned short Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
typedef struct { UNICODE_STRING ImagePathName; } RTL_USER_PROCESS_PARAMETERS;
typedef struct { RTL_USER_PROCESS_PARAMETERS *ProcessParameters; } PEB;
typedef struct { unsigned long long PeakVirtualSize, VirtualSize, PeakWorkingSetSize, WorkingSetSize,
                 PagefileUsage, PeakPagefileUsage; } VM_COUNTERS_EX;
#define HORIZON_STATUS_SUCCESS 0u
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_STATUS_INVALID_CID 0xc000000bu
#define HORIZON_STATUS_NO_MEMORY 0xc0000017u
#define HORIZON_STATUS_ACCESS_DENIED 0xc0000022u
#define HORIZON_STATUS_BUFFER_TOO_SMALL 0xc0000023u
#define HORIZON_STATUS_OBJECT_TYPE_MISMATCH 0xc0000024u
#define HORIZON_STATUS_PORT_NOT_SET 0xc0000353u
#define HORIZON_CURRENT_PROCESS_HANDLE 0xffffffffu
#define HORIZON_PROCESS_QUERY_LIMITED_INFORMATION 0x1000u
enum { HORIZON_SERVER_OBJECT_THREAD, HORIZON_SERVER_OBJECT_PROCESS };
struct horizon_server_request_header { int req; unsigned int request_size; unsigned int reply_size; };
struct horizon_server_reply_header { unsigned int error; unsigned int reply_size; };
struct horizon_server_object { int type; };
struct horizon_server_handle_entry { unsigned int handle, access; struct horizon_server_object *object; };
struct horizon_server_connection { int reply_fd; unsigned int pid; };
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_object thread_object = { HORIZON_SERVER_OBJECT_THREAD };
static struct horizon_server_object process_object = { HORIZON_SERVER_OBJECT_PROCESS };
static struct horizon_server_handle_entry entries[] = {
    { 0x10, 0x1000, &process_object }, { 0x14, 0x0400 | 0x1000, &process_object },
    { 0x18, 0x0001, &process_object }, { 0x1c, 0x1fffff, &thread_object } };
static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    for (unsigned int i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
        if (entries[i].handle == handle) return &entries[i];
    return NULL;
}
static unsigned char written[64 + 4096];
static size_t written_data;
static int horizon_server_write_reply( int fd, const void *reply, size_t reply_size, const void *data, size_t data_size )
{
    (void)fd;
    assert( reply_size <= 64 && data_size <= 4096 );
    memset( written, 0, sizeof(written) );
    memcpy( written, reply, reply_size );
    if (data_size) memcpy( written + 64, data, data_size );
    written_data = data_size;
    return 0;
}
static ULONG_PTR horizon_get_system_affinity_mask(void) { return 0x7; }
static unsigned short horizon_process_machine = 0x14c;
static long long horizon_server_process_start = 133000000000000000ll;
static PEB *peb;
static void horizon_fill_vm_counters( VM_COUNTERS_EX *pvmi )
{
    pvmi->VirtualSize = 300 << 20; pvmi->PeakVirtualSize = 310 << 20;
    pvmi->WorkingSetSize = pvmi->PagefileUsage = 200 << 20;
    pvmi->PeakWorkingSetSize = pvmi->PeakPagefileUsage = 210 << 20;
}
HEADER
LAYOUT
CUT
static void wide( WCHAR *out, const char *in ) { while ((*out++ = (unsigned char)*in++)); }
static int same( const WCHAR *got, unsigned int len, const char *want )
{
    if (len != strlen( want )) return 0;
    for (unsigned int i = 0; i < len; i++) if (got[i] != (unsigned char)want[i]) return 0;
    return 1;
}
static const struct horizon_get_process_image_name_reply *ask_name( struct horizon_server_connection *c,
                                                                     unsigned int handle, unsigned int pid,
                                                                     int win32, unsigned int max )
{
    struct horizon_get_process_image_name_request request = { { 11, 0, max }, handle, pid, win32 };
    horizon_server_handle_get_process_image_name( c, (const unsigned char *)&request );
    return (const void *)written;
}
int main(void)
{
    struct horizon_server_connection c = { 3, 0x20 };
    struct horizon_get_process_info_request request = { { 9, 0, 0 }, 0x10 };
    const struct horizon_get_process_info_reply *info = (const void *)written;
    const struct horizon_get_process_debug_info_reply *debug = (const void *)written;
    const struct horizon_get_process_vm_counters_reply *vm = (const void *)written;
    const struct horizon_get_process_image_name_reply *name;
    WCHAR out[64], path[64];
    RTL_USER_PROCESS_PARAMETERS params;
    PEB the_peb = { &params };
    struct horizon_process_memory_peaks peaks = { 0 };
    struct horizon_get_process_vm_counters_reply counters;

    /* The image name, from the PEB's DOS path. */
    wide( path, "Z:\\Games\\SH\\Binaries\\Stranglehold.exe" );
    assert( same( out, horizon_process_image_name( path, 37, 0, out, 64 ), "\\??\\Z:\\Games\\SH\\Binaries\\Stranglehold.exe" ) );
    assert( same( out, horizon_process_image_name( path, 37, 1, out, 64 ), "Z:\\Games\\SH\\Binaries\\Stranglehold.exe" ) );
    wide( path, "\\\\?\\unix\\game.exe" );
    assert( same( out, horizon_process_image_name( path, 17, 0, out, 64 ), "\\??\\unix\\game.exe" ) );
    assert( same( out, horizon_process_image_name( path, 17, 1, out, 64 ), "\\\\?\\unix\\game.exe" ) );
    out[0] = 'x';
    assert( horizon_process_image_name( path, 17, 0, out, 16 ) == 17 && out[0] == 'x' );
    assert( horizon_process_image_name( path, 0, 0, out, 64 ) == 0 );

    /* get_process_info: this process, as wineserver gives a running one. */
    horizon_server_handle_get_process_info( &c, (const unsigned char *)&request );
    assert( info->header.error == 0 && info->pid == 0x20 && info->ppid == 0 && info->affinity == 7 );
    assert( info->exit_code == 0x103 && info->priority == 2 && info->base_priority == 8 );
    assert( info->session_id == 1 && info->machine == 0x14c && info->start_time == 133000000000000000ll );
    request.handle = HORIZON_CURRENT_PROCESS_HANDLE;
    horizon_server_handle_get_process_info( &c, (const unsigned char *)&request );
    assert( info->header.error == 0 && info->pid == 0x20 );
    request.handle = 0x1c;
    horizon_server_handle_get_process_info( &c, (const unsigned char *)&request );
    assert( info->header.error == HORIZON_STATUS_OBJECT_TYPE_MISMATCH && !info->pid );
    request.handle = 0x18;
    horizon_server_handle_get_process_info( &c, (const unsigned char *)&request );
    assert( info->header.error == HORIZON_STATUS_ACCESS_DENIED );
    request.handle = 0x40;
    horizon_server_handle_get_process_info( &c, (const unsigned char *)&request );
    assert( info->header.error == HORIZON_STATUS_INVALID_HANDLE );

    /* get_process_debug_info: no debugger, so no port. */
    request.handle = 0x14;
    horizon_server_handle_get_process_debug_info( &c, (const unsigned char *)&request );
    assert( debug->header.error == HORIZON_STATUS_PORT_NOT_SET && !debug->debug && debug->debug_children == 1 );
    request.handle = 0x1c;
    horizon_server_handle_get_process_debug_info( &c, (const unsigned char *)&request );
    assert( debug->header.error == HORIZON_STATUS_OBJECT_TYPE_MISMATCH );

    /* get_process_vm_counters. */
    request.handle = 0x10;
    horizon_server_handle_get_process_vm_counters( &c, (const unsigned char *)&request );
    assert( vm->header.error == 0 && vm->working_set_size == 200 << 20 && vm->peak_virtual_size == 310 << 20 );
    request.handle = 0x40;
    horizon_server_handle_get_process_vm_counters( &c, (const unsigned char *)&request );
    assert( vm->header.error == HORIZON_STATUS_INVALID_HANDLE && !vm->working_set_size );
    horizon_process_vm_counters( &peaks, 200 << 20, 500 << 20, &counters );
    horizon_process_vm_counters( &peaks, 100 << 20, 50 << 20, &counters );
    assert( counters.working_set_size == 100 << 20 && counters.pagefile_usage == 100 << 20 );
    assert( counters.virtual_size == 100 << 20 && counters.peak_virtual_size == 500 << 20 );
    assert( counters.peak_working_set_size == 200 << 20 && counters.peak_pagefile_usage == 200 << 20 );

    /* get_process_image_name, by handle and by id. */
    wide( path, "Z:\\g\\a.exe" );
    params.ImagePathName.Buffer = path;
    params.ImagePathName.Length = params.ImagePathName.MaximumLength = 10 * sizeof(WCHAR);
    peb = &the_peb;
    name = ask_name( &c, 0x10, 0, 1, 128 );
    assert( name->header.error == 0 && name->len == 20 && name->header.reply_size == 20 && written_data == 20 );
    assert( same( (const WCHAR *)(written + 64), 10, "Z:\\g\\a.exe" ) );
    name = ask_name( &c, 0, 0x20, 0, 128 );
    assert( name->header.error == 0 && name->len == 28 && written_data == 28 );
    assert( same( (const WCHAR *)(written + 64), 14, "\\??\\Z:\\g\\a.exe" ) );
    name = ask_name( &c, 0, 0x24, 0, 128 );
    assert( name->header.error == HORIZON_STATUS_INVALID_CID && !written_data );
    name = ask_name( &c, 0x10, 0, 0, 20 );
    assert( name->header.error == HORIZON_STATUS_BUFFER_TOO_SMALL && name->len == 28 && !written_data );
    name = ask_name( &c, 0x1c, 0, 0, 128 );
    assert( name->header.error == HORIZON_STATUS_OBJECT_TYPE_MISMATCH && !written_data );
    params.ImagePathName.Length = 0;
    name = ask_name( &c, 0x10, 0, 0, 128 );
    assert( name->header.error == HORIZON_STATUS_INVALID_HANDLE && !written_data );
    /* process_in_job: in no job, after wineserver's handle checks. */
    {
        struct horizon_process_in_job_request job = { { 287, 0, 0 }, 0, HORIZON_CURRENT_PROCESS_HANDLE, { 0 } };
        const struct horizon_server_reply_header *answer = (const void *)written;

        horizon_server_handle_process_in_job( &c, (const unsigned char *)&job );
        assert( answer->error == HORIZON_STATUS_PROCESS_NOT_IN_JOB && answer->reply_size == 0 );
        job.process = 0x10;
        horizon_server_handle_process_in_job( &c, (const unsigned char *)&job );
        assert( answer->error == HORIZON_STATUS_PROCESS_NOT_IN_JOB );
        job.process = 0x1c;
        horizon_server_handle_process_in_job( &c, (const unsigned char *)&job );
        assert( answer->error == HORIZON_STATUS_OBJECT_TYPE_MISMATCH );
        job.process = 0x40;
        horizon_server_handle_process_in_job( &c, (const unsigned char *)&job );
        assert( answer->error == HORIZON_STATUS_INVALID_HANDLE );
        job.process = HORIZON_CURRENT_PROCESS_HANDLE;
        job.job = 0x14;
        horizon_server_handle_process_in_job( &c, (const unsigned char *)&job );
        assert( answer->error == HORIZON_STATUS_OBJECT_TYPE_MISMATCH );
        job.job = 0x44;
        horizon_server_handle_process_in_job( &c, (const unsigned char *)&job );
        assert( answer->error == HORIZON_STATUS_INVALID_HANDLE );
    }
    puts( "Process queries: info, debug port, image name, memory and job of this process, others refused, passed" );
    return 0;
}
'''

starts = ['static unsigned int horizon_server_check_process_handle(',
          'static int horizon_server_handle_get_process_info(',
          'static int horizon_server_handle_get_process_debug_info(',
          'static int horizon_server_handle_get_process_image_name(',
          'static int horizon_server_handle_get_process_vm_counters(',
          'static int horizon_server_handle_process_in_job(']


def run(name, horizon_text, header_text):
    tree = work / name
    tree.mkdir()
    source = (harness.replace('HEADER', header_text).replace('LAYOUT', layout_asserts())
              .replace('CUT', ''.join(cut(horizon_text, start) for start in starts)))
    (tree / 'test.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


def request_number(name):
    body = protocol[protocol.index('enum request\n{'):]
    body = body[:body.index('};')]
    names = re.findall(r'REQ_(\w+),', body)
    return names.index(name)


def wired(text):
    """The request numbers are wineserver's, and each goes to its handler."""
    for request in ('get_process_info', 'get_process_debug_info', 'get_process_image_name',
                    'get_process_vm_counters', 'process_in_job'):
        define = 'HORIZON_REQ_' + request.upper()
        number = re.search(r'#define %s (\d+)\n' % define, text)
        if not number or int(number.group(1)) != request_number(request):
            return False
        case = f'        case {define}:\n            status = horizon_server_handle_{request}( connection, message );'
        if text.count(case) != 1:
            return False
    return True


def process_side(text):
    """process.c: a handle's image information is the main image's once the
    server accepts the handle; fill_vm_counters asks the server's figures;
    an unanswered class is named in a verbose run."""
    image = text[text.index('    case ProcessImageInformation:'):]
    image = image[:image.index('    case ProcessCycleTime:')]
    switch = image[image.index('#ifdef __SWITCH__'):image.index('#endif')]
    vm = text[text.index('#elif defined(__SWITCH__)\n\n/* The Horizon server'):]
    vm = vm[:vm.index('#else')]
    tail = text[text.index('Unknown information class'):]
    tail = tail[:tail.index('    if (ret_len) *ret_len = len;\n    return ret;')]
    return ('SERVER_START_REQ( get_process_info )' in switch and 'if (ret) break;' in switch and
            switch.index('if (ret) break;') < switch.index('memcpy( info, &main_image_info') and
            'horizon_fill_vm_counters( pvmi );' in vm and
            'ret == STATUS_NOT_IMPLEMENTED || ret == STATUS_INVALID_INFO_CLASS' in tail and
            '[PROCINFO] NtQueryInformationProcess class %u' in tail and 'wine_nx_runtime_verbose &&' in tail)


result = run('original', horizon, header)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert wired(horizon)
assert process_side(process)
assert horizon.count('if (request->pid != connection->pid) reply.header.error = HORIZON_STATUS_INVALID_CID;') == 1, \
    'open_process must still refuse other processes'
print('request numbers, dispatch and process.c parts found')

mutants = {
    'a thread handle taken for the process': (
        'horizon', 'else if (entry->object->type != HORIZON_SERVER_OBJECT_PROCESS) status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;\n'
                   '    else if (!(entry->access & HORIZON_PROCESS_QUERY_LIMITED_INFORMATION))',
        'else if (!(entry->access & HORIZON_PROCESS_QUERY_LIMITED_INFORMATION))'),
    'any process id named': ('horizon', 'request->pid == connection->pid ? 0 : HORIZON_STATUS_INVALID_CID',
                             '0 ? 0 : HORIZON_STATUS_INVALID_CID'),
    'a name past the buffer': ('horizon', 'if (reply.len > request->header.reply_size)', 'if (0)'),
    'a debugger reported': ('horizon', '        reply.header.error = HORIZON_STATUS_PORT_NOT_SET;\n', ''),
    'the drive path keeps its prefix': ('header', "    if (win32 && body_len > 2 && body[1] == ':') prefix_len = 0;\n", ''),
    'no peaks kept': ('header', '    if (program > peaks->working_set) peaks->working_set = program;\n', ''),
    'a process in a job': ('horizon', 'if (!reply.error) reply.error = HORIZON_STATUS_PROCESS_NOT_IN_JOB;',
                           'if (!reply.error) reply.error = 0x124;'),
    'in-job asked of any handle': ('horizon', 'if (!(reply.error = horizon_server_check_process_handle( request->process )) && request->job)',
                                   'if (!(reply.error = 0) && request->job)'),
    'a job handle taken for a job': ('horizon', '? HORIZON_STATUS_OBJECT_TYPE_MISMATCH\n', '? 0\n'),
    'a reply field moved': ('header', '    unsigned int session_id;\n    int exit_code;',
                            '    int exit_code;\n    unsigned int session_id;'),
}
for name, (where, old, new) in mutants.items():
    text = horizon if where == 'horizon' else header
    assert text.count(old) == 1, name
    result = run(name.replace(' ', '-'), text.replace(old, new) if where == 'horizon' else horizon,
                 text.replace(old, new) if where == 'header' else header)
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'image name request numbered as the next': ('#define HORIZON_REQ_GET_PROCESS_IMAGE_NAME 11\n',
                                                '#define HORIZON_REQ_GET_PROCESS_IMAGE_NAME 12\n'),
    'in-job not dispatched': ('            status = horizon_server_handle_process_in_job( connection, message );\n', ''),
    'in-job numbered as wineserver\'s next': ('#define HORIZON_REQ_PROCESS_IN_JOB 287\n', '#define HORIZON_REQ_PROCESS_IN_JOB 288\n'),
    'vm counters not dispatched': ('            status = horizon_server_handle_get_process_vm_counters( connection, message );\n',
                                   '            status = horizon_server_handle_get_process_info( connection, message );\n'),
}.items():
    assert horizon.count(old) == 1, name
    assert not wired(horizon.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'any handle given the main image': ('                    if (ret) break;\n                }\n                memcpy',
                                        '                }\n                memcpy'),
    'the class not named': ('[PROCINFO] NtQueryInformationProcess class %u', '[PROCINFO] NtQueryInformationProcess'),
}.items():
    assert process.count(old) == 1, name
    assert not process_side(process.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Process queries check passed; scratch in {work}')
