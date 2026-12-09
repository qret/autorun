#!/usr/bin/env python3
"""Raw input reads its device list again only when the registry says the
devices may have changed (dlls/win32u/rawinput.c, rawinput_update_device_list;
Wine c63da7c412, wine-11.22).

Before, GetRawInputDeviceList read the whole of DeviceClasses every 2 s it was
asked, and RegisterRawInputDevices and an unknown device handle every time.
Now the first call opens DeviceClasses, makes an event and asks for a
notification of a change anywhere below it (NtNotifyChangeKey, the subtree,
names and values); a later call reads the list again only once that event is
set, and asks again then. The Horizon registry signals a subtree notification
on a change below the key (horizon_registry.h, horizon_reg_touch; tested in
tests/horizon_registry.c).

The function is cut out of rawinput.c and run against stubs: first call reads
and arms, calls with nothing changed read nothing however late, a change gives
exactly one more reading and one more request, no DeviceClasses key reads
nothing and is tried again. Then each mutant of the function must fail."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
rawinput = (root / 'dlls/win32u/rawinput.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def function(source, name):
    match = re.search(r'^static [^\n;{}]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos]


update = function(rawinput, 'rawinput_update_device_list')
assert 'static HKEY device_classes_key;' in rawinput and 'static HANDLE device_classes_changed_event;' in rawinput
assert re.search(r"'C','l','a','s','s','e','s',0\s*\};", rawinput), 'DeviceClasses without a trailing backslash'
# Every caller takes the new form, none forces a reading any more.
assert not re.search(r'rawinput_update_device_list\(\s*(TRUE|FALSE)\s*\)', rawinput)
assert rawinput.count('rawinput_update_device_list();') == 3

prelude = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wine/list.h"
typedef unsigned short WCHAR;
typedef void *HANDLE, *HKEY;
typedef unsigned int NTSTATUS, DWORD, UINT;
typedef int BOOL;
typedef union { long long QuadPart; } LARGE_INTEGER;
typedef struct { int unused; } OBJECT_ATTRIBUTES;
typedef struct { NTSTATUS Status; } IO_STATUS_BLOCK;
#define FALSE 0
#define TRUE 1
#define STATUS_TIMEOUT 0x102
#define STATUS_PENDING 0x103
#define EVENT_ALL_ACCESS 0x1f0003
#define SynchronizationEvent 1
#define REG_NOTIFY_CHANGE_NAME 1
#define REG_NOTIFY_CHANGE_LAST_SET 4
#define RIM_TYPEMOUSE 0
#define RIM_TYPEKEYBOARD 1
#define RIM_TYPEHID 2
#define TRACE(...) do {} while (0)
#define WARN(...) do {} while (0)
#define ERR(...) do { errors++; } while (0)
#define InitializeObjectAttributes(a, b, c, d, e) memset( (a), 0, sizeof(*(a)) )
static int errors, opens, events, arms, reads, key_there = 1, changed;
static const WCHAR device_classesW[] = u"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\DeviceClasses";
static const WCHAR guid_devinterface_hidW[] = u"{hid}", guid_devinterface_mouseW[] = u"{mouse}",
                   guid_devinterface_keyboardW[] = u"{keyboard}";
static HKEY device_classes_key;
static HANDLE device_classes_changed_event;
struct device { struct list entry; HANDLE file; void *data; };
static struct list devices = LIST_INIT( devices );
static size_t wide_len( const WCHAR *s ) { size_t n = 0; while (s[n]) n++; return n; }
#define wcslen wide_len
static HKEY reg_open_key( HKEY root, const WCHAR *name, unsigned int size )
{
    assert( !root && size == wide_len( device_classesW ) * sizeof(WCHAR) && name == device_classesW );
    opens++;
    return key_there ? (HKEY)0x40 : NULL;
}
static NTSTATUS NtCreateEvent( HANDLE *event, unsigned int access, OBJECT_ATTRIBUTES *attr, int type, BOOL state )
{
    assert( access == EVENT_ALL_ACCESS && attr && type == SynchronizationEvent && !state );
    events++;
    *event = (HANDLE)0x80;
    return 0;
}
static NTSTATUS NtWaitForSingleObject( HANDLE event, BOOL alertable, const LARGE_INTEGER *timeout )
{
    assert( event == (HANDLE)0x80 && !alertable && timeout && !timeout->QuadPart );
    if (!changed) return STATUS_TIMEOUT;
    changed = 0;  /* an auto-reset event */
    return 0;
}
static NTSTATUS NtNotifyChangeKey( HKEY key, HANDLE event, void *apc, void *context, IO_STATUS_BLOCK *io,
                                   unsigned int filter, BOOL subtree, void *buffer, unsigned int length, BOOL async )
{
    assert( key == (HKEY)0x40 && event == (HANDLE)0x80 && !apc && !context && io );
    assert( filter == (REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET) && subtree && !buffer && !length && async );
    arms++;
    return STATUS_PENDING;
}
static void NtClose( HANDLE handle ) { (void)handle; }
static void enumerate_devices( DWORD type, const WCHAR *class )
{
    struct device *device = calloc( 1, sizeof(*device) );
    (void)class;
    if (type == RIM_TYPEHID) reads++;
    list_add_tail( &devices, &device->entry );
}
'''

test_main = r'''
int main(void)
{
    /* No DeviceClasses yet: nothing read, nothing armed, tried again next time. */
    key_there = 0;
    rawinput_update_device_list();
    assert( opens == 1 && !events && !arms && !reads && !device_classes_key );
    key_there = 1;
    rawinput_update_device_list();
    assert( opens == 2 && events == 1 && arms == 1 && reads == 1 && list_count( &devices ) == 3 );
    /* Nothing changed: however often asked, the list stands. */
    for (int i = 0; i < 1000; i++) rawinput_update_device_list();
    assert( opens == 2 && events == 1 && arms == 1 && reads == 1 && list_count( &devices ) == 3 );
    /* A change below DeviceClasses: read once more, and asked again. */
    changed = 1;
    rawinput_update_device_list();
    rawinput_update_device_list();
    assert( opens == 2 && events == 1 && arms == 2 && reads == 2 && list_count( &devices ) == 3 && !errors );
    puts( "rawinput: read once, again only after a change below DeviceClasses" );
    return 0;
}
'''


def run(name, body, work):
    src = work / f'{name}.c'
    src.write_text(prelude + body + test_main)
    exe = work / name
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-I', str(root / 'include'), str(src), '-o', str(exe)], capture_output=True, text=True)
    if built.returncode:
        return built
    return subprocess.run([str(exe)], capture_output=True, text=True,
                          env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


mutants = {
    'read every time (no early return)':
        update.replace('== STATUS_TIMEOUT) return;', '== STATUS_TIMEOUT) {}'),
    'not asked again after a change':
        update.replace('if ((status = NtNotifyChangeKey(', 'if (!device_classes_key && (status = NtNotifyChangeKey('),
    'only DeviceClasses itself watched':
        update.replace('REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, TRUE,',
                       'REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, FALSE,'),
    'the old list kept on a reading':
        update.replace('list_remove( &device->entry );', 'continue;'),
}

work = Path(tempfile.mkdtemp(prefix='rawinput-rescan-', dir=os.environ.get('TMPDIR')))
try:
    good = run('good', update, work)
    if good.returncode:
        sys.exit(f'FAIL rawinput rescan:\n{good.stdout}{good.stderr}')
    print(good.stdout.strip())
    caught = 0
    for what, body in mutants.items():
        assert body != update, what
        result = run('mutant', body, work)
        if result.returncode:
            caught += 1
            print(f'caught: {what}')
        else:
            print(f'MISSED: {what}')
    if caught != len(mutants):
        sys.exit(f'FAIL rawinput rescan: mutants caught {caught} of {len(mutants)}')
    print(f'mutants caught: {caught} of {len(mutants)}')
    print('PASS rawinput rescan')
finally:
    shutil.rmtree(work, ignore_errors=True)
