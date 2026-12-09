#!/usr/bin/env python3
"""DirectInput's input thread, as Wine 11.20 and 11.23 have it
(dlls/dinput/dinput_main.c; Wine 9eb4614ad7 and 9e6034969e):

1. The last user of the input thread waits for the thread to have cleaned up
   (an event it sets before it frees the module), not for the thread to end:
   a device released from another module's DllMain holds the loader lock, and
   the thread cannot end until DllMain returns.
2. Acquire, Unacquire and the stop send to the input thread with
   SendMessageTimeout(SMTO_BLOCK): the caller handles no message sent to its
   own windows meanwhile (Sudden Strike Gold crashed on one at start). The
   activation hook keeps SendMessage, as Wine does.

dinput is a Windows module: this reaches a game only as the fork's 32-bit
dinput8.dll and dinput.dll (tools/build-fork-dlls.sh); 64-bit games keep the
DLL repository's. Running dinput needs llvm-mingw and a PE tree
(check_dinput_callbacks.py), so this checks the source, and each mutant of it
must fail the same check."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[2]
main_c = (root / 'dlls/dinput/dinput_main.c').read_text()
build_script = (root / 'horizon-wine/tools/build-fork-dlls.sh').read_text()


def function(source, name):
    match = re.search(r'^[^\n;{}#]*\b' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    if not match:
        raise AssertionError(f'no {name}')
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos]


def check(source, script):
    assert 'static HANDLE stop_event;' in source
    thread = function(source, 'static DWORD WINAPI dinput_thread_proc')
    assert thread.index('DestroyWindow( di_em_win );') < thread.index('if (stop_event) SetEvent( stop_event );') < \
        thread.index('FreeLibraryAndExitThread( this_module, 0 );')
    remove = function(source, 'void input_thread_remove_user')
    assert remove.index('stop_event = CreateEventW( NULL, FALSE, FALSE, NULL )') < \
        remove.index('NOTIFY_THREAD_STOP, 0, SMTO_BLOCK, INFINITE, NULL );') < \
        remove.index('WaitForSingleObject( stop_event, INFINITE );') < remove.index('CloseHandle( stop_event );')
    assert 'WaitForSingleObject( dinput_thread' not in remove
    for name in ('void dinput_hooks_acquire_device', 'void dinput_hooks_unacquire_device'):
        body = function(source, name)
        assert 'SendMessageTimeoutW( di_em_win, INPUT_THREAD_NOTIFY, NOTIFY_REFRESH_DEVICES, 0, SMTO_BLOCK, INFINITE, ' \
               'NULL );' in body, name
        assert 'SendMessageW(' not in body, name
    assert source.count('SMTO_BLOCK') == 3
    # Delivered to 32-bit games by the fork's own modules.
    assert 'syswow64:dlls/dinput8/i386-windows/dinput8.dll:\n' in script
    assert 'syswow64:dlls/dinput/i386-windows/dinput.dll:\n' in script


check(main_c, build_script)
print('dinput: the input thread is waited for by its cleanup event; sends to it block other sent messages')

mutants = {
    'the thread handle waited for again':
        (main_c.replace('WaitForSingleObject( stop_event, INFINITE );', 'WaitForSingleObject( dinput_thread, INFINITE );'),
         build_script),
    'the event set after the module is freed':
        (main_c.replace('    if (stop_event) SetEvent( stop_event );\n\n', '').replace(
            'FreeLibraryAndExitThread( this_module, 0 );',
            'FreeLibraryAndExitThread( this_module, 0 );\n    if (stop_event) SetEvent( stop_event );'),
         build_script),
    'Acquire sends with SendMessage':
        (main_c.replace('SendMessageTimeoutW( di_em_win, INPUT_THREAD_NOTIFY, NOTIFY_REFRESH_DEVICES, 0, SMTO_BLOCK, '
                        'INFINITE, NULL );', 'SendMessageW( di_em_win, INPUT_THREAD_NOTIFY, NOTIFY_REFRESH_DEVICES, 0 );',
                        1), build_script),
    'the 32-bit dinput8.dll not built':
        (main_c, build_script.replace('syswow64:dlls/dinput8/i386-windows/dinput8.dll:\n', '')),
}
caught = 0
for what, (source, script) in mutants.items():
    assert (source, script) != (main_c, build_script), what
    try:
        check(source, script)
        print(f'MISSED: {what}')
    except (AssertionError, ValueError):
        caught += 1
        print(f'caught: {what}')
if caught != len(mutants):
    sys.exit(f'FAIL dinput input thread: mutants caught {caught} of {len(mutants)}')
print(f'mutants caught: {caught} of {len(mutants)}')
print('PASS dinput input thread')
