#!/usr/bin/env python3
"""The audio pump sets its clients' events through a thread of its own
(horizon-wine/source/audio_unix.c: nx_signal, nx_signal_batch_locked,
nx_signal_loop, nx_signal_wait_locked; the switch audio-signal-thread in
runtime.c, WINE_NX_AUDIO_SIGNAL_THREAD).

NtSetEvent is a request to the program's server and waits for its object lock;
DmC's sound broke up twice while the socket poller held that lock 54 and 71 ms
and the pump, setting the events under audio_lock, stood with it


1. tests/audio_signal.c on real threads, the server answering in 80 ms: the
   pump keeps its looks (late < 40 ms) and a client gets audio_lock at once;
   both streams' events are set, asks in between folded; the [AUDIO] line says
   signal=thread with the slow sets in signal_max_us and signal_wait_max_us.
   No set after nx_release_stream or nx_stop returns, though the signal thread
   goes on with the next batch. 20 streams, more than a batch on the stack:
   every one is set (the pump asks again before a slow batch ends, and a batch
   of fixed size would take the same first streams each time). Switched off: the pump sets them and stands
   (late >= 70 ms), signal=pump.
2. tests/audio_backend.c, the pump model and the gap blame, still passes with
   the signal thread in the way.
3. runtime.c reads the setting and hands it over.
Each mutant must fail."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source_path = root / 'horizon-wine/source/audio_unix.c'
source = source_path.read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text(errors='surrogateescape')


def pe_include():
    for candidate in (os.environ.get('WINE_NX_PE_BUILD_DIR'), root / 'horizon-wine/build-wine-amd64-pe',
                      Path.home() / 'autorun/horizon-wine/build-wine-amd64-pe'):
        if candidate and (Path(candidate) / 'include/audioclient.h').exists():
            return Path(candidate) / 'include'
    raise SystemExit('no Wine PE build headers (audioclient.h): set WINE_NX_PE_BUILD_DIR')


flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
         '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-pthread',
         '-I', str(root / 'horizon-wine/tests/audio-shims'), '-I', str(root / 'horizon-wine/source'),
         '-I', str(root / 'include'), '-I', str(pe_include())]
cc = os.environ.get('CC', 'clang')


def build_run(tmp, test, text, name):
    """Build tests/<test> against the backend text; returns (built, passed, output)."""
    src = Path(tmp) / f'{name}.c'
    src.write_text(text)
    exe = Path(tmp) / name
    built = subprocess.run([cc, *flags, f'-DNX_AUDIO_SOURCE="{src}"', str(root / 'horizon-wine/tests' / test),
                            '-o', str(exe)], capture_output=True, text=True)
    if built.returncode:
        return False, False, built.stderr
    ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    return True, ran.returncode == 0, ran.stdout + ran.stderr


with tempfile.TemporaryDirectory() as tmp:
    built, passed, output = build_run(tmp, 'audio_signal.c', source, 'signal')
    print(output, end='')
    assert built and passed, output
    built, passed, output = build_run(tmp, 'audio_backend.c', source, 'backend')
    assert built and passed, output
    print('pump model with the signal thread: passes')

    mutants = [
        ('the pump sets the events itself', 'if (signal_thread && !signal_quit)\n',
         'if (0 && signal_thread && !signal_quit)\n'),
        ('the signal thread not woken', '            if (signal_pending) pthread_cond_signal(&signal_cond);\n', ''),
        ('a batch of a fixed size', 'if (wanted > NX_SIGNAL_BATCH && wanted > signal_capacity)', 'if (0)'),
        ('release does not wait for a set', '    /* The client may close its event once this returns. */\n'
         '    nx_signal_wait_locked();\n', ''),
        ('stop does not wait for a set', '    s->signal_wanted = FALSE;\n    nx_signal_wait_locked();\n'
         '    if (!nx_any_running() && output_running) nx_reopen_output();',
         '    s->signal_wanted = FALSE;\n    if (!nx_any_running() && output_running) nx_reopen_output();'),
        ('the switch ignored', 'return !value || strcmp(value, "0");', 'return value || !value;'),
        ('asks not folded', 'if (s->signal_wanted) audio_stats.signals_merged++;', '(void)0;'),
        ('the wait not counted', 'if (done > asked && done - asked > audio_stats.signal_wait_max_ns)',
         'if (0)'),
    ]
    for name, old, new in mutants:
        assert source.count(old) == 1, name
        built, passed, output = build_run(tmp, 'audio_signal.c', source.replace(old, new), 'mutant')
        assert not (built and passed), f'mutant passes: {name}'
        print(f'mutant fails as it should: {name}')

    # The resampler: linear between frames, a frame late, across writes.
    backend_mutants = [
        ('nearest frame again', '                    if (s->linear)\n',
         '                    if (0)\n'),
        ('the switch ignored', 's->linear = s->source_rate != NX_RATE && nx_linear_resample_wanted();',
         's->linear = s->source_rate != NX_RATE;'),
        ('48 kHz resampled too', 's->linear = s->source_rate != NX_RATE && nx_linear_resample_wanted();',
         's->linear = nx_linear_resample_wanted();'),
        ('the stream line without the resampler', '" resample=linear"', '""'),
        ('the frame before forgotten across writes',
         'int before = src_frame ? nx_source_sample(s, src - s->source_frame_bytes, c) : s->last[c];',
         'int before = src_frame ? nx_source_sample(s, src - s->source_frame_bytes, c) : 0;'),
        ('a silent write remembered', 's->last[c] = p->flags & AUDCLNT_BUFFERFLAGS_SILENT ? 0 : nx_source_sample(s, src, c);',
         's->last[c] = nx_source_sample(s, src, c);'),
        ('kept past a reset', '            memset(s->last, 0, sizeof(s->last));\n', ''),
        ('the weight the wrong way', '(INT64)(sample - before) * frac / NX_RATE', '(INT64)(sample - before) * (NX_RATE - frac) / NX_RATE'),
    ]
    for name, old, new in backend_mutants:
        assert source.count(old) == 1, name
        built, passed, output = build_run(tmp, 'audio_backend.c', source.replace(old, new), 'mutant')
        assert not (built and passed), f'mutant passes: {name}'
        print(f'mutant fails as it should: backend, {name}')

# The setting: read, reset per game, handed over before Wine starts.
assert 'static int runtime_audio_signal_thread = 1;' in runtime
assert 'launcher_kv_get( &kv, "audio-signal-thread", value, sizeof(value) )' in runtime
assert 'setenv( "WINE_NX_AUDIO_SIGNAL_THREAD", runtime_audio_signal_thread ? "1" : "0", 1 );' in runtime
assert 'runtime_audio_signal_thread = 1;\n' in runtime.split('runtime_async_key_poll = 1;', 1)[1][:200]
# audio-linear-resample: settings.json, then the game's,
# kept over the per-game defaults, handed over and said.
assert 'wine_nx_config_bool( &runtime_config, "audio-linear-resample", 1 );' in runtime
assert 'runtime_audio_linear_resample = runtime_audio_linear_resample_all;\n' in \
    runtime.split('runtime_async_key_poll = 1;', 1)[1][:300]
assert 'launcher_kv_get( &kv, "audio-linear-resample", value, sizeof(value) )' in runtime
handed = runtime.index('setenv( "WINE_NX_AUDIO_LINEAR_RESAMPLE", runtime_audio_linear_resample ? "1" : "0", 1 );')
assert runtime.index('launcher_kv_get( &kv, "audio-linear-resample"') < handed < \
    runtime.index('(audio-linear-resample, %s)', handed)
print('Audio signal thread: all cases and mutants pass')
