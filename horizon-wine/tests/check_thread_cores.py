#!/usr/bin/env python3
"""Where a thread runs, in [THREADS] (thread_profile.h
nx_prof_seen_cores; thread_profile.c core_note, wine_nx_kernel_enter,
core_ticks_told, wine_nx_thread_report; runtime.c wine_nx_frames_now).

Mesosphere keeps a thread's ticks for all cores together; its count by core
is 0 outside debug kernels (KThread::GetCpuTime(core_id), 1.11.1). So a Wine
thread looks at its core at its system calls, once a millisecond at most.

1. tests/thread_profile.c on mutants of nx_prof_seen_cores: each must fail it.
2. The runtime's part on a mocked kernel: the looks are rate-limited and
   counted by core, core 3 too; [THREADS] gives @ideal[seen] for a Wine
   thread free on several cores or seen off its one, nothing more for one on
   its core or for a server connection thread, [?] for an interval without a
   look; the kernel's count by core is tried once, for the busiest thread,
   and said to be 0 (Mesosphere) or what it is (a kernel that keeps it). Each
   mutant of the source must fail it.
3. The wiring: the look comes with every system call of a Wine thread that
   has a frame, before the stop word; the frames for [CORES] fps are the four
   counts [PROGRESS] frames= sums, read without the presenter's lock.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
header = (hw / 'source/thread_profile.h').read_text()
profile = (hw / 'source/thread_profile.c').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text()
work = Path(tempfile.mkdtemp(prefix='thread-cores-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']


def function(text, name):
    match = re.search(r'^(?!\s)[^\n;{}=]*\b' + re.escape(name) + r'\(', text, re.M)
    assert match, name
    end = text.index('{', match.end()) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[match.start():end] + '\n'


def mutate(text, name, old, new):
    assert text.count(old) == 1, name
    return text.replace(old, new)


def compile_run(name, files, args=(), extra=()):
    tree = work / name
    for file, text in files.items():
        (tree / file).parent.mkdir(parents=True, exist_ok=True)
        (tree / file).write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, *flags, *extra, f'-I{tree / "source"}', str(tree / 'test.c'), '-o', str(exe)],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return [subprocess.run([str(exe), arg], capture_output=True, text=True, timeout=60) for arg in args or ('',)]


def must_fail(name, run):
    if all(result.returncode == 0 for result in run()):
        raise AssertionError(f'mutant survived: {name}')
    print(f'mutant fails as it should: {name}')


# 1. The header's rule.
unit = (hw / 'tests/thread_profile.c').read_text()


def unit_run(name, text):
    # tests/thread_profile.c includes ../source/thread_profile.h.
    return compile_run('unit-' + name, {'source/thread_profile.h': text,
                                        'tests/test.c': unit, 'test.c': '#include "tests/test.c"\n'})


result = unit_run('original', header)[0]
assert result.returncode == 0, result.stderr
print(result.stdout, end='')
for name, (old, new) in {
    'a fifth not enough': ('(uint64_t)seen[best] * 5 < total', '(uint64_t)seen[best] * 4 < total'),
    'least first': ('(best == NX_PROF_CORES || seen[c] > seen[best])', '(best == NX_PROF_CORES || seen[c] < seen[best])'),
    'one core always shown': ('    return (mask & (mask - 1)) != 0 || outside;\n',
                              '    return (mask & (mask - 1)) != 0 || outside || 1;\n'),
    'seen off its core hidden': ('    return (mask & (mask - 1)) != 0 || outside;\n',
                                 '    return (mask & (mask - 1)) != 0 || (outside && 0);\n'),
    'no question mark': ("    if (!total) buf[n++] = '?';\n", ''),
    'a core off the mask dropped under a fifth': ('&& (mask & (UINT64_C(1) << best))) continue;', ') continue;'),
    # The program's sound threads.
    'sound names in one case only': ("text[i] >= 'A' && text[i] <= 'Z' ? (char)(text[i] - 'A' + 'a') : text[i];",
                                     'text[i];'),
    'Wwise\'s thread not named': ('"wwise", "ak::", "xaudio"', '"wwise", "xaudio"'),
    'FMOD\'s library not known': ('{ "fmod", "xaudio", "x3daudio"', '{ "xaudio", "x3daudio"'),
    'siblings of a C runtime\'s entry': ('        if (n > NX_AUDIO_SIBLINGS_MAX) continue;\n', ''),
    'siblings without a writer': ('        if (!(marks[i] & NX_AUDIO_WRITER) || !starts[i]) continue;\n',
                                  '        if (!starts[i]) continue;\n'),
    'unknown entries taken for one': ('        if (!(marks[i] & NX_AUDIO_WRITER) || !starts[i]) continue;\n',
                                      '        if (!(marks[i] & NX_AUDIO_WRITER)) continue;\n'),
}.items():
    must_fail('header, ' + name, lambda: unit_run(re.sub(r'\W+', '-', name), mutate(header, name, old, new)))

# 2. The runtime's part on a mocked kernel.
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "thread_profile.h"
typedef uint64_t u64;
typedef uint32_t u32, Handle, Result;
typedef int32_t s32;
#define NX_PROF_MAX_THREADS 8
#define NX_PROF_LINE 1000
#define R_SUCCEEDED(r) (!(r))
#define R_FAILED(r) (!!(r))
#define InfoType_ThreadTickCount 25
#define TEN_S (10ull * 19200000)
static u64 now_tick = 1000, h_ticks[NX_PROF_MAX_THREADS], h_mask[NX_PROF_MAX_THREADS];
static s32 h_core[NX_PROF_MAX_THREADS];
static u32 current_core;
static int by_core;  /* a kernel that keeps a thread's ticks by core */
static unsigned int looks_asked, probes, nlines;
static char lines[16][NX_PROF_LINE + 24];
static int slot(Handle h) { assert(h >= 100 && h < 100 + NX_PROF_MAX_THREADS); return (int)(h - 100); }
static u64 armGetSystemTick(void) { return now_tick; }
static u64 armTicksToNs(u64 ticks) { return ticks * 625 / 12; }
static u32 svcGetCurrentProcessorNumber(void) { looks_asked++; return current_core; }
static Result svcGetThreadCoreMask(s32 *core, u64 *mask, Handle h)
{
    *core = h_core[slot(h)]; *mask = h_mask[slot(h)];
    return 0;
}
/* Mesosphere: the count by core of another thread is 0 (KThread::GetCpuTime(core_id)). */
static Result svcGetInfo(u64 *out, u32 type, Handle h, u64 sub)
{
    assert(type == InfoType_ThreadTickCount && sub < 4);
    probes++;
    *out = by_core ? h_ticks[slot(h)] / 4 : 0;
    return 0;
}
static uint64_t thread_ticks(Handle h) { return h_ticks[slot(h)]; }
static void wine_nx_runtime_trace(const char *line)
{
    assert(nlines < 16);
    snprintf(lines[nlines++], sizeof(lines[0]), "%s", line);
}
static int appendf(char *line, int len, const char *format, ...)
{
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(line + len, NX_PROF_LINE - len, format, args);
    va_end(args);
    assert(n >= 0 && n < NX_PROF_LINE - len);
    return len + n;
}
static int profiling;
static void sync_report(u64 interval) { (void)interval; }
static void server_report(void) {}
/* Two images: the program's at 0x140000000 (no export name) and fmodex.dll's. */
static int image_at(uint64_t address, void **base, char *name, size_t size)
{
    if (address - 0x140000000ull < 0x100000) { *base = (void *)0x140000000ull; snprintf(name, size, "%s", ""); return 1; }
    if (address - 0x10000000ull < 0x80000) { *base = (void *)0x10000000ull; snprintf(name, size, "%s", "fmodex.dll"); return 1; }
    return 0;
}
'''
tests = r'''
static void looks(struct nx_prof_thread *thread, u32 core, unsigned int count)
{
    unsigned int i;

    /* A system call a millisecond, and another in the same millisecond. */
    for (i = 0; i < count; i++)
    {
        current_core = core;
        now_tick += 19200;
        core_note(thread);
        core_note(thread);
    }
}

static void interval(u64 start, const unsigned int *permille)
{
    unsigned int i;

    now_tick = start + TEN_S;
    for (i = 0; i < 4; i++) h_ticks[i] += TEN_S * permille[i] / 1000;
}

int main(int argc, char **argv)
{
    static const unsigned int loads[4] = { 800, 300, 100, 50 };
    u64 start;

    by_core = argc > 1 && !strcmp(argv[1], "debug-kernel");
    /* The main thread free on cores 0-2, RenderingThread on core 2, the main
     * thread's server connection thread free too, 9w on core 0 alone but seen
     * on core 3 -- its mask changed between looks, say. */
    registry[0] = (struct nx_prof_thread){ .handle = 100, .tid = 4, .kind = 'w', .start = 0x140001000 };
    h_core[0] = -1; h_mask[0] = 7;
    registry[1] = (struct nx_prof_thread){ .handle = 101, .tid = 68, .kind = 'w', .name = "RenderingThread",
                                           .start = 0x140002000 };
    h_core[1] = 2; h_mask[1] = 4;
    registry[2] = (struct nx_prof_thread){ .handle = 102, .tid = 4, .kind = 's' };
    h_core[2] = -1; h_mask[2] = 7;
    registry[3] = (struct nx_prof_thread){ .handle = 103, .tid = 9, .kind = 'w', .start = 0x100002a0 };
    h_core[3] = 0; h_mask[3] = 1;
    wine_nx_thread_report();
    assert(!nlines);

    start = now_tick;
    looks(&registry[0], 0, 70);
    looks(&registry[0], 2, 30);
    looks(&registry[1], 2, 10);
    looks(&registry[3], 3, 5);
    assert(looks_asked == 115);
    assert(registry[0].core_seen[0] == 70 && registry[0].core_seen[2] == 30 && registry[3].core_seen[3] == 5);
    /* System calls, sampled by 64 (signal_arm64.c): 12544 a second for
     * RenderingThread, 64 for 9w -- under 100, not said. */
    registry[1].syscalls += 125440;
    registry[3].syscalls += 640;
    interval(start, loads);
    wine_nx_thread_report();
    /* 9w starts in fmodex.dll: the program's sound, said once and kept. */
    assert(nlines == 3);
    assert(!strcmp(lines[0], "[AUDIO] the game's sound thread: 9w (starts in a sound library), 5.0% of a core; "
                             "~audio in [THREADS]"));
    assert(registry[3].audio == NX_AUDIO_MODULE && registry[3].audio_said && !registry[0].audio && !registry[1].audio);
    assert(!strcmp(lines[1], "[THREADS] 4 threads use 1.25 cores: 4w:<exe+1000>@-1[0+2] 80.0% "
                             "68w:RenderingThread@2 30.0% sc=12.5k 4s@-1 10.0% 9w:<fmodex.dll+2a0>~audio@0[3] 5.0%"));
    if (by_core) assert(!strcmp(lines[2], "[CORES] thread ticks by core: 153600000 of 153600000 on 4 cores read"));
    else assert(!strcmp(lines[2], "[CORES] thread ticks by core: 0 of 153600000 on 4 cores read (not kept by this "
                                  "kernel); [THREADS] [n] is where a thread was seen at its system calls"));

    /* An interval without a look: [?] for the free one, nothing for 9w; the
     * kernel is asked once only. */
    start = now_tick;
    interval(start, loads);
    wine_nx_thread_report();
    assert(nlines == 4);
    assert(!strcmp(lines[3], "[THREADS] 4 threads use 1.25 cores: 4w:<exe+1000>@-1[?] 80.0% "
                             "68w:RenderingThread@2 30.0% 4s@-1 10.0% 9w:<fmodex.dll+2a0>~audio@0 5.0%"));
    assert(probes == 4);

    /* The main thread writes to the device, as a program mixing on it would;
     * RenderingThread named for sound: both said, each once. */
    wine_nx_thread_note_audio();
    snprintf(registry[1].name, sizeof(registry[1].name), "%s", "SoundRenderThread");
    /* And a new thread at 9w's entry: its module from the cache. */
    registry[4] = (struct nx_prof_thread){ .handle = 104, .tid = 12, .kind = 'w', .start = 0x100002a0 };
    h_core[4] = 1; h_mask[4] = 2;
    start = now_tick;
    interval(start, loads);
    wine_nx_thread_report();
    assert(nlines == 8);
    assert(!strcmp(lines[4], "[AUDIO] the game's sound thread: 4w (writes to the audio device), 80.0% of a core; "
                             "~audio in [THREADS]"));
    assert(!strcmp(lines[5], "[AUDIO] the game's sound thread: 68w:SoundRenderThread (its name), 30.0% of a core; "
                             "~audio in [THREADS]"));
    assert(!strcmp(lines[6], "[AUDIO] the game's sound thread: 12w (starts in a sound library), 0.0% of a core; "
                             "~audio in [THREADS]"));
    assert(strstr(lines[7], " 4w:<exe+1000>~audio@-1[?] 80.0% 68w:SoundRenderThread~audio@2 30.0% "));
    assert(registry[0].audio == NX_AUDIO_WRITER && registry[1].audio == NX_AUDIO_NAMED &&
           registry[4].audio == NX_AUDIO_MODULE);
    /* A server connection thread is never one. */
    assert(!registry[2].audio);
    puts(by_core ? "thread cores: a kernel that keeps ticks by core said so" :
                   "thread cores: looks once a millisecond by core, [THREADS] @ideal[seen] for free threads and "
                   "threads seen off their core, [?] without a look, Mesosphere's 0 by core said once");
    return 0;
}
'''


def runtime_run(name, text):
    shapes = text[text.index('enum nx_shader_affinity'):text.index('/* horizon.c:')]
    row = re.search(r'^struct nx_prof_row\s*\{.*?^\};\n', text, re.M | re.S)
    assert row, 'struct nx_prof_row'
    look = re.search(r'^#define NX_CORE_LOOK_TICKS .*\n', text, re.M)
    assert look, 'NX_CORE_LOOK_TICKS'
    part = fixture + shapes + row.group(0) + look.group(0)
    part += 'static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;\n'
    part += 'static struct nx_prof_thread registry[NX_PROF_MAX_THREADS];\n'
    part += ('static void profile_report(const struct nx_prof_row *rows, unsigned int count) '
             '{ (void)rows; (void)count; }\n')
    # [PHYSX] runs in tests/check_physx_threads.py.
    part += ('static void physx_report(const struct nx_prof_row *rows, unsigned int count) '
             '{ (void)rows; (void)count; }\n')
    part += 'static __thread struct nx_prof_thread *self_thread = &registry[0];\n'
    part += ''.join(function(text, f) for f in ('core_note', 'core_ticks_told', 'wine_nx_thread_note_audio',
                                                 'audio_marks', 'wine_nx_thread_report'))
    return compile_run('runtime-' + name, {'source/thread_profile.h': header, 'test.c': part + tests},
                       ('mesosphere', 'debug-kernel'), ['-pthread'])


for result in runtime_run('original', profile):
    assert result.returncode == 0, result.stderr
    print(result.stdout, end='')
for name, (old, new) in {
    'looks not rate-limited': ('    if (now - thread->core_looked < NX_CORE_LOOK_TICKS) return;\n', ''),
    'clock of the last look not kept': ('    thread->core_looked = now;\n', ''),
    'core 3 not counted': ('    if (core < NX_PROF_CORES)\n', '    if (core < 3)\n'),
    'looks never reset': ('            thread->core_reported[c] = looks;\n', ''),
    'calls never reset': ('            thread->syscalls_reported = calls;\n', ''),
    'calls said from 1 a second': ('        if (rate >= 100) snprintf(', '        if (rate >= 1) snprintf('),
    'calls not a second': ('rows[i].syscalls * 1000000000ull / armTicksToNs( interval )',
                           'rows[i].syscalls * 100000000ull / armTicksToNs( interval )'),
    'server threads shown': ("int shown = rows[i].kind == 'w' && nx_prof_seen_cores(",
                             'int shown = nx_prof_seen_cores('),
    'kernel asked every report': ('        core_ticks_said = 1;\n', ''),
    'entry point not copied': ('        row.start = __atomic_load_n( &thread->start, __ATOMIC_RELAXED );\n', ''),
    'module shown over a name': ('if (!rows[i].name[0] && rows[i].start && image_at(', 'if (rows[i].start && image_at('),
    'offset not from the image base': ('(unsigned long long)(rows[i].start - (uintptr_t)base) );',
                                       '(unsigned long long)rows[i].start );'),
    'sound marks not shown': ('                       rows[i].audio ? "~audio" : "", (int)rows[i].core,',
                              '                       "", (int)rows[i].core,'),
    'sound marks not kept': ('            __atomic_fetch_or( &thread->audio, marks[i] & ~NX_AUDIO_WRITER, __ATOMIC_RELAXED );\n', ''),
    'sound line said every report': ('                thread->audio_said = 1;\n', ''),
    'writer not noted': ('        __atomic_fetch_or( &thread->audio, NX_AUDIO_WRITER, __ATOMIC_RELAXED );\n', '        ;\n'),
    'names not looked at': ('        if (nx_thread_audio_name( rows[i].name )) marks[i] |= NX_AUDIO_NAMED;\n', ''),
    'modules not looked at': ('            if (audio) marks[i] |= NX_AUDIO_MODULE;\n', ''),
    'cached module forgotten': ('        else if (cache[c].audio) marks[i] |= NX_AUDIO_MODULE;\n', ''),
    'kernel\'s count by core taken for kept': (
        'sum ? "" : " (not kept by this kernel); [THREADS] [n] is where a thread was seen at its system calls"',
        '""'),
}.items():
    must_fail('runtime, ' + name, lambda: runtime_run(re.sub(r'\W+', '-', name), mutate(profile, name, old, new)))


# 3. The wiring.
def wiring(profile, runtime, signal):
    enter = function(profile, 'wine_nx_kernel_enter')
    assert ('        return NULL;\n    }\n    core_note( thread );\n'
            '    __atomic_store_n( &thread->frame, frame, __ATOMIC_SEQ_CST );') in enter
    frames = function(runtime, 'wine_nx_frames_now')
    for count in ('__atomic_load_n( &wine_nx_fb_frames, __ATOMIC_RELAXED ) +',
                  '__atomic_load_n( &wine_nx_gl_swaps, __ATOMIC_RELAXED ) : 0) +',
                  'wine_nx_compositor_frames_fast() +',
                  '__atomic_load_n( &wine_nx_vk_presents, __ATOMIC_RELAXED ) : 0);'):
        assert count in frames, count
    assert 'extern unsigned int wine_nx_frames_now( void ) __attribute__((weak));' in profile
    assert '    if (&wine_nx_frames_now) frames = wine_nx_frames_now();\n' in function(profile, 'spread_measure')
    # [THREADS] sc=: each Wine thread's count, kept through a pointer
    # of its own from its registration to its end, added to in the sampled
    # system calls.
    assert '__thread unsigned int *wine_nx_thread_syscalls;' in profile
    assert '        wine_nx_thread_syscalls = &registry[slot].syscalls;\n' in function(profile, 'wine_nx_thread_register')
    assert '    wine_nx_thread_syscalls = NULL;\n' in function(profile, 'wine_nx_thread_unregister')
    dispatch = function(signal, 'wine_nx_do_syscall')
    sampled = dispatch[dispatch.index('!(++wine_nx_syscall_sample & 63)'):dispatch.index('mrs %0, cntpct_el0')]
    assert 'if (wine_nx_thread_syscalls) __atomic_add_fetch( wine_nx_thread_syscalls, 64, __ATOMIC_RELAXED );' in sampled
    # [PROGRESS] sys_us=: the sampled calls that do not wait, in the sampled
    # branch's end; the waits ntdll's by handler, win32u's by number.
    ended = dispatch[dispatch.index('    if (sample_start)\n'):]
    assert ended.index('if (!syscall_waits( table_idx, func_idx, handler ))') < \
        ended.index('__atomic_add_fetch( &wine_nx_syscall_work_calls, 64, __ATOMIC_RELAXED );') < \
        ended.index('__atomic_add_fetch( &wine_nx_syscall_work_ticks, (end - sample_start) * 64, __ATOMIC_RELAXED );')
    waits = function(signal, 'syscall_waits')
    for name in ('NtWaitForSingleObject', 'NtWaitForMultipleObjects', 'NtSignalAndWaitForSingleObject',
                 'NtDelayExecution', 'NtRemoveIoCompletion', 'NtRemoveIoCompletionEx', 'NtWaitForAlertByThreadId',
                 'NtWaitForKeyedEvent', 'NtReleaseKeyedEvent'):
        assert f'(const void *){name} ' in waits or f'(const void *){name};' in waits, name
    assert 'if (table_idx == 1) return func_idx == 0x41b || func_idx == 0x4bb || func_idx == 0x5f8 || func_idx == 0x5fb;' in waits
    win32u = (root / 'dlls/win32u/win32syscalls.h').read_text()
    for number, name in ((0x41b, 'NtUserGetMessage'), (0x4bb, 'NtUserMsgWaitForMultipleObjectsEx'),
                         (0x5f8, 'NtUserWaitForInputIdle'), (0x5fb, 'NtUserWaitMessage')):
        assert f'SYSCALL_ENTRY( {0x1000 | number:#x}, {name},' in win32u, name
    progress = runtime[runtime.index('        if (&wine_nx_syscall_work_calls && &wine_nx_syscall_work_ticks)'):]
    progress = progress[:progress.index('#ifdef WINE_NX_BOX64_DYNAREC')]
    assert 'unsigned long long tenths = ticks * 100 / 192 / n;' in progress
    assert '" sys_us=%llu.%llu", tenths / 10, tenths % 10' in progress
    assert 'memmove( systop + size, systop, used + 1 );' in progress and 'last_work_calls = work_calls;' in progress
    # Put before sys_top, and kept when there is no top to say.
    assert runtime.index('if (!best_n[0]) systop[0] = 0;') < runtime.index('if (&wine_nx_syscall_work_calls &&')
    assert 'systop[0] = 0' not in progress


wiring(profile, runtime, signal)
for name, (which, old, new) in {
    'no look at a system call': ('profile', '    core_note( thread );\n', ''),
    'frames under the presenter\'s lock': ('runtime', '           wine_nx_compositor_frames_fast() +\n'
                                                      '           (&wine_nx_vk_presents',
                                           '           wine_nx_compositor_frames() +\n'
                                           '           (&wine_nx_vk_presents'),
    'Vulkan frames left out': ('runtime', '           (&wine_nx_vk_presents ? __atomic_load_n( &wine_nx_vk_presents, '
                                          '__ATOMIC_RELAXED ) : 0);\n}', '           0);\n}'),
    'fps never read': ('profile', '    if (&wine_nx_frames_now) frames = wine_nx_frames_now();\n', ''),
    'calls of a thread not counted': ('signal', '        if (wine_nx_thread_syscalls) __atomic_add_fetch( '
                                      'wine_nx_thread_syscalls, 64, __ATOMIC_RELAXED );\n', ''),
    'count of a thread not kept': ('profile', '        wine_nx_thread_syscalls = &registry[slot].syscalls;\n', ''),
    'count kept past the thread': ('profile', '    wine_nx_thread_syscalls = NULL;\n', ''),
    'waits counted as work': ('signal', '        if (!syscall_waits( table_idx, func_idx, handler ))\n', '        if (1)\n'),
    'a wait left out of the list': ('signal', 'handler == (const void *)NtDelayExecution ||', 'handler == NULL ||'),
    'win32u waits by the wrong numbers': ('signal', 'func_idx == 0x41b ||', 'func_idx == 0x41c ||'),
    'sys_us not in tenths': ('runtime', 'unsigned long long tenths = ticks * 100 / 192 / n;',
                             'unsigned long long tenths = ticks / 192 / n;'),
    'sys_us not kept from the last line': ('runtime', '            last_work_calls = work_calls;\n', ''),
    'sys_us lost without a top': ('runtime', '            last_work_ticks = work_ticks;\n',
                                  '            last_work_ticks = work_ticks;\n            systop[0] = 0;\n'),
}.items():
    texts = {'profile': profile, 'runtime': runtime, 'signal': signal}
    texts[which] = mutate(texts[which], name, old, new)
    try:
        wiring(**texts)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: wiring, {name}')
        continue
    raise AssertionError(f'mutant survived: wiring, {name}')
print(f'Thread cores check passed; scratch in {work}')
