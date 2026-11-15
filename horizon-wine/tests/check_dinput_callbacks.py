#!/usr/bin/env python3
"""DirectInput 8 for a 32-bit game with the Switch pad, run as a 32-bit Windows
process (tests/dinput_callbacks.c): Wine's dinput.c, ansi.c, device.c and
data_formats.c and Autorun's joystick_nx.c are built as the PE tree builds
dinput8.dll for i386 (-O2, frame pointers, llvm-mingw), and the game's
callbacks are WINAPI, cdecl (The Wolf Among Us), take a third argument off or
keep no register. Each case must pass and say what the log would; the pad must
be shown as Windows shows an Xbox 360 pad through HID. Then each of a few
mutants must fail, the first as The Wolf Among Us failed: a return into the
stack, which is not executable (DEP).

Needs llvm-mingw (WINE_NX_LLVM_MINGW, or the one build.sh fetches into
horizon-wine/toolchains), the PE tree build-amd64-components.sh configures
(WINE_NX_PE_BUILD_DIR, for its generated headers), and a way to run a 32-bit
Windows program: Windows itself, or WSL, which hands it to Windows.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
horizon_wine = root / 'horizon-wine'
pe = Path(os.environ.get('WINE_NX_PE_BUILD_DIR') or horizon_wine / 'build-wine-amd64-pe')
llvm = os.environ.get('WINE_NX_LLVM_MINGW')
if not llvm:
    found = sorted((horizon_wine / 'toolchains').glob('llvm-mingw-*/bin/i686-w64-mingw32-clang'))
    llvm = str(found[-1].parents[1]) if found else ''
clang = Path(llvm) / 'bin/i686-w64-mingw32-clang'
if not clang.exists() or not (pe / 'include/objidl.h').exists():
    sys.exit(f'needs llvm-mingw ({clang}) and a configured PE tree ({pe}); see the docstring')

sources = {name: (root / 'dlls/dinput' / name).read_text() for name in
           ('dinput.c', 'ansi.c', 'device.c', 'data_formats.c', 'joystick_nx.c', 'joystick_hid.c')}
headers = {name: (root / 'dlls/dinput' / name).read_text() for name in ('dinput_private.h', 'device_private.h')}
work = Path(tempfile.mkdtemp(prefix='dinput-callbacks-'))

# The application's callbacks called straight, without the wrapper, where no
# case here reaches (EnumEffects, EnumCreatedEffectObjects of a HID device).
for name, pattern in (('ansi.c', r'params->callback\('), ('device.c', r'[^_]callback\( &info'),
                      ('device.c', r'params->callback\( instance'), ('dinput.c', r'= callback\('),
                      ('joystick_hid.c', r'[^_]callback\( &effect')):
    assert not re.search(pattern, sources[name]), f'{name} calls a callback of the program straight'

# As the PE tree compiles dinput8's sources for i386 (its compile_commands.json).
pe_flags = ['-D__STDC__', '-D_UCRT', '-D__WINESRC__', '-DDIRECTINPUT_VERSION=0x0800', '-D__WINE_PE_BUILD', '-Wall',
            '-target', 'i686-windows', '--no-default-config', '-fno-strict-aliasing', '-ffunction-sections',
            '-ffp-exception-behavior=maytrap', '-fms-hotpatch', '-fno-omit-frame-pointer', '-mlong-double-64',
            '-msse2', '-fasync-exceptions', '-O2', f'-I{pe / "dlls/dinput8"}', f'-I{root / "dlls/dinput8"}',
            f'-I{{tree}}', f'-I{pe / "include"}', f'-I{root / "include"}', f'-I{root / "include/msvcrt"}']
# joystick_nx's registry and cfgmgr32 calls go to the test's.
fakes = ['RegCreateKeyExW', 'RegSetValueExW', 'RegCloseKey', 'RegDeleteKeyW', 'HidD_GetHidGuid',
         'CM_Get_Device_Interface_List_SizeW', 'CM_Get_Device_Interface_ListW']
cases = ['enum-a-winapi', 'enum-a-cdecl', 'enum-w-cdecl', 'enum-a-takes-three', 'enum-w-keeps-no-register',
         'device', 'semantics-a-cdecl']


def build(name, changed):
    tree = work / name
    tree.mkdir()
    for path, text in {**sources, **headers, **changed}.items():
        (tree / path).write_text(text)
    objects = []
    for source in ('dinput.c', 'ansi.c', 'device.c', 'data_formats.c', 'joystick_nx.c'):
        extra = []
        if source == 'joystick_nx.c':
            extra = [f'-D{fake}=fake_{fake}' for fake in fakes]
        flags = [flag.replace('{tree}', str(tree)) for flag in pe_flags]
        obj = tree / (source[:-2] + '.o')
        subprocess.run([str(clang), *flags, *extra, '-c', str(tree / source), '-o', str(obj)], check=True)
        objects.append(str(obj))
    test = tree / 'dinput_callbacks.o'
    subprocess.run([str(clang), '-O1', '-Wall', '-c', str(horizon_wine / 'tests/dinput_callbacks.c'), '-o', str(test)],
                   check=True)
    exe = tree / 'dinput_callbacks.exe'
    subprocess.run([str(clang), str(test), *objects, '-o', str(exe), '-ldxguid', '-luuid', '-lole32'], check=True)
    return exe


def run(exe, case):
    result = subprocess.run([str(exe), case], capture_output=True, text=True, timeout=60)
    return result.returncode, result.stdout.replace('\r', '')


exe = build('fixed', {})
for case in cases:
    code, out = run(exe, case)
    print(f'{case}: {out.strip()}')
    assert code == 0 and f'passed {case}' in out, out
    shown = re.findall(r'^\[DINPUT\] the program is shown .*$', out, re.M)
    if case != 'device':
        assert len(shown) == 1 and '"Controller (XBOX 360 For Windows)" VID_045E&PID_028E, type 0x00010215, usage 01:05' \
            in shown[0] and 'from the Switch pad (joystick_nx)' in shown[0], out
    note = re.findall(r'^\[DINPUT\] the program\'s callback at (\S+) left (-?\d+) bytes.*$', out, re.M)
    left = {'enum-a-cdecl': '8', 'enum-w-cdecl': '8', 'enum-a-takes-three': '-4', 'device': '8',
            'semantics-a-cdecl': '20'}.get(case)
    assert [n[1] for n in note] == ([left] if left else []), (case, note)
    assert not note or note[0][0].startswith('dinput_callbacks.exe+'), note
print('the fixed build passed every case')

# The target is i686-windows, MSVC's environment, so _MSC_VER is defined and
# the wrappers built are the __declspec(naked) ones (dinput.c).
mutants = {
    # what shipped: The Wolf Among Us's crash
    'EnumDevicesA calls the callback straight': ('ansi.c', 'enum-a-cdecl',
        'return enum_callback_wrapper( params->callback, &instance_a, params->ref );',
        'return params->callback( &instance_a, params->ref );', 2),
    'stack not put back': ('dinput.c', 'enum-w-cdecl', '    done:\n        lea esp, [ebp-12]\n', '    done:\n', 2),
    'registers not kept': ('dinput.c', 'enum-w-keeps-no-register',
        '        push ebx\n        push esi\n        push edi\n', '        push 0\n        push 0\n        push 0\n', 2),
    # (device.c's wrapper serves W callers, whom the text check above covers:
    # ansi.c's EnumObjectsA callback is WINAPI and wraps the game's itself.)
    'semantics callback called straight': ('ansi.c', 'semantics-a-cdecl',
        'return enum_callback_wrapper5( params->callback, &instance_a, iface_a, flags, remaining, params->ref );',
        'return params->callback( &instance_a, iface_a, flags, remaining, params->ref );', 1),
    'Xbox name as before': ('joystick_nx.c', 'enum-a-winapi', 'L"Controller (XBOX 360 For Windows)"',
                            'L"Controller (Xbox 360 for Windows)"', 1),
    'axes named Axis n': ('joystick_nx.c', 'device', 'L"X Rotation"', 'L"Axis 3"', 1),
    'path of any HID device': ('joystick_nx.c', 'device', 'if (!wcsstr( upper, L"VID_045E&PID_028E&IG_" ) ||',
                               'if (', 1),
    'no path': ('joystick_nx.c', 'device', '    case (DWORD_PTR)DIPROP_GUIDANDPATH:\n', '    case 0x7fff:\n', 1),
}
for name, (path, case, old, new, count) in mutants.items():
    text = {**sources, **headers}[path]
    assert text.count(old) == count, (name, text.count(old))
    exe = build(re.sub(r'\W+', '-', name), {path: text.replace(old, new)})
    code, out = run(exe, case)
    assert code != 0, f'mutant survived: {name}\n{out}'
    print(f'mutant fails as it should: {name}: {out.strip().splitlines()[-1]}')
    if name == 'EnumDevicesA calls the callback straight':
        # into the caller's stack, as Fables.exe went (params=2: 8 ...)
        assert 'params=8:' in out and 'eip on the stack' in out, out
print(f'DirectInput callbacks check passed; scratch in {work}')
