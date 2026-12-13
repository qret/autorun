#!/usr/bin/env python3
"""The Windows Runtime classes the in-process registry server seeds
(dlls/ntdll/unix/horizon_registry_server.h, machine_seed):
Windows.Foundation.Metadata.ApiInformation in wintypes.dll and the eight
classes of windows.gaming.input.dll under
HKLM\\Software\\Microsoft\\WindowsRuntime\\ActivatableClassId, with the DllPath
combase's get_library_for_classid reads; and the keys the runtime's HID
gamepad writes from the registry's load (wine_nx_registry_create_volatile,
wine_nx_registry_set): volatile where asked, ordinary parents, not saved.
Also the Visual C++ runtime keys wine.inf writes at wineboot (VCRuntime),
which Unreal's BootstrapPackagedGame reads before it starts a game.
Runs tests/registry_server.c as it is, then makes sure each of a few mutants of
the server fails it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
server = (unix / 'horizon_registry_server.h').read_text()
test = (root / 'horizon-wine/tests/registry_server.c').read_text()
work = Path(tempfile.mkdtemp(prefix='registry-winrt-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
         '-fsanitize=address,undefined', '-fno-omit-frame-pointer', f'-I{root / "include"}']
if 'clang' not in Path(cc).name:
    flags += ['-Wno-misleading-indentation', '-Wno-format-truncation']  # what gcc says of the test as it is


def run(name, text):
    tree = work / name
    (tree / 'dlls/ntdll/unix').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir(parents=True)
    (tree / 'scratch').mkdir()
    for header in ('horizon_registry.h', 'horizon_registry_wire.h', 'horizon_registry_paths.h',
                   'horizon_runtime_paths.h', 'horizon_wic_registry.h', 'horizon_registry_fill.h'):
        (tree / 'dlls/ntdll/unix' / header).write_text((unix / header).read_text())
    (tree / 'dlls/ntdll/unix/horizon_registry_server.h').write_text(text)
    (tree / 'horizon-wine/tests/registry_server.c').write_text(test)
    subprocess.run([cc, *flags, str(tree / 'horizon-wine/tests/registry_server.c'), '-o', str(tree / 'test')],
                   check=True)
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'), ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True)


result = run('original', server)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert 'WinRT classes: ApiInformation in wintypes.dll' in result.stdout
assert 'HID devices: volatile instance and interface keys' in result.stdout
assert 'VC++ runtime: x64 and x86 keys' in result.stdout

key = '"[Software\\\\\\\\Microsoft\\\\\\\\WindowsRuntime\\\\\\\\ActivatableClassId\\\\\\\\Windows.Foundation.Metadata.ApiInformation]\\n"\n'
dll_path = '"\\"DllPath\\"=\\"C:\\\\\\\\windows\\\\\\\\system32\\\\\\\\wintypes.dll\\"\\n"\n'
mutants = {
    'no class': (key, ''),
    'another branch': ('WindowsRuntime\\\\\\\\ActivatableClassId\\\\\\\\Windows.Foundation',
                       'WindowsRuntime\\\\\\\\ActivatableClass\\\\\\\\Windows.Foundation'),
    'another DLL': ('system32\\\\\\\\wintypes.dll', 'system32\\\\\\\\combase.dll'),
    'no DllPath': (' ' * 12 + dll_path, ''),
    'DllPath a dword': (dll_path, '"\\"DllPath\\"=dword:00000000\\n"\n'),
    'Threading not both': ('"\\"Threading\\"=dword:00000000\\n"\n            /* The classes',
                           '"\\"Threading\\"=dword:00000001\\n"\n            /* The classes'),
    'no Gamepad': ('            WINE_NX_GAMING_INPUT_CLASS("Gamepad")\n', ''),
    'no RawGameController': ('            WINE_NX_GAMING_INPUT_CLASS("RawGameController")\n', ''),
    'Gamepad misnamed': ('WINE_NX_GAMING_INPUT_CLASS("Gamepad")', 'WINE_NX_GAMING_INPUT_CLASS("GamePad2")'),
    'Gaming.Input in another DLL': ('system32\\\\\\\\windows.gaming.input.dll', 'system32\\\\\\\\wintypes.dll'),
    'a class too many': ('            WINE_NX_GAMING_INPUT_CLASS("RacingWheel")\n',
                         '            WINE_NX_GAMING_INPUT_CLASS("RacingWheel")\n'
                         '            WINE_NX_GAMING_INPUT_CLASS("ArcadeStick")\n'),
    'no announcement': ('    if (wine_nx_hid_gamepad_announce) wine_nx_hid_gamepad_announce();\n', ''),
    'last key ordinary': ('if ((last_volatile && end >= len) ||', 'if ((last_volatile && end > len) ||'),
    'every key volatile': ('if ((last_volatile && end >= len) ||', 'if ((last_volatile) ||'),
    'volatile parent ignored': ('if ((last_volatile && end >= len) || (key->flags & HORIZON_REG_FLAG_VOLATILE))',
                                'if ((last_volatile && end >= len))'),
    'no VC++ runtime for x64': ('            WINE_NX_VC_RUNTIME("Software\\\\\\\\Microsoft\\\\\\\\VisualStudio\\\\\\\\14.0\\\\\\\\VC\\\\\\\\Runtimes\\\\\\\\x64")\n', ''),
    'no VC++ runtime under Wow6432Node': ('            WINE_NX_VC_RUNTIME("Software\\\\\\\\Wow6432Node', '            WINE_NX_VC_RUNTIME("Software\\\\\\\\Wow6432Nod'),
    'VC++ runtime 14.0': ('"\\"Minor\\"=dword:0000002a\\n"', '"\\"Minor\\"=dword:00000000\\n"'),
    'VC++ Bld a string': ('"\\"Bld\\"=dword:00008681\\n"', '"\\"Bld\\"=\\"34433\\"\\n"'),
    'any hive': ('if (hive < 0 || hive > 1 || !(key = horizon_registry_hives[hive])) return NULL;',
                 'if (!(key = horizon_registry_hives[hive & 1])) return NULL;'),
}
for name, (old, new) in mutants.items():
    assert server.count(old) == 1, name
    result = run(name.replace(' ', '-'), server.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Registry WinRT check passed; scratch in {work}')
