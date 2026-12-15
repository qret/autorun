#!/usr/bin/env python3
"""XInput's motors on the Switch's HD Rumble (horizon-wine/source/xinput_unix.c
and xinput_vibration.h; from CorkDeck, LGPL-2.1).

tests/xinput_nx_pad.c takes xinput_unix.c whole over a mock of libnx's pad and
vibration calls: the Joy-Cons on the console and a Pro Controller each get two
actuators (libnx's _hidGetVibrationDeviceHandles: FullKey, Handheld and
JoyDual have devices 0 and 1, a single Joy-Con one), every controller player 1
reads vibrates, the left motor is the low band and the right the high band, a
value the actuators have is not sent again, a change of controller sets them
up again, a refused one is left out, the program's end stops a running motor
once, and controller-vibration off sends nothing. The runtime reads the switch
and stops the motors in return_to_launcher. Each of a few mutants must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
xinput = (root / 'horizon-wine/source/xinput_unix.c').read_text()
plan = (root / 'horizon-wine/source/xinput_vibration.h').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='xinput-rumble-'))


def run(name, xinput_text, plan_text):
    tree = work / name
    (tree / 'horizon-wine/source').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir()
    (tree / 'dlls/xinput1_3').mkdir(parents=True)
    (tree / 'horizon-wine/source/xinput_unix.c').write_text(xinput_text)
    (tree / 'horizon-wine/source/xinput_vibration.h').write_text(plan_text)
    for path in ('horizon-wine/source/input_profile.h', 'horizon-wine/tests/xinput_nx_pad.c',
                 'dlls/xinput1_3/nx_pad.h', 'dlls/xinput1_3/nx_pad_ask.h'):
        shutil.copy(root / path, tree / path)
    for header in (root / 'horizon-wine/source').glob('*.h'):
        if not (tree / 'horizon-wine/source' / header.name).exists():
            shutil.copy(header, tree / 'horizon-wine/source' / header.name)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-unused-parameter',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
                            '-I', str(root / 'horizon-wine/tests/xinput-shims'), '-I', str(root / 'include'),
                            str(tree / 'horizon-wine/tests/xinput_nx_pad.c'),
                            str(root / 'horizon-wine/source/input_profile.c'), '-lm', '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60)


def wired(text):
    """On by default, said in [INIT], and the motors stopped as the program ends."""
    back = text[text.index('static int return_to_launcher( void )'):]
    back = back[:back.index('\n}\n')]
    return ('wine_nx_xinput_vibration = wine_nx_config_bool( &runtime_config, "controller-vibration", 1 );' in text and
            '(controller-vibration)' in text and back.count('    wine_nx_xinput_vibration_stop();\n') == 1)


result = run('original', xinput, plan)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
assert wired(runtime)

plan_mutants = {
    'a Pro Controller on one side': ('{ NX_VIB_FULLKEY, 2 }', '{ NX_VIB_FULLKEY, 1 }'),
    'the Joy-Cons on the console still': ('    if (handheld_active)\n', '    if (0)\n'),
    'motors swapped': ('    value->amp_low = left / 65535.0f;\n', '    value->amp_low = right / 65535.0f;\n'),
    'one frequency': ('#define NX_VIB_FREQ_HIGH     320.0f', '#define NX_VIB_FREQ_HIGH     160.0f'),
}
for name, (old, new) in plan_mutants.items():
    assert plan.count(old) == 1, name
    result = run(name.replace(' ', '-'), xinput, plan.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

xinput_mutants = {
    'the same value sent again': ('    if (vib_sent && !memcmp( &value, &vib_last, sizeof(value) )) return;\n', ''),
    'a new controller not set up': ('    if (count == vib_plan_count && !memcmp( plan, vib_plan, sizeof(plan) )) return;\n',
                                    '    if (vib_plan_count >= 0) return;\n'),
    'a refused controller counted': ('        if (R_SUCCEEDED( rc )) vib_count += plan[i].handles;\n',
                                     '        vib_count += plan[i].handles;\n'),
    'the end does not stop': ('    if (vib_moving) nx_vib_send_locked( 0, 0 );\n', ''),
    'the switch ignored': ('    if (state.connected && wine_nx_xinput_vibration)\n', '    if (state.connected)\n'),
    'another player rumbles': ('    if (state.connected && wine_nx_xinput_vibration)\n', '    if (wine_nx_xinput_vibration)\n'),
    'the first rumble said each time': ('if (vib_moving && !__atomic_exchange_n( &said, 1, __ATOMIC_RELAXED ))',
                                        'if (vib_moving)'),
}
for name, (old, new) in xinput_mutants.items():
    assert xinput.count(old) == 1, name
    result = run(name.replace(' ', '-'), xinput.replace(old, new), plan)
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

for name, (old, new) in {
    'not stopped at the end': ('    wine_nx_xinput_vibration_stop();\n', ''),
    'off by default': ('"controller-vibration", 1 );', '"controller-vibration", 0 );'),
}.items():
    assert runtime.count(old) == 1, name
    assert not wired(runtime.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
shutil.rmtree(work)
print('XInput HD Rumble check passed')
