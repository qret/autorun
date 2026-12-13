#!/usr/bin/env python3
"""[PHYSX] and affinity-all-cores-free.

1. tests/physx_threads.c on source/thread_profile.h: PhysX and APEX modules by
   the names in the logs (Mafia II's PhysXCore.dll, DmC's NTPhysX_Core and
   ApexFramework), the [PHYSX] line of their threads; each mutant must fail.
2. The runtime's part, by its text: thread_profile.c says [PHYSX] after each
   [THREADS] line, looks a module up by entry point once, outside the
   registry's lock; counts the requests for all cores; runtime.c reads
   affinity-all-cores-free (on by default) and says it in the log; horizon.c
   has it on by default. The behaviour of the switch is run in
   tests/check_core_affinity.py (wine_nx_thread_set_affinity) and
   tests/check_core_place.py (horizon_pin_current_thread)."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
header = (hw / 'source/thread_profile.h').read_text()
test = hw / 'tests/physx_threads.c'
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
work = Path(tempfile.mkdtemp(prefix='physx-threads-'))


def run(name, text):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    (tree / 'thread_profile.h').write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-format-truncation', '-fsanitize=address,undefined', '-I', str(tree), str(test),
                            '-o', str(exe)], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    try:
        return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60,
                              env=dict(os.environ, ASAN_OPTIONS='symbolize=0', UBSAN_OPTIONS='symbolize=0'))
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess([str(exe)], -9, '', 'timed out')


def mutate(text, old, new, name):
    assert text.count(old) == 1, name
    return text.replace(old, new)


result = run('original', header)
assert result.returncode == 0, result.stdout + result.stderr
print(result.stdout.strip())
mutants = {
    'APEX not PhysX': ('    if (!strncmp( low, "apex", 4 )) return "APEX";\n', ''),
    'case kept': ("name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] - 'A' + 'a') : name[i];",
                  'name[i];'),
    'DmC\'s core not 2.x': (' || strstr( low, "physx_core" )', ''),
    'PhysX 3 as 2.x': ('    if (strstr( low, "physx3" )) return "3.x";\n', ''),
    'no buffer bound': ('name[i] && i < sizeof(low) - 1', 'name[i]'),
    'idle threads busy': ('if (permille >= 5 && p->busy', 'if (permille >= 0 && p->busy'),
    'no load summed': ('    p->permille += permille;\n', ''),
    'one module a thread': ('        if (!strcmp( p->module[m].name, module )) break;\n', ''),
    'more modules than kept': ('        if (m == NX_PROF_PHYSX_MODULES) return;\n', '        if (m == 99) return;\n'),
    'the switch not told': ('all_cores_free ? "the core placement\'s', '!all_cores_free ? "the core placement\'s'),
    'unbounded line': ('    for (i = 0; i < p->busy && len > 0 && (size_t)len < size; i++)',
                       '    for (i = 0; i < p->busy; i++)'),
}
for name, (old, new) in mutants.items():
    result = run(re.sub(r'\W+', '-', name), mutate(header, old, new, name))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

# 2. The runtime's part.
profile = (hw / 'source/thread_profile.c').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
report = profile[profile.index('void wine_nx_thread_report( void )'):]
report = report[:report.index('\n}\n')]
assert re.search(r'wine_nx_runtime_trace\( line \);\n    physx_report\( rows, count \);', report), \
    '[PHYSX] after [THREADS]'
assert report.index('pthread_mutex_unlock( &registry_mutex );') < report.index('physx_report( rows, count );'), \
    'modules named outside the registry lock'
physx = profile[profile.index('static void physx_report('):]
physx = physx[:physx.index('\n}\n')]
assert 'image_at( rows[i].start, &base, name, sizeof(name) )' in physx and 'cache[c].start == rows[i].start' in physx
assert 'if (!physx.threads || (physx.threads == said && physx.permille < 10)) return;' in physx
setter = profile[profile.index('void wine_nx_thread_set_affinity('):]
setter = setter[:setter.index('\n}\n')]
assert 'if (all) __atomic_fetch_add( &affinity_all_cores, 1, __ATOMIC_RELAXED );' in setter
assert 'extern int wine_nx_affinity_all_cores_free __attribute__((weak));' in profile
assert re.search(r'^int wine_nx_affinity_all_cores_free = 1;$', horizon, re.M), 'on by default in ntdll'
assert 'extern int wine_nx_affinity_all_cores_free __attribute__((weak));' in runtime
assert 'wine_nx_affinity_all_cores_free = wine_nx_config_bool( &runtime_config, "affinity-all-cores-free", 1 );' \
    in runtime
assert runtime.index('"affinity-all-cores-free", 1 );') < \
    runtime.index('"[INIT] a thread the program gives all cores %s (affinity-all-cores-free)"')
print('[PHYSX]: said after [THREADS], modules named once outside the lock; affinity-all-cores-free read and logged')
shutil.rmtree(work)
