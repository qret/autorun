#!/usr/bin/env python3
"""The runtime's HID gamepad (horizon-wine/source/hid_gamepad.c), built on the
host with winebus's report builder, hidparse's parser and Wine's HidP functions
(dlls/hid/hidp.c), the reports read back as hid.dll reads them
(tests/hid_gamepad.c). Then each of a few mutants of the driver must fail it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
driver = (root / 'horizon-wine/source/hid_gamepad.c').read_text()
work = Path(tempfile.mkdtemp(prefix='hid-gamepad-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-g', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64', '-DWINBASEAPI=',
         '-DWINE_NO_TRACE_MSGS', '-DWINE_NO_DEBUG_MSGS', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
         f'-I{root / "include"}', '-w']


def run(name, text):
    tree = work / name
    (tree / 'horizon-wine/source').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir(parents=True)
    (tree / 'horizon-wine/source/hid_gamepad.c').write_text(text)
    for path in ('horizon-wine/source/hid_gamepad.h', 'horizon-wine/tests/hid_gamepad.c'):
        (tree / path).write_text((root / path).read_text())
    (tree / 'dlls').symlink_to(root / 'dlls')
    objects = []
    for source, extra in ((tree / 'horizon-wine/source/hid_gamepad.c', []),
                          (tree / 'horizon-wine/tests/hid_gamepad.c', []),
                          (root / 'dlls/winebus.sys/hid.c', []),
                          (root / 'dlls/hidparse.sys/main.c', ['-include', str(tree / 'horizon-wine/source/hid_gamepad.h')]),
                          (root / 'dlls/hid/hidp.c', [])):
        obj = tree / (source.parent.name + '-' + source.stem + '.o')
        subprocess.run([cc, *flags, *extra, '-c', str(source), '-o', str(obj)], check=True)
        objects.append(str(obj))
    subprocess.run([cc, '-fsanitize=address,undefined', *objects, '-o', str(tree / 'test')], check=True)
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True)


result = run('original', driver)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
assert 'HID gamepad: registry, ioctls, reads and reports passed' in result.stdout

mutants = {
    # what the program opens no longer matches what cfgmgr32 hands out
    'another instance': ('static const WCHAR instance_number[] = u"0000";',
                         'static const WCHAR instance_number[] = u"0001";'),
    'XInput class': ('u"{6c53d5fd-6480-440f-b618-476750c5e1a6}"', 'u"{6c53d5fd-6480-440f-b618-476750c5e1a7}"'),
    'interface not linked': ('DWORD linked = 1;', 'DWORD linked = 0;'),
    'instance key kept': ('    wide_append( path, ARRAY_SIZE(path), &at, device->instance );\n    register_key( &status, path );',
                          '    wide_append( path, ARRAY_SIZE(path), &at, device->instance );'),
    'announced in keyboard mode': ('    if (!wine_nx_xinput_presented())', '    if (0)'),
    'no hat on the pad': ('    hid_device_set_hatswitch_y( xinput_device, 0, y );\n', ''),
    'legacy hat dropped': ('    if (hat >= 1 && hat <= 8) state.buttons = (WORD)(hat << HID_HAT_SHIFT);\n', ''),
    'Y not inverted': ('state.ly = (WORD)(HID_AXIS_SPAN - (pad->sThumbLY + HID_AXIS_CENTER));',
                       'state.ly = (WORD)(pad->sThumbLY + HID_AXIS_CENTER);'),
    'triggers swapped': ('trigger_value( pad->bLeftTrigger ) );\n    hid_device_set_abs_axis( xinput_device, 5',
                         'trigger_value( pad->bRightTrigger ) );\n    hid_device_set_abs_axis( xinput_device, 5'),
    'newest dropped': ('        file->first = (file->first + 1) % file->length;\n        file->count--;\n    }\n    slot',
                       '        return;\n    }\n    slot'),
    'no first report': ('            queue_push( file, device->report );\n', ''),
    'polled with nothing open': ('    if (!open) return;\n', ''),
    'no wake': ('    if (changed && wine_nx_device_reports) wine_nx_device_reports();', ''),
    'eleven buttons': ('        REPORT_COUNT(1, 10),\n        REPORT_SIZE(1, 1),', '        REPORT_COUNT(1, 11),\n        REPORT_SIZE(1, 1),'),
    'short read allowed': ('    if (out_max < length) return STATUS_INVALID_BUFFER_SIZE;\n', ''),
    # raw input gets the pad it never sends a report of
    'raw input handle given': ('        pad_stats[PAD_RAWINPUT_ASKS]++;\n        status = STATUS_NOT_SUPPORTED;',
                               '        pad_stats[PAD_RAWINPUT_ASKS]++;\n        status = STATUS_SUCCESS;'),
    'raw input asks not counted': ('        pad_stats[PAD_RAWINPUT_ASKS]++;\n', ''),
    'every held button a press': ('    if (buttons & ~pad_stats_buttons) pad_stats[PAD_XINPUT_PRESSES]++;',
                                  '    if (buttons) pad_stats[PAD_XINPUT_PRESSES]++;'),
    'HID reads not counted': ('        pad_stats[PAD_HID_READS]++;\n', ''),
    'counts kept': ('    memset( pad_stats, 0, sizeof(pad_stats) );\n', ''),
    'a line with nothing counted': ('    if (!any) return;\n', ''),
    'polling never quiet': ('    if (any && polling) any = pad_stats_poll_lines++ < PAD_STATS_POLL_LINES;\n    else if (any)',
                            '    if (any)'),
    'asks counted as reads': ('    pad_stats[PAD_XINPUT_ASKS]++;', '    pad_stats[PAD_XINPUT_READS]++;'),
    'sets not counted': ('    pad_stats[PAD_XINPUT_SETS]++;', ''),
    'sets counted as asks': ('    pad_stats[PAD_XINPUT_SETS]++;', '    pad_stats[PAD_XINPUT_ASKS]++;'),
    'sets end polling': ('    polling = !counts[PAD_XINPUT_PRESSES] &&', '    polling = !counts[PAD_XINPUT_SETS] && !counts[PAD_XINPUT_PRESSES] &&'),
    'never once a minute': ('pad_stats_lines < PAD_STATS_FIRST_LINES ? PAD_STATS_FIRST_MS : PAD_STATS_LATER_MS',
                            'PAD_STATS_FIRST_MS'),
}
for name, (old, new) in mutants.items():
    assert driver.count(old) == 1, name
    result = run(name.replace(' ', '-'), driver.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

# The unix side counts XInputSetState of player 1 for the line
# (xinput_unix.c, nx_xinput_set_state_unix), tests/xinput_nx_pad.c.
xinput = (root / 'horizon-wine/source/xinput_unix.c').read_text()


def xinput_run(name, text):
    tree = work / ('xinput-' + name)
    (tree / 'horizon-wine/source').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir()
    (tree / 'dlls/xinput1_3').mkdir(parents=True)
    (tree / 'horizon-wine/source/xinput_unix.c').write_text(text)
    for path in ('horizon-wine/source/input_profile.h', 'horizon-wine/tests/xinput_nx_pad.c', 'dlls/xinput1_3/nx_pad.h',
                 'dlls/xinput1_3/nx_pad_ask.h'):
        shutil.copy(root / path, tree / path)
    for header in (root / 'horizon-wine/source').glob('*.h'):
        if not (tree / 'horizon-wine/source' / header.name).exists():
            shutil.copy(header, tree / 'horizon-wine/source' / header.name)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-D__WINESRC__', '-DWINE_UNIX_LIB',
                            '-D_WIN64', '-fsanitize=address,undefined', '-I', str(root / 'horizon-wine/tests/xinput-shims'),
                            '-I', str(root / 'include'), str(tree / 'horizon-wine/tests/xinput_nx_pad.c'),
                            str(root / 'horizon-wine/source/input_profile.c'), '-lm', '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = xinput_run('original', xinput)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr
for name, (old, new) in {
    'set not counted': ('    if (!params->index && wine_nx_pad_note_set) wine_nx_pad_note_set();\n', ''),
    'another player counted': ('    if (!params->index && wine_nx_pad_note_set)', '    if (wine_nx_pad_note_set)'),
}.items():
    assert xinput.count(old) == 1, name
    assert xinput_run(name.replace(' ', '-'), xinput.replace(old, new)).returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: XInput, {name}')
print(f'HID gamepad check passed; scratch in {work}')
