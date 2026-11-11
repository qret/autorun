#!/usr/bin/env python3
"""NVK's command memory, CPU-cached unless a game turns it off
(horizon-wine/source/runtime.c, runtime_nvk_cached; launcher_settings.h,
nvk_cached_commands). mesa-switch reads NVK_SWITCH_CPU_WRITE_MEM_UNCACHED each
time a Vulkan device is made (nvk_device_init_cpu_write_mem_policy, true unless
it is 0), so the runtime sets it from the game's settings before the game
starts. The settings host test (tests/launcher_settings.c) runs on the tree
and on mutants of the header; the runtime's and the launcher's parts are read
from the source, with mutants of them too."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='nvk-cached-'))


def settings_test(name, header):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'source/launcher_settings.h').write_text(header)
    shutil.copy(hw / 'source/dxvk_releases.h', tree / 'source/dxvk_releases.h')
    shutil.copy(hw / 'tests/launcher_settings.c', tree / 'tests/launcher_settings.c')
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    str(tree / 'tests/launcher_settings.c'), '-o', str(tree / 'settings')], check=True)
    return subprocess.run([str(tree / 'settings')], capture_output=True, text=True, timeout=60).returncode


def runtime_checks(runtime, launcher):
    # Cached by default, the game's settings over it, all of it read before
    # the variable is set, and set before the game's log and its start.
    default = runtime.index('        runtime_nvk_cached = 1;\n')
    read = runtime.index('            runtime_nvk_cached = settings.nvk_cached_commands;\n')
    setenv = runtime.index('    setenv( "NVK_SWITCH_CPU_WRITE_MEM_UNCACHED", runtime_nvk_cached ? "0" : "1", 1 );\n')
    assert default < runtime.index('launcher_settings_read( &kv, &settings );', default) < read < setenv
    assert setenv < runtime.index('    open_game_log( target );\n') < runtime.index(
        '    status = runtime_target_machine( target, &target_machine );\n')
    assert '[NVK] GPU command memory cached' in runtime and '[NVK] GPU command memory uncached' in runtime
    # A switch in the game's graphics settings, back on when reset.
    assert 'ADD_ROW( ROW_NVK_CACHED, SECTION_GRAPHICS, "Cached GPU commands",' in launcher
    assert ('p->settings.nvk_cached_commands = action == UI_ACTION_RESET ? 1 : '
            '!p->settings.nvk_cached_commands;') in launcher
    assert 'p->settings.nvk_cached_commands = 1;\n    if (launcher_program_settings_path' in launcher


header = (hw / 'source/launcher_settings.h').read_text()
runtime = (hw / 'source/runtime.c').read_text()
launcher = (hw / 'source/launcher.c').read_text()

assert settings_test('original', header) == 0, 'the settings host test fails'
runtime_checks(runtime, launcher)
print('NVK command memory: cached by default, nvk-cached-commands=0 read, written and set before the game')

header_mutants = {
    'off by default': ('launcher_setting_state( kv, "nvk-cached-commands" ) != 0',
                       'launcher_setting_state( kv, "nvk-cached-commands" ) == 1'),
    'never read': ('settings->nvk_cached_commands = launcher_setting_state( kv, "nvk-cached-commands" ) != 0;',
                   'settings->nvk_cached_commands = 1;'),
    'never written': ('launcher_kv_set( kv, "nvk-cached-commands", settings->nvk_cached_commands ? NULL : "0" ) &&',
                      ''),
    'on written too': ('settings->nvk_cached_commands ? NULL : "0"', 'settings->nvk_cached_commands ? "1" : "0"'),
}
for name, (old, new) in header_mutants.items():
    assert header.count(old) == 1, name
    assert settings_test(name.replace(' ', '-'), header.replace(old, new)) != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

runtime_mutants = {
    'the value the other way round': ('runtime_nvk_cached ? "0" : "1"', 'runtime_nvk_cached ? "1" : "0"'),
    'the setting not taken': ('            runtime_nvk_cached = settings.nvk_cached_commands;\n', ''),
    'set after the game starts': (
        '    setenv( "NVK_SWITCH_CPU_WRITE_MEM_UNCACHED", runtime_nvk_cached ? "0" : "1", 1 );\n', ''),
    'off by default': ('        runtime_nvk_cached = 1;\n', '        runtime_nvk_cached = 0;\n'),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_checks(runtime.replace(old, new), launcher)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')
print(f'NVK cached commands check passed; scratch in {work}')
