#!/usr/bin/env python3
"""Forwarders without video capture, and the ones from before brought up to it
(source/forwarder.c nacp_build, wine_nx_forwarder_nacp_state,
wine_nx_forwarder_read_control, wine_nx_forwarder_update; runtime.c
runtime_find_stale_forwarders, launcher_update_forwarders,
runtime_log_video_capture; launcher_forwarder.c launcher_forwarder_update_all).

Before this change, every forwarder's NACP said video capture was automatic (2), and am
moved 96 MB of the application pool to the recording buffer before Autorun
started: [INIT] memory=3189 MB instead of 3285.

1. tests/forwarder_build.c, built against the tree: the control NACP says 0
   at 0x3035, which NACPs are ours to rebuild, what ns is asked for, and the
   update in place -- nothing taken away before the commit, the running
   program kept, a missing entry not made, a refused database or write
   leaving the old entry whole. Each mutant of forwarder.c must fail it. It
   needs the loader's NPDM from a build: $WINE_NX_HBL_NPDM, or
   horizon-wine/build-*/hbl-main.npdm; without one this part says it is
   skipped.
2. The runtime and the launcher, read: only an application looks, only ours
   and built before are rebuilt, through the update and never the install;
   Autorun itself comes last; the launcher does it once it is up; the log
   says what the title's NACP says. Each mutant must fail these.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import glob
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
forwarder = (hw / 'source/forwarder.c').read_text(encoding='utf-8')
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
launcher = (hw / 'source/launcher.c').read_text(encoding='utf-8')
launcher_forwarder = (hw / 'source/launcher_forwarder.c').read_text(encoding='utf-8')
work = Path(tempfile.mkdtemp(prefix='forwarder-update-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def definition(text, name):
    """The body of a C function, from its name to the closing brace in column 0."""
    start = re.search(r'^[^\n;]*\b' + re.escape(name) + r'\(', text, re.M)
    assert start, name
    end = text.index('\n}\n', start.start())
    return text[start.start():end + 3]


# 1. The builder, on this machine.
npdm = os.environ.get('WINE_NX_HBL_NPDM') or next(iter(sorted(glob.glob(str(hw / 'build-*/hbl-main.npdm')))), '')


def builder(name, source):
    tree = work / name
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'shim').mkdir()
    (tree / 'ncas').mkdir()
    for header in ('forwarder.h', 'forwarder_launch.h'):
        shutil.copy(hw / 'source' / header, tree / 'source' / header)
    (tree / 'source/forwarder.c').write_text(source, encoding='utf-8')
    shutil.copy(hw / 'tests/forwarder_build.c', tree / 'tests/forwarder_build.c')
    shutil.copy(hw / 'tests/switch_shim.h', tree / 'tests/switch_shim.h')
    shutil.copy(hw / 'tests/switch_shim.h', tree / 'shim/switch.h')
    exe = tree / 'forwarder_build'
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-O1', '-g',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            f'-I{tree / "tests"}', f'-I{tree / "shim"}', str(tree / 'tests/forwarder_build.c'),
                            '-o', str(exe)], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(exe), npdm, str(hw / 'assets/autorun.jpg'), str(tree / 'ncas')],
                          capture_output=True, text=True, timeout=120)


forwarder_mutants = {
    'video capture left automatic': ('    nacp->video_capture = WINE_NX_FORWARDER_VIDEO_CAPTURE;\n',
                                     '    nacp->video_capture = 2;\n'),
    'any NACP taken for ours': ('    if (nacp->presence_group_id != tid || nacp->save_data_owner_id != tid ||\n'
                                '        memcmp( &nacp->application_error_code_category, "autorun", 7 ))\n'
                                '        return -1;\n', ''),
    'ns asked for its cache only': ('nsGetApplicationControlData( NsApplicationControlSource_Storage,',
                                    'nsGetApplicationControlData( NsApplicationControlSource_CacheOnly,'),
    'the entry taken away first on update too': ('    if (!in_place)\n    {\n        *step = "taking away what was there";',
                                                 '    if (1)\n    {\n        *step = "taking away what was there";'),
    'a missing entry made by an update': ('if (R_SUCCEEDED( rc ) && old_count <= 0) rc =',
                                          'if (R_SUCCEEDED( rc ) && old_count < 0) rc ='),
    'what is there written again': ('            if (has) continue;\n', ''),
    'the running program taken away': ('old_infos[j].content_type == NcmContentType_Program && running == tid',
                                       '0 && old_infos[j].content_type == NcmContentType_Program'),
    'old contents kept for ever': ('                if (R_SUCCEEDED( ncmContentStorageDelete( &storage, &old_infos[j].content_id ) )) removed++;\n',
                                   ''),
    'contents still in use taken away': ('                if (i < 3) continue;\n', ''),
    'a refused database leaves its writes': ('    if (R_FAILED( rc ))\n    {\n        if (in_place) forget_written( storage_id, hashes, written );\n        goto done;\n    }\n\n    /* Updated,',
                                             '    if (R_FAILED( rc ))\n    {\n        goto done;\n    }\n\n    /* Updated,'),
    'the database not set on update': ('    rc = ncmContentMetaDatabaseSet( &database, &meta_key, &meta_data, sizeof(meta_data) );\n',
                                       '    if (!in_place) rc = ncmContentMetaDatabaseSet( &database, &meta_key, &meta_data, sizeof(meta_data) );\n'),
    # 48 MB of kernel resource for Autorun, 16 for the rest
    'Autorun left at 16 MB': ('#define FORWARDER_SYS_RESOURCE_AUTORUN (48u * 1024 * 1024)',
                              '#define FORWARDER_SYS_RESOURCE_AUTORUN (16u * 1024 * 1024)'),
    'Autorun 32-bit given 48 MB': ('    return address_space_32bit || game_id ? FORWARDER_SYS_RESOURCE_OTHER : FORWARDER_SYS_RESOURCE_AUTORUN;',
                                   '    return game_id ? FORWARDER_SYS_RESOURCE_OTHER : FORWARDER_SYS_RESOURCE_AUTORUN;'),
    'the resource not in the NPDM': ('    meta.sys_resource_size = sys_resource_size;', '    meta.sys_resource_size = 16 * 1024 * 1024;'),
}
if npdm and Path(npdm).is_file():
    result = builder('original', forwarder)
    print(result.stdout, end='')
    assert result.returncode == 0, result.stderr
    for name, (old, new) in forwarder_mutants.items():
        assert forwarder.count(old) == 1, name
        result = builder(re.sub(r'\W+', '-', name), forwarder.replace(old, new))
        assert result.returncode != 0, f'mutant survived: {name}'
        print(f'mutant fails as it should: forwarder, {name}')
else:
    print('forwarder builder: skipped, no hbl-main.npdm (set WINE_NX_HBL_NPDM or build first)')


# 2. The runtime and the launcher.
def runtime_checks(runtime, launcher, launcher_forwarder):
    find = definition(runtime, 'runtime_find_stale_forwarders')
    stale = definition(runtime, 'runtime_forwarder_stale')
    update = definition(runtime, 'launcher_update_forwarders')
    logged = definition(runtime, 'runtime_log_video_capture')
    # Only an application asks ns; only ours, built before, count.
    assert 'if (appletGetAppletType() != AppletType_Application) return 0;' in find
    assert 'return !wine_nx_forwarder_nacp_state( nacp, sizeof(*nacp), id );' in stale
    assert 'if (wine_nx_forwarder_read_control( id, nacp, sizeof(*nacp), NULL, NULL )) return 0;' in stale
    # Game shortcuts, then Autorun 32-bit, then Autorun: the one this process
    # most likely runs from is the last to change.
    games = find.index('wine_nx_forwarder_game_title_id( catalog->entries[i].id )')
    spaces = find.index('for (bits = 32; bits <= 39; bits += 7)')
    assert games < spaces
    # Rebuilt in place, never installed afresh; a shortcut keeps its own
    # name, author and icon, read back from the console.
    assert 'wine_nx_forwarder_update( &request, &step )' in update
    assert 'wine_nx_forwarder_install' not in update and 'nsDelete' not in update
    assert 'wine_nx_forwarder_read_control( stale->id, nacp, sizeof(*nacp), &icon, &icon_size )' in update
    assert '.icon = icon, .icon_size = icon_size, .game_id = stale->game_id' in update
    # The launcher is told, and asks once it is up.
    assert '.forwarders_outdated = runtime_find_stale_forwarders(),' in runtime
    assert '.update_forwarders = launcher_update_forwarders,' in runtime
    up = launcher.index('    if (l->ui.running) launcher_forwarder_update_all( &l->ui, options );\n')
    assert launcher.index('    offer_quick_setup( l );\n') < up < launcher.index('ret = l->ui.running ? run_library(')
    every = definition(launcher_forwarder, 'launcher_forwarder_update_all')
    assert 'if (!options->forwarders_outdated || !options->update_forwarders) return;' in every
    assert 'job->ok = !job->options->update_forwarders( job->error, sizeof(job->error) );' in launcher_forwarder
    # The log says what the title's NACP says, right after which title it is.
    lowva = runtime.index('    log_line( "[LOWVA] forwarder title %016llx", runtime_title_id() );\n')
    assert runtime.index('    runtime_log_video_capture();\n') == lowva + len(
        '    log_line( "[LOWVA] forwarder title %016llx", runtime_title_id() );\n')
    assert 'nacp->video_capture' in logged and 'off: the application pool keeps the 96 MB' in logged
    # And what the kernel let this process have, and whether Autorun started it
    # again itself; the game's own log, the one people send, repeats it.
    assert 'svcGetResourceLimitLimitValue( &limit, (Handle)limit_handle, LimitableResource_Memory )' in logged
    assert 'svcGetResourceLimitCurrentValue( &current, (Handle)limit_handle, LimitableResource_Memory )' in logged
    assert 'access( RUNTIME_FORWARDER_RESTART_FILE, F_OK )' in logged
    init = runtime.index('log_line( "[INIT] processors=%u memory=%llu MB used=%llu MB"')
    repeat = runtime.index('if (runtime_video_capture_note[0]) log_line( "[FORWARDER] %s", runtime_video_capture_note );')
    assert 0 < repeat - init < 300
    # Autorun built with the 16 MB resource is rebuilt too -- only the one
    # this process runs from, which alone can tell, and never one skipped.
    assert 'else if (bits == 39 && !runtime_forwarder_skipped( id ) && runtime_forwarder_resource_short( id ))' in find
    short = definition(runtime, 'runtime_forwarder_resource_short')
    assert 'svcGetInfo( &program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0 ) ) || program != id) return 0;' in short
    assert 'svcGetInfo( &resource, InfoType_SystemResourceSizeTotal, CUR_PROCESS_HANDLE, 0 )' in short
    assert 'if (resource >= wine_nx_forwarder_sys_resource( 0, 0 )) return 0;' in short
    # Rebuilt and started again, still short: skipped from then on, not rebuilt at every start.
    assert short.index('if (access( RUNTIME_FORWARDER_RESTART_FILE, F_OK ) == 0)') < short.index('runtime_forwarder_skip( id );')


# What the loader leaves outside the heap gave the kernel resource its 32 MB.
hbl = (hw / 'hbl/source/main.c').read_text(encoding='utf-8')
margin = int(re.search(r'#define HB_HEAP_MARGIN (0x[0-9a-fA-F]+)', hbl).group(1), 16)
autorun_mb = int(re.search(r'#define FORWARDER_SYS_RESOURCE_AUTORUN \((\d+)u', forwarder).group(1))
other_mb = int(re.search(r'#define FORWARDER_SYS_RESOURCE_OTHER +\((\d+)u', forwarder).group(1))
assert margin + (autorun_mb - other_mb) * 1024 * 1024 == 0x6000000, 'the 64-bit heap is not what it was'
assert 'if (size > HB_HEAP_MARGIN && !is32BitAddressSpace())' in hbl, 'the margin taken from Autorun 32-bit'
print('kernel resource: Autorun 48 MB, Autorun 32-bit and shortcuts 16 MB; the margin gave Autorun\'s 32 MB')


runtime_checks(runtime, launcher, launcher_forwarder)
print('runtime: only an application looks, only ours built before are rebuilt in place, Autorun last; '
      'the launcher updates them once it is up; the log says the title\'s video capture')
runtime_mutants = {
    'the homebrew menu asks ns too': ('    if (appletGetAppletType() != AppletType_Application) return 0;\n    if (!(nacp', '    if (!(nacp'),
    'someone else\'s rebuilt': ('    return !wine_nx_forwarder_nacp_state( nacp, sizeof(*nacp), id );',
                                '    return wine_nx_forwarder_nacp_state( nacp, sizeof(*nacp), id ) <= 0;'),
    'installed afresh': ('        if (!rc) rc = wine_nx_forwarder_update( &request, &step );',
                         '        if (!rc) rc = wine_nx_forwarder_install( &request, &step );'),
    'the launcher never told': ('            .update_forwarders = launcher_update_forwarders,\n', ''),
    'the shortcut\'s icon lost': ('.icon = icon, .icon_size = icon_size, .game_id = stale->game_id',
                                  '.icon = wine_nx_icon_any, .icon_size = wine_nx_icon_any_size, .game_id = stale->game_id'),
    'the title\'s NACP not logged': ('    runtime_log_video_capture();\n', ''),
    'the pool limit not logged': ('svcGetResourceLimitLimitValue( &limit, (Handle)limit_handle, LimitableResource_Memory )',
                                  'svcGetResourceLimitPeakValue( &limit, (Handle)limit_handle, LimitableResource_Memory )'),
    'Autorun\'s short resource not rebuilt': (
        '        else if (bits == 39 && !runtime_forwarder_skipped( id ) && runtime_forwarder_resource_short( id ))\n', '        else if (0)\n'),
    'short again after the restart, rebuilt for ever': ('        runtime_forwarder_skip( id );\n        return 0;\n', '        return 1;\n'),
    'another forwarder\'s resource judged': (
        'svcGetInfo( &program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0 ) ) || program != id) return 0;',
        'svcGetInfo( &program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0 ) )) return 0;'),
    'not repeated in the game\'s log': (
        '        if (runtime_video_capture_note[0]) log_line( "[FORWARDER] %s", runtime_video_capture_note );\n', ''),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        runtime_checks(runtime.replace(old, new), launcher, launcher_forwarder)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')
launcher_mutants = {
    'never asked': ('    if (l->ui.running) launcher_forwarder_update_all( &l->ui, options );\n', ''),
}
for name, (old, new) in launcher_mutants.items():
    assert launcher.count(old) == 1, name
    try:
        runtime_checks(runtime, launcher.replace(old, new), launcher_forwarder)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: launcher, {name}')
        continue
    raise AssertionError(f'mutant survived: launcher, {name}')
print(f'Forwarder update check passed; scratch in {work}')
