#!/usr/bin/env python3
"""Run tests/dxhr.c on the host against source/games/deus_ex_hr.h, which
runtime_dxhr_settings uses to give Deus Ex: Human Revolution (DXHR.exe) the
display settings a player found to show its whole picture on the Switch,
instead of a narrow upright strip. The header's values are compared with the
a player's registry as the game wrote it, each of a few mutants of the header
must fail the test, and runtime.c must call it after the fix for Generals,
open the keys so they can be read, and write only what the header says.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
source = root / 'horizon-wine/source'
header = (source / 'games/deus_ex_hr.h').read_text()
test = (root / 'horizon-wine/tests/dxhr.c').read_text()
runtime = (source / 'runtime.c').read_text()

# A user's HKCU\Software\Eidos\Deus Ex: HR\Graphics (user.reg),
# where the picture was whole, and the engine's values of the key above it.
user_graphics = '''
"AdapterId"=dword:00000000
"AdapterIdentifier"="{00000000-0000-0000-0000-000000000000}"
"AntiAliasingMode"=dword:00000000
"AspectRatio"=dword:00004571
"AtiForceFetch4"=dword:00000000
"BestTextureFilter"=dword:00000001
"Brightness"=dword:00000032
"Contrast"=dword:000001f4
"CreateGameFourCC"=dword:00000001
"DisableDriverManagement"=dword:00000000
"DisableDynamicTextures"=dword:00000001
"DisableHardwareShadowMaps"=dword:00000001
"DisableHardwareVP"=dword:00000000
"DisableNonPow2Textures"=dword:00000000
"DisableNullRenderTargets"=dword:00000000
"DisablePureDevice"=dword:00000000
"DOF"=dword:00000000
"DontDeferShaderCreation"=dword:00000001
"DX11AdapterId"=dword:00000000
"DX11OutputId"=dword:00000000
"EnableDirectX11"=dword:00000000
"EnableGDI_Cursor"=dword:00000001
"EnableMultiCoreFlush"=dword:00000001
"EnablePostProcess"=dword:00000000
"EnableTessellation"=dword:00000000
"EnableTripleBuffer"=dword:00000000
"EnableVSync"=dword:00000000
"Fullscreen"=dword:00000001
"FullscreenHeight"=dword:0000021c
"FullscreenRefreshRate"=dword:0000003c
"FullscreenWidth"=dword:000003c0
"LockedWindowHeight"=dword:0000021c
"LockedWindowWidth"=dword:000003c0
"LockWindowAspect"=dword:00000001
"LockWindowResolution"=dword:00000001
"LockWindowSize"=dword:00000001
"PresentationIntervalTwo"=dword:00000000
"ShadowMode"=dword:00000000
"Showborder"=dword:00000001
"SSAO"=dword:00000000
"StereoMode"=dword:00000000
"UseD3DFPUPreserve"=dword:00000000
"UseRefDevice"=dword:00000000
"UseShaderUsageData"=dword:00000001
'''
user_general = '''
"AllowJobStealing"=dword:00000000
"D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS"=dword:00000001
"DisableForceFeedback"=dword:00000000
"DontPauseOnFocusLoss"=dword:00000000
"DontSleepOnFocusLoss"=dword:00000000
"ForceJobThreadCount"=dword:00000002
"Topmost"=dword:00000000
'''


def reg_values(text):
    values = {}
    for name, kind, data in re.findall(r'^"([^"]+)"=(dword:|")([^"\n]*)"?$', text, re.M):
        values[name] = int(data, 16) if kind == 'dword:' else data
    return values


def header_values(table):
    body = header[header.index(f'static const struct dxhr_value {table}[] ='):]
    body = body[:body.index('};')]
    values = {}
    for name, string, number in re.findall(r'\{ "([^"]+)", (NULL|"[^"]*"), ([^ ]+) \}', body):
        number = 17777 if number == 'DXHR_ASPECT_16_9' else int(number, 0)
        values[name] = string.strip('"') if string != 'NULL' else number
    return values


assert header_values('dxhr_graphics_values') == reg_values(user_graphics)
assert header_values('dxhr_general_values') == reg_values(user_general)
assert reg_values(user_graphics)['AspectRatio'] == 16 * 10000 // 9

# runtime.c: called where the other games' registry fixes are, after [PEB];
# the keys it creates can be read; the root is the user's own.
peb = runtime.index('log_line( "[PEB] image=%s nt=\\\\??\\\\%s", dos_path, dos_path );')
generals = runtime.index('        runtime_generals_install_path( target );\n', peb)
assert runtime.index('        runtime_dxhr_settings( target );\n', peb) == \
    generals + len('        runtime_generals_install_path( target );\n')
assert '#include "games/deus_ex_hr.h"' in runtime
create = runtime[runtime.index('static NTSTATUS runtime_create_registry_path'):]
create = create[:create.index('\n}\n')]
assert 'KEY_QUERY_VALUE' in create
settings = runtime[runtime.index('static void runtime_dxhr_settings'):]
settings = settings[:settings.index('\n}\n')]
assert '"\\\\Registry\\\\User\\\\S-1-5-21-0-0-0-1000\\\\Software\\\\Eidos\\\\Deus Ex: HR"' in settings
assert 'dxhr_value_action( value, present, type, dword )' in settings
assert 'if (action == DXHR_KEEP)' in settings
assert settings.count('NtSetValueKey') == 2
assert '[DXHR]' in settings

work = Path(tempfile.mkdtemp(prefix='dxhr-'))
cc = os.environ.get('CC', 'cc')
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def run(name, text):
    tree = work / name
    (tree / 'source/games').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'scratch').mkdir()
    (tree / 'source/games/deus_ex_hr.h').write_text(text)
    (tree / 'tests/dxhr.c').write_text(test)
    subprocess.run([cc, *flags, str(tree / 'tests/dxhr.c'), '-o', str(tree / 'dxhr')], check=True)
    env = dict(os.environ, TMPDIR=str(tree / 'scratch'),
               ASAN_OPTIONS='detect_leaks=0', UBSAN_OPTIONS='halt_on_error=1')
    return subprocess.run([str(tree / 'dxhr')], env=env, capture_output=True, text=True)


result = run('original', header)
sys.stdout.write(result.stdout)
assert result.returncode == 0, result.stderr

mutants = {
    'Director\'s Cut taken': ('!strcasecmp( dxhr_basename( target ), "DXHR.exe" )',
                              '!strncasecmp( dxhr_basename( target ), "DXHR", 4 )'),
    'archive name in one case only': ('!strcasecmp( entry->d_name, "BIGFILE.000" )',
                                      '!strcmp( entry->d_name, "BIGFILE.000" )'),
    'any folder taken': ('    return found;\n', '    return 1;\n'),
    'no lower bound': ('return value >= DXHR_ASPECT_MIN && value <= DXHR_ASPECT_MAX;',
                       'return value <= DXHR_ASPECT_MAX;'),
    'no upper bound': ('return value >= DXHR_ASPECT_MIN && value <= DXHR_ASPECT_MAX;',
                       'return value >= DXHR_ASPECT_MIN;'),
    'player\'s values written over': ('    if (!present) return DXHR_WRITE;\n',
                                      '    if (!present || value->name) return DXHR_WRITE;\n'),
    'Auto never repaired': ('        return DXHR_REPAIR;\n', '        return DXHR_KEEP;\n'),
    'every value repaired': ('!strcmp( value->name, "AspectRatio" ) &&', '1 &&'),
    'type not looked at': ('(type != DXHR_REG_DWORD || !dxhr_aspect_fits( dword ))', '((type & 0) || !dxhr_aspect_fits( dword ))'),
    '1280x720 with a 16:9': ('{ "FullscreenWidth", NULL, 960 }', '{ "FullscreenWidth", NULL, 1280 }'),
    'Direct3D 11': ('{ "EnableDirectX11", NULL, 0 }', '{ "EnableDirectX11", NULL, 1 }'),
    'windowed': ('{ "Fullscreen", NULL, 1 }', '{ "Fullscreen", NULL, 0 }'),
    '4:3': ('#define DXHR_ASPECT_16_9 17777u', '#define DXHR_ASPECT_16_9 13333u'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(re.sub(r'[^a-z0-9]+', '-', name.lower()), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Deus Ex: Human Revolution settings check passed; scratch in {work}')
