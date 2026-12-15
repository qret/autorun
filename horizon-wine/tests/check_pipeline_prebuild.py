#!/usr/bin/env python3
"""The shader prebuild before a game:
horizon-wine/source/pipeline_prebuild.c with the real codec and lavapipe.

1. tests/pipeline_prebuild/prebuild_test.c, under ASan and UBSan, one
   scenario per process: cold records each built once, libraries and compute
   before the LTO links, on 3 workers at 59 on cores 0-2 and one at 63 on
   core 3 with 8 MB stacks; a second start that finds the mark makes no
   Vulkan instance; Mesa's index gone builds everything again; the mark gone
   with Mesa's cache there probes all warm; new records past the mark are the
   only ones probed; FAIL_ON reaches VkPipelineCreateFlags2CreateInfo; a
   missing layout and a fast link are skipped, the last device recorded is
   built on (an older one when it cannot be made here), a pipeline by module
   identifier is only probed (its twin with code is built),
   a refused pipeline is not tried again, an out-of-memory one is; B leaves
   the built ones built; a driver crash or prebuild-crash-at restarts into
   the game with the key in the journal, and the next prebuild black-lists
   it; a hang is caught by the watch and leaves the process to be closed;
   three unfinished prebuilds stop them until the game's clean exit; a
   journal no prebuild wrote (a new file of the card's old bytes, which the
   host's journal_set_size gives as the console's card does; an old-format one) puts
   nothing in the black list, and an old-format mark is not read; Mesa's
   queue holds the workers back; FastLoad by its own rules;
   the memory line; the screen only for 8 cold or more.
2. Mutants of the prebuild, each of which must fail.

Lavapipe (mesa-vulkan-drivers) and libvulkan-dev are needed; without them
the check says so and stops.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
win32u = root / 'dlls/win32u'
source = root / 'horizon-wine/source'
here = root / 'horizon-wine/tests/pipeline_prebuild'
prebuild = (source / 'pipeline_prebuild.c').read_text()
cc = os.environ.get('WINE_NX_HOST_CC', 'clang' if shutil.which('clang') else 'cc')
icd = Path('/usr/share/vulkan/icd.d/lvp_icd.json')
if not icd.exists() or not Path('/usr/include/vulkan/vulkan.h').exists():
    raise SystemExit('lavapipe or the Vulkan headers are missing (mesa-vulkan-drivers, libvulkan-dev)')

SAN = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
WARN = ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-missing-field-initializers']
ENV = dict(os.environ, VK_ICD_FILENAMES=str(icd), ASAN_OPTIONS='detect_leaks=0',
           UBSAN_OPTIONS='print_stacktrace=1')

# Each scenario, and the second run of those a restart separates.
SCENARIOS = ['layout', 'cold', 'passes', 'many', 'libs', 'warm', 'tail', 'flags2', 'skips', 'devices', 'identifier', 'oom', 'cancel', ['crash'], ['crash-at'],
             ['hang'], 'slow', ['cancel-hang'], ['crash-innocent'], 'crash-wait', ['device-crash'], ['object-crash'], ['close-crash'], 'attempts', 'clean', 'clean-first', 'clean-unseen', 'clean-b', 'restarted', 'torn', 'nothing', 'foreign', 'backpressure', 'boost-on', 'boost-high', 'boost-lower',
             'boost-refused', 'boost-off', 'boost-home', 'boost-cancel', 'memory', 'quiet', 'samplers', 'stalled', 'close-slow', 'nested']


def compile_object(directory, src, name, flags, werror=True):
    obj = directory / name
    warn = WARN if werror else [w for w in WARN if w != '-Werror']
    subprocess.run([cc, '-std=gnu11', '-g', '-O1', *warn, *SAN, *flags, '-c', str(src), '-o', str(obj)], check=True)
    return obj


def build_common(directory):
    codec = compile_object(directory, win32u / 'nx_pipeline_codec.c', 'codec.o',
                           ['-D__SWITCH__', '-D_WIN64', '-DWINE_UNIX_LIB', '-D__WINESRC__',
                            '-I', str(win32u), '-I', str(root / 'include')])
    test = compile_object(directory, here / 'prebuild_test.c', 'test.o', ['-I', str(win32u), '-I', str(source)])
    return [codec, test]


def build(directory, common, text, name, werror=True):
    src = directory / f'{name}.c'
    src.write_text(text)
    # a mutant may leave a function or a variable unused
    obj = compile_object(directory, src, f'{name}.o', ['-I', str(source), '-I', str(win32u)], werror)
    exe = directory / name
    subprocess.run([cc, *SAN, *map(str, common), str(obj), '-lvulkan', '-lzstd', '-lpthread', '-o', str(exe)],
                   check=True)
    return exe


def run_scenario(exe, scenario, work):
    """0 = passed; the output for the failure otherwise."""
    names = [scenario] if isinstance(scenario, str) else scenario
    name = names[0]
    folder = Path(tempfile.mkdtemp(prefix=f'{name}-', dir=work))
    out = ''
    runs = [[name, str(folder)]] + ([[name, str(folder), '2']] if isinstance(scenario, list) else [])
    for args in runs:
        try:
            result = subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=120, env=ENV)
        except subprocess.TimeoutExpired:
            return f'{" ".join(args)}: timed out'
        out += result.stdout + result.stderr
        if result.returncode or f'scenario {name}' not in result.stdout:
            return f'{" ".join(args)}: exit {result.returncode}\n{out}'
    shutil.rmtree(folder, ignore_errors=True)
    return 0


def run_all(exe, work, stop_early):
    failures = []
    with ThreadPoolExecutor(max_workers=6) as pool:
        for scenario, outcome in zip(SCENARIOS, pool.map(lambda s: run_scenario(exe, s, work), SCENARIOS)):
            if outcome:
                failures.append((scenario, outcome))
                if stop_early:
                    break
    return failures


MUTANTS = {
    'no FAIL_ON in the probe': ('    if (probe) pb_fail_on( rec->type, create_info );\n', ''),
    'FAIL_ON not in flags2': ('            flags2->flags |= PB_FAIL_ON;\n', ''),
    'no second pass': ('            if (job->pass == 2) second[pass2++] = items[i];\n            else items[pass1++] = items[i];',
                       '            items[pass1++] = items[i];'),
    'mark ignores the file length': ('ctx->mark.length == (uint64_t)st.st_size && ', ''),
    'Mesa index not looked at': ('index_size >= ctx->mark.mesa_index)\n            return PREBUILD_START;',
                                 '1)\n            return PREBUILD_START;'),
    'everything probed again': ('    from = ctx->cold_mesa ? 0 : ctx->mark.length;', '    from = 0;'),
    'mark over what is not built': ('        if (!pb_job_done( &ctx->jobs[i] ))\n', '        if (0)\n'),
    'journal not folded': ('        folded = pb_journal_fold( ctx->journal, &ctx->mark, &attempts, &devices, &foreign );\n',
                           '        folded = devices = foreign = 0;\n'),
    'journal not zeroed': ('pb_platform->journal_write( journal, now, zeros + now, PB_JOURNAL_SIZE - now )', '0'),
    'journal of any bytes folded': ('    if (memcmp( &words[0], PB_JOURNAL_MAGIC, 8 ) || !words[PB_ATTEMPTS_WORD] ||\n'
                                    '        words[PB_ATTEMPTS_WORD] > PREBUILD_ATTEMPTS_MAX)\n',
                                    '    if (0)\n'),
    'journal attempts not checked': (' || !words[PB_ATTEMPTS_WORD] ||\n        words[PB_ATTEMPTS_WORD] > PREBUILD_ATTEMPTS_MAX)\n',
                                     ')\n'),
    'old mark read': ('strncmp( line, "nxpipe-prebuilt 2", 17 )', 'strncmp( line, "nxpipe-prebuilt ", 16 )'),
    'no journal slot': ('    pb_journal_set( ctx, w->index, rec->key );\n', ''),
    'attempts not counted': ('    if (attempts >= PREBUILD_ATTEMPTS_MAX)', '    if (0)'),
    'out of memory taken as refused': ('    else if (vr == VK_ERROR_OUT_OF_HOST_MEMORY || vr == VK_ERROR_OUT_OF_DEVICE_MEMORY) '
                                       'job->state = JOB_RETRY;\n', ''),
    'core 3 at 59': ('        layout->priority[base] = PREBUILD_PRIORITY_CORE3;', '        layout->priority[base] = PREBUILD_PRIORITY;'),
    'no core 3 by default': ('        extra = !!options->core3;', '        extra = 0;'),
    'small stacks': ('PREBUILD_STACK, pb_worker_main', '65536 * 4, pb_worker_main'),
    'no back pressure': ('        pb_back_pressure( w );\n', ''),
    'a pipeline after the stop': ('        if (__atomic_load_n( &ctx->stop, __ATOMIC_ACQUIRE )) return;\n    }\n', '    }\n'),
    'libraries destroyed after a crash': ('        if (!__atomic_load_n( &ctx->crashed, __ATOMIC_ACQUIRE ) && '
                                          '!__atomic_load_n( &ctx->restart, __ATOMIC_ACQUIRE ))\n', ''),
    'boost at once': ('now - ctx->build_started_us >= PREBUILD_BOOST_AFTER_MS * 1000ull', '1'),
    'boost above FastLoad': ('        if (watch->clk_load[0] >= PREBUILD_BOOST_MHZ) watch->boost = BOOST_NOT_NEEDED;\n        else ',
                             '        '),
    'boost kept when the clock fell': ('watch->clk_boost[0] < watch->clk_load[0])', '0)'),
    'boost kept at HOME': ('    if (watch->boost == BOOST_ON && !pb_platform->in_focus()) pb_boost_off( ctx, watch, BOOST_UNDONE );\n', ''),
    'boost kept at the end': ('    pb_boost_end( watch );\n    if (result != WAIT_RESTART)', '    if (result != WAIT_RESTART)'),
    'boost off after the close': ('    pb_boost_end( watch );\n    if (result != WAIT_RESTART)\n    {\n'
                                  '        int closed = pb_on_helper( ctx, pb_helper_close, NULL );\n',
                                  '    if (result != WAIT_RESTART)\n    {\n'
                                  '        int closed = pb_on_helper( ctx, pb_helper_close, NULL );\n'
                                  '        pb_boost_end( watch );\n'),
    'device made on the launcher thread': ('    if (!(thread = pb_platform->thread_start( h->core,',
                                           '    if (1 || !(thread = pb_platform->thread_start( h->core,'),
    'device kept back for good': ('            if (ctx->mark.devblock_left[b] > 0)\n', '            if (1)\n'),
    'device kept back taken as done': ('ctx->device_later ? JOB_DEVICE_LATER : JOB_DEVICE;', 'JOB_DEVICE;'),
    'device blamed for its objects': ('            pb_journal_set( ctx, PB_DEVICE_SLOT, 0 );\n            return d;',
                                      '            return d;'),
    'device not blamed for its close': ('    pb_journal_set( ctx, PB_DEVICE_SLOT, device_key );\n', ''),
    'no watch': ('    return started && now > started && now - started >= pb_watchdog_ms( ctx ) * 1000ull;',
                 '    return 0;'),
    'hung kept after the pipeline': ('    ctx->hung = hung;\n', '    ctx->hung |= hung;\n'),
    'no watch after B': ('        if (pb_watch_tick( ctx, now )) return WAIT_RESTART;\n', ''),
    'no screen after B': ('                               "Starting the game: finishing the shader being made" );',
                          '                               "" );'),
    'innocent blamed': ('                pb_journal_acquit( ctx, w->index );\n', ''),
    'crash not noted': ('    __atomic_store_n( &ctx->crashed, 1, __ATOMIC_RELEASE );\n    __atomic_store_n( &ctx->stop, 1, __ATOMIC_RELEASE );\n    return 1;',
                        '    return 0;'),
    'crashed worker not ended': ('    pb_platform->thread_exit_self();\n', ''),
    'B ignored': ('                return WAIT_CANCELLED;\n', ''),
    'screen for few': ('(ctx->phase != PHASE_PROBE && ctx->cold_total >= PREBUILD_SCREEN_MIN)', '(ctx->phase != PHASE_PROBE)'),
    'device features dropped': ('    if ((vr = create_device( ctx->gpu, device_info, NULL, &ctx->device )) != VK_SUCCESS)',
                                '    ((VkDeviceCreateInfo *)device_info)->enabledExtensionCount = 0;\n'
                                '    ((VkDeviceCreateInfo *)device_info)->pNext = NULL;\n'
                                '    if ((vr = create_device( ctx->gpu, device_info, NULL, &ctx->device )) != VK_SUCCESS)'),
    'oldest device first': ('    for (d = (int)ctx->nrecs; d-- > 0;)\n    {\n        const struct pb_rec *rec = &ctx->recs[d];',
                            '    for (d = 0; d < (int)ctx->nrecs; d++)\n    {\n        const struct pb_rec *rec = &ctx->recs[d];'),
    'built by identifier': ('job->ident ? JOB_IDENT : JOB_COLD', 'JOB_COLD'),
    'libraries flushed in a link': ('    if (w->libs == PB_LIBS_MAX && !pb_libs_evict( w )) return PB_LIBS_FULL;',
                                    '    if (w->libs == PB_LIBS_MAX) pb_libs_flush( w );'),
    'a held library not kept for its link': ('            if (i < w->libs_old)\n', '            if (0)\n'),
    'libraries not kept': ('    w->lib[w->libs++] = library;', '    ctx->destroy_pipeline( ctx->device, library, NULL );'),
    'memory line never': ('    if (watch.memory_known && watch.mem_after >= 0 &&', '    if (0 &&'),
    'mark knows only the length': ('    if (!mark->found || !mark->head_known || mark->length < NXP_FILE_HEADER_SIZE) return 0;\n',
                                   '    if (mark->found) return 1;\n'),
    'mark over a torn tail': ('stop < ctx->nrecs ? ctx->recs[stop].offset : ctx->sound,',
                              'stop < ctx->nrecs ? ctx->recs[stop].offset : ctx->file_size,'),
    'clean exit over what was not built': ('        else if (mark.length < start_size) why', '        else if (0) why'),
    'clean exit without the start': ('    if (!known) why = "Autorun did not see', '    if (0) why = "Autorun did not see'),
    'clean exit keeps the journal': ('        pb_platform->journal_close( journal, 1 );\n        if (foreign)',
                                     '        pb_platform->journal_close( journal, 0 );\n        if (foreign)'),
    'the launcher\'s start noted over': ('    if (pb_start.known && game && !strcmp( pb_start.game, game )) return;\n', ''),
    'a start without the launcher not noted': ('    if (pb_start.known && game && !strcmp( pb_start.game, game )) return;\n'
                                               '    pipeline_prebuild_note_start( game );\n', ''),
    'what a record refers to cut at 16': ('    if (deps->failed) return;\n',
                                                   '    if (deps->failed || deps->count == 16) return;\n'),
    'a stuck queue waited for': ('        else if (now - moved >= PREBUILD_QUEUE_STALL_MS * 1000ull)\n',
                                          '        else if (0)\n'),
    'the journal\'s header not flushed': ('            pb_platform->journal_write( ctx->journal, 0, words, sizeof(words) );\n'
                                          '            pb_journal_flush( ctx );\n',
                                          '            pb_platform->journal_write( ctx->journal, 0, words, sizeof(words) );\n'),
    'the device\'s slot not flushed': ('        if (slot == PB_DEVICE_SLOT && key) pb_journal_flush( ctx );\n', ''),
    'the journal left open at a restart': ('        if (pb_ended_all && ctx->journal)\n', '        if (0)\n'),
    'a long close taken for a hang': ('            written = done;\n            from = now;\n',
                                               '            written = done;\n'),
    'the screen still during the close': ('            ctx->ui->progress( ctx->ui->user, __atomic_load_n( &ctx->build_done, '
                                                   '__ATOMIC_RELAXED ), ctx->cold_total,\n',
                                                   '            if (0) ctx->ui->progress( ctx->ui->user, __atomic_load_n( '
                                                   '&ctx->build_done, __ATOMIC_RELAXED ), ctx->cold_total,\n'),
    'a library past a table its own filled': ('    if (w->libs == PB_LIBS_MAX && !pb_libs_evict( w ))\n    {\n'
                                                       '        ctx->destroy_pipeline( ctx->device, library, NULL );\n',
                                                       '    if (0)\n    {\n'
                                                       '        ctx->destroy_pipeline( ctx->device, library, NULL );\n'),
}


with tempfile.TemporaryDirectory(prefix='wine-nx-prebuild-') as d:
    directory = Path(d)
    work = directory / 'work'
    work.mkdir()
    common = build_common(directory)
    exe = build(directory, common, prebuild, 'prebuild')
    failures = run_all(exe, work, stop_early=False)
    for scenario, outcome in failures:
        sys.stderr.write(f'--- {scenario}\n{outcome}\n')
    if failures:
        raise SystemExit(f'pipeline prebuild test failed: {", ".join(str(s) for s, _ in failures)}')
    print(f'pipeline prebuild: {len(SCENARIOS)} scenarios pass on lavapipe')

    def mutant(item):
        name, (old, new) = item
        assert prebuild.count(old) == 1, f'mutant {name}: {prebuild.count(old)} matches'
        mdir = directory / ('m-' + ''.join(c if c.isalnum() else '-' for c in name))
        mdir.mkdir()
        try:
            mexe = build(mdir, common, prebuild.replace(old, new), 'prebuild', werror=False)
        except subprocess.CalledProcessError:
            return name, 'does not build'
        mwork = mdir / 'work'
        mwork.mkdir()
        return name, run_all(mexe, mwork, stop_early=True)

    survivors = []
    with ThreadPoolExecutor(max_workers=3) as pool:
        for name, outcome in pool.map(mutant, MUTANTS.items()):
            if outcome == 'does not build':
                print(f'MUTANT DOES NOT BUILD: {name}')
                survivors.append(f'{name} (does not build)')
            elif outcome:
                print(f'mutant fails as it should: {name} ({outcome[0][0]})')
            else:
                print(f'MUTANT LIVES: {name}')
                survivors.append(name)
    if survivors:
        raise SystemExit('mutants not caught: ' + ', '.join(survivors))
