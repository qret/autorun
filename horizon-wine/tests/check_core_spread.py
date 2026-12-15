#!/usr/bin/env python3
"""Thread spreading (horizon-wine/source/core_spread.h; thread_profile.c
core_idle_read, spread_measure, spread_round_locked, wine_nx_thread_balance;
the game setting thread-spread in launcher_settings.h, launcher.c, runtime.c).

1. tests/core_spread.c runs the rules on loads from an earlier build's logs
   (CloverPit, Test Drive Unlimited, The Forest) and on an earlier build's own
   [THREADS] and [CORES] lines (DmC 196, 197, 199; Fears to Fathom 202;
   Gloomwood); each of the header's mutants must fail it, an earlier build's two
   mistakes among them (room by the last round only, the main thread's core
   taken). With it the [CORES] line's diagnostics: what else
   ran on each core (other), our time on no known core (unplaced), fps.
2. The setting: on by default, thread-spread=0 read, written and read back
   (tests/launcher_settings.c on the tree and on mutants of the header); the
   runtime takes it from the game's settings and hands it over after the
   cores are configured; the launcher has a switch for it.
3. The runtime's own part, compiled from thread_profile.c against a kernel
   that gives a core's idle tick count only to a thread running on that core,
   as Horizon does: TDU's wined3d_cs leaves core 3 in the second round with
   its priority from before, comes back only once its hold is over, is not
   sent back by its own name; the measuring thread gets its cores back; core 3
   is not visited with four-cores off; nothing moves with thread-spread=0 or
   with the balancer off; a core busy until a round ago does not take the
   worker; the main thread's idle core does not either; [CORES] other puts
   each thread's ticks on its core or, free on several, where it was seen, and
   fps counts the frames of each 10 s. Each of a few mutants of the source must
   fail it.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import shutil
import subprocess
from concurrent.futures import ThreadPoolExecutor
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
header = (hw / 'source/core_spread.h').read_text()
test = (hw / 'tests/core_spread.c').read_text()
profile = (hw / 'source/thread_profile.c').read_text()
settings_h = (hw / 'source/launcher_settings.h').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
launcher = (hw / 'source/launcher.c').read_text()
work = Path(tempfile.mkdtemp(prefix='core-spread-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']


def build(name, sources, extra=()):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    for file, text in sources.items():
        (tree / file).write_text(text)
    exe = tree / 'test'
    built = subprocess.run([cc, *flags, *extra, f'-I{tree}', f'-I{hw / "source"}', str(tree / 'test.c'), '-o',
                            str(exe)], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return exe


# 1. The rules.
def rules(name, text):
    exe = build('rules-' + name, {'core_spread.h': text, 'test.c': test})
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)


result = rules('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr

header_mutants = {
    'moves made unconfirmed': ('    if (state->confirm < NX_SPREAD_CONFIRM) return NX_SPREAD_NONE;\n', ''),
    'held threads moved': ('return !thread->fixed && !thread->hold;', 'return !thread->fixed;'),
    'pinned threads moved': ('return !thread->fixed && !thread->hold;', 'return !thread->hold;'),
    'no room kept': ('nx_spread_room( &cores[c] ) < load + NX_SPREAD_ROOM', 'nx_spread_room( &cores[c] ) < load'),
    'a core not read takes threads': ('if (c == except || (led & (1u << c)) || !cores[c].known ||',
                                      'if (c == except || (led & (1u << c)) ||'),
    'alone on a full core sent back': (' || others < NX_SPREAD_ROOM) continue;',
                                       ' || others + 1000 < NX_SPREAD_ROOM) continue;'),
    'a light worker leaves core 3': ('waited = t->graphics ? t->load >= NX_SPREAD_WAITED ||',
                                     'waited = t->graphics ? t->load >= NX_SPREAD_LIGHT ||'),
    # Spilling onto core 3 (Mafia II).
    'the main thread spilled': ('if (t->main || t->graphics || t->helper ||', 'if (t->graphics || t->helper ||'),
    'a graphics worker spilled': ('if (t->main || t->graphics || t->helper ||', 'if (t->main || t->helper ||'),
    'spilled with a core 0-2 not full': ('if (!cores[c].known || cores[c].busy < NX_SPREAD_SATURATED) break;',
                                         'if (!cores[c].known) break;'),
    'spilled without room kept on core 3': ('t->load < NX_SPREAD_SPILL_MIN ||\n                nx_spread_room( &cores[NX_SPREAD_CORE3] ) < t->load + NX_SPREAD_ROOM',
                                            't->load < NX_SPREAD_SPILL_MIN ||\n                nx_spread_room( &cores[NX_SPREAD_CORE3] ) < t->load'),
    'a light thread spilled': ('t->load < NX_SPREAD_SPILL_MIN', 't->load < NX_SPREAD_LIGHT'),
    'spilled without four-cores': ('    if (four && cores[NX_SPREAD_CORE3].known)\n', '    if (cores[NX_SPREAD_CORE3].known)\n'),
    'a spilled thread never comes back': ('        if (!t->helper || t->core != NX_SPREAD_CORE3 ||',
                                          '        if (!t->graphics || !t->helper || t->core != NX_SPREAD_CORE3 ||'),
    # A thread brought back from a spill is the program's.
    'rule 1 sends a spilled thread to core 3': ('if (!t->graphics || !t->spread || t->helper ||',
                                                'if (!t->spread || t->helper ||'),
    'back to a full core 3': ('if (four && !(cores[NX_SPREAD_CORE3].known && cores[NX_SPREAD_CORE3].busy >= '
                              'NX_SPREAD_CORE3_FULL))', 'if (four)'),
    'a starving spilled thread waits for room': ('(t->graphics || (to = nx_spread_least( cores, led )) < 0)',
                                                 '(1 || (to = nx_spread_least( cores, led )) < 0)'),
    'a graphics worker back without room': ('(t->graphics || (to = nx_spread_least( cores, led )) < 0)',
                                            '((to = nx_spread_least( cores, led )) < 0)'),
    'back onto the main thread\'s core': ('if ((led & (1u << c)) || !cores[c].known) continue;\n        if (best < 0 ||',
                                          'if ((0 & led) || !cores[c].known) continue;\n        if (best < 0 ||'),
    'a spilled thread back before core 3 is full': (': starved && (!t->before || t->load < t->before);', ': starved || 1;'),
    # Back only when starving, or the mixer swings.
    'a spilled thread back once core 3 is 90% busy': (': starved && (!t->before || t->load < t->before);',
                                                      ': full || (0 && starved);'),
    'back while it runs all it ran': (': starved && (!t->before || t->load < t->before);', ': starved;'),
    'one left unmarked never back': (': starved && (!t->before || t->load < t->before);',
                                     ': starved && t->load < t->before;'),
    'starving at 90%': ('busy >= NX_SPREAD_STARVED;', 'busy >= NX_SPREAD_CORE3_FULL;'),
    'core 3 full not seen': ('full = cores[NX_SPREAD_CORE3].known && cores[NX_SPREAD_CORE3].busy >= NX_SPREAD_CORE3_FULL',
                             'full = cores[NX_SPREAD_CORE3].known && cores[NX_SPREAD_CORE3].busy >= 1001'),
    'core 3 used without four-cores': ('    for (i = 0; four && i < count; i++)', '    for (i = 0; i < count; i++)'),
    'the main thread moved apart': ('(int)i == main || ', ''),
    'the core\'s leader moved apart': ('(int)i == top[from] || ', ''),
    'apart without two threads fewer': ('crowd[c] + 2 > crowd[from]', 'crowd[c] + 1 > crowd[from]'),
    'busy read as idle': ('(unsigned int)(1000 - spent)', '(unsigned int)spent'),
    'room by the last round only': ('unsigned int busy = core->peak > core->busy ? core->peak : core->busy;',
                                    'unsigned int busy = core->busy;'),
    'a peak never fades': ('kept = state->peak[c] - state->peak[c] / NX_SPREAD_PEAK_KEEP;',
                           'kept = state->peak[c];'),
    'peaks not handed to the rules': ('        cores[c].peak = state->peak[c];\n', '        cores[c].peak = 0;\n'),
    'the main thread\'s core taken': ('if (threads[i].main && threads[i].core >= 0',
                                      'if (0 && threads[i].main && threads[i].core >= 0'),
    'apart to the main thread\'s core': ('if (c == from || (led & (1u << c)) || !cores[c].known ||',
                                         'if (c == from || !cores[c].known ||'),
    # The game's sound thread first.
    'sound first at 75%': ('all >= NX_SPREAD_AUDIO_BUSY * NX_SPREAD_CORE3', 'all >= 750 * NX_SPREAD_CORE3'),
    'sound first only when full': ('all >= NX_SPREAD_AUDIO_BUSY * NX_SPREAD_CORE3', 'all >= NX_SPREAD_SATURATED * NX_SPREAD_CORE3'),
    'sound not first': ('if (!t->audio || t->stay || t->main', 'if (1 || t->stay || t->main'),
    'sound first though kept': ('if (!t->audio || t->stay || t->main', 'if (!t->audio || t->main'),
    'sound kept spilled by the old rule': ('if (t->main || t->graphics || t->helper || t->stay ||', 'if (t->main || t->graphics || t->helper ||'),
    'the main thread first as sound': ('if (!t->audio || t->stay || t->main || t->graphics', 'if (!t->audio || t->stay || t->graphics'),
    'light sound sent': ('t->load < NX_SPREAD_AUDIO_MIN ||', 't->load < 50 ||'),
    'sound without room': ('t->core < 0 || t->core >= NX_SPREAD_CORE3 || t->load < NX_SPREAD_AUDIO_MIN ||\n                nx_spread_room( &cores[NX_SPREAD_CORE3] ) < t->load + NX_SPREAD_ROOM) continue;',
                           't->core < 0 || t->core >= NX_SPREAD_CORE3 || t->load < NX_SPREAD_AUDIO_MIN) continue;'),
    'sound and an unread core': ('for (c = 0; c < NX_SPREAD_CORE3 && cores[c].known; c++) all += cores[c].busy;',
                                 'for (c = 0; c < NX_SPREAD_CORE3; c++) all += cores[c].busy;'),
    'the sound line unsaid': ('thread->audio ? "the game\'s sound thread, audio-core3=0 keeps it; " : ""', '""'),
    'gaps before not the baseline': ('        a->before = sum;\n', '        a->before = sum * 0;\n'),
    'one gap more brings it back': ('if (a->during < a->before + NX_SPREAD_AUDIO_GAPS)', 'if (a->during < a->before + 1)'),
    'windows run on': ('if (++a->rounds >= NX_SPREAD_AUDIO_SPAN) a->during = a->rounds = 0;', '++a->rounds;'),
    'no hold after': ('    a->hold = NX_SPREAD_AUDIO_HOLD;\n', ''),
    'never struck out': ('if (++a->strikes < NX_SPREAD_AUDIO_STRIKES) return NX_SPREAD_AUDIO_BACK;', 'return NX_SPREAD_AUDIO_BACK;'),
    'a reset count read as gaps': ('a->read && gaps >= a->last ? gaps - a->last : 0', 'a->read ? gaps - a->last : 0'),
    'the first count read as gaps': ('a->read && gaps >= a->last ? gaps - a->last : 0', 'gaps >= a->last ? gaps - a->last : 0'),
    'gaps on core 3 as the baseline': ('        a->ring[a->at++ % NX_SPREAD_AUDIO_SPAN] = added;\n', ''),
    'allowed while held': ('return !a->off && !a->hold;', 'return !a->off;'),
    # [CORES] runtime threads: diagnostics only.
    'runtime threads not less from system': ('mine = (ours->ticks[c] + on[c]) * 1000 / span[c];',
                                             'mine = ours->ticks[c] * 1000 / span[c];'),
    'runtime threads free on cores put on one': ('if (cores && !(cores & (cores - 1))) on[__builtin_ctzll( cores )]',
                                                  'if (cores) on[__builtin_ctzll( cores )]'),
    'idle runtime threads named': ('        if (!share) continue;\n', ''),
    'a line with no runtime thread': ('    if (!named || len < 0 || (size_t)len >= size)\n',
                                      '    if ((!named && 0) || len < 0 || (size_t)len >= size)\n'),
    'system below zero wraps': ('left = mine >= shown[c].busy ? 0 : shown[c].busy - (unsigned int)mine;',
                                'left = shown[c].busy - (unsigned int)mine;'),
    # [CORES] other, unplaced and fps: diagnostics only.
    'other not less ours': ('other = mine >= shown[c].busy ? 0 : shown[c].busy - (unsigned int)mine;',
                            'other = shown[c].busy;'),
    'other below zero wraps': ('other = mine >= shown[c].busy ? 0 : shown[c].busy - (unsigned int)mine;',
                               'other = shown[c].busy - (unsigned int)mine;'),
    'split remainder lost': ('    ours->ticks[last] += ticks - given;\n', '    ours->ticks[last] += 0 * (ticks - given);\n'),
    'unplaced put on core 0': ('        ours->unplaced += ticks;\n', '        ours->ticks[0] += ticks;\n'),
    'one core taken from the looks': ('if (mask && !(mask & (mask - 1)) && mask < (1ull << NX_SPREAD_CORES))',
                                      'if (0)'),
    'fps in whole frames': ('(unsigned long long)frames * 10 * NX_SPREAD_TICK_HZ / ticks',
                            '(unsigned long long)frames * NX_SPREAD_TICK_HZ / ticks * 10'),
    'unplaced not said': ('if (ours->unplaced && window && (size_t)len < size)', 'if (0)'),
}
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))  # mutants side by side, read back in order
for name, (old, new) in header_mutants.items():
    assert header.count(old) == 1, name
runs = {name: pool.submit(rules, re.sub(r'\W+', '-', name), header.replace(old, new))
        for name, (old, new) in header_mutants.items()}
for name in header_mutants:
    result = runs[name].result()
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

# 2. The setting.
def settings_test(name, text):
    tree = work / ('settings-' + name)
    (tree / 'source').mkdir(parents=True)
    (tree / 'tests').mkdir()
    (tree / 'source/launcher_settings.h').write_text(text)
    shutil.copy(hw / 'source/dxvk_releases.h', tree / 'source/dxvk_releases.h')
    shutil.copy(hw / 'tests/launcher_settings.c', tree / 'tests/launcher_settings.c')
    subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                    str(tree / 'tests/launcher_settings.c'), '-o', str(tree / 'settings')], check=True)
    return subprocess.run([str(tree / 'settings')], capture_output=True, text=True, timeout=60).returncode


def setting_checks(runtime, launcher):
    default = runtime.index('        runtime_thread_spread = 1;\n')
    read = runtime.index('            runtime_thread_spread = settings.thread_spread;\n')
    cores = runtime.index('    wine_nx_thread_configure_cores( runtime_four_cores );\n')
    spread = runtime.index('    wine_nx_thread_configure_spread( runtime_thread_spread );\n')
    assert default < runtime.index('launcher_settings_read( &kv, &settings );', default) < read < cores < spread
    assert 'ADD_ROW( ROW_THREAD_SPREAD, SECTION_EMULATION, "Spread threads",' in launcher
    assert ('p->settings.thread_spread = action == UI_ACTION_RESET ? 1 : !p->settings.thread_spread;'
            in launcher)
    assert '    p->settings.thread_spread = 1;' in launcher


assert settings_test('original', settings_h) == 0, 'the settings host test fails'
setting_checks(runtime, launcher)
settings_mutants = {
    'off by default': ('launcher_setting_state( kv, "thread-spread" ) != 0',
                       'launcher_setting_state( kv, "thread-spread" ) == 1'),
    'never read': ('settings->thread_spread = launcher_setting_state( kv, "thread-spread" ) != 0;',
                   'settings->thread_spread = 1;'),
    'never written': ('launcher_kv_set( kv, "thread-spread", settings->thread_spread ? NULL : "0" ) &&', ''),
    'on written too': ('settings->thread_spread ? NULL : "0"', 'settings->thread_spread ? "1" : "0"'),
}
for name, (old, new) in settings_mutants.items():
    assert settings_h.count(old) == 1, name
runs = {name: pool.submit(settings_test, name.replace(' ', '-'), settings_h.replace(old, new))
        for name, (old, new) in settings_mutants.items()}
for name in settings_mutants:
    assert runs[name].result() != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: settings, {name}')
runtime_mutants = {
    'the setting not taken': ('            runtime_thread_spread = settings.thread_spread;\n', ''),
    'never handed over': ('    wine_nx_thread_configure_spread( runtime_thread_spread );\n', ''),
    'off by default': ('        runtime_thread_spread = 1;\n', '        runtime_thread_spread = 0;\n'),
}
for name, (old, new) in runtime_mutants.items():
    assert runtime.count(old) == 1, name
    try:
        setting_checks(runtime.replace(old, new), launcher)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')

# 3. The runtime's part on a mocked kernel.
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "thread_profile.h"
#include "core_spread.h"
#include "core_place.h"
#include "horizon_sync_lock.h"
typedef uint64_t u64;
typedef uint32_t u32, Handle, Result;
typedef int32_t s32;
#define NX_PROF_MAX_THREADS 16
#define NX_PROF_LINE 1000
#define CUR_PROCESS_HANDLE 0xffff8001u
#define CUR_THREAD_HANDLE 0xffff8000u
#define INVALID_HANDLE 0
#define InfoType_CoreMask 0
#define InfoType_PriorityMask 1
#define InfoType_IdleTickCount 10
#define R_SUCCEEDED(r) (!(r))
#define R_FAILED(r) (!!(r))
static s32 h_core[NX_PROF_MAX_THREADS], h_prio[NX_PROF_MAX_THREADS];
static u64 h_mask[NX_PROF_MAX_THREADS], h_ticks[NX_PROF_MAX_THREADS];
static unsigned int load[NX_PROF_MAX_THREADS];
static s32 self_core = 1;
static u64 self_mask = 7, process_cores = 15, idle_ticks[4], now_tick = 1000;
static unsigned int visits[4], nlines;
static char lines[256][300];
static int slot(Handle h) { assert(h >= 100 && h < 100 + NX_PROF_MAX_THREADS); return (int)(h - 100); }
static Result svcGetInfo(u64 *out, u32 type, Handle handle, u64 sub)
{
    if (type == InfoType_CoreMask) { assert(handle == CUR_PROCESS_HANDLE && !sub); *out = process_cores; return 0; }
    if (type == InfoType_PriorityMask) { *out = UINT64_MAX; return 0; }
    assert(type == InfoType_IdleTickCount && handle == INVALID_HANDLE && sub < 4);
    /* Horizon's rule: the idle count of the core the calling thread runs on only. */
    if (self_mask != (1ull << sub)) return 0xe401;
    visits[sub]++;
    *out = idle_ticks[sub];
    return 0;
}
static Result svcGetThreadCoreMask(s32 *core, u64 *mask, Handle h)
{
    if (h == CUR_THREAD_HANDLE) { *core = self_core; *mask = self_mask; return 0; }
    *core = h_core[slot(h)]; *mask = h_mask[slot(h)];
    return 0;
}
Result __wrap_svcSetThreadCoreMask(Handle handle, s32 core, u32 mask);
#define svcSetThreadCoreMask __wrap_svcSetThreadCoreMask
static Result __real_svcSetThreadCoreMask(Handle h, s32 core, u32 mask)
{
    if (!mask || (mask & ~process_cores)) return 1;
    if (h == CUR_THREAD_HANDLE) { self_core = core; self_mask = mask; return 0; }
    h_core[slot(h)] = core; h_mask[slot(h)] = mask;
    return 0;
}
static Result svcGetThreadPriority(s32 *p, Handle h) { *p = h_prio[slot(h)]; return 0; }
static Result svcSetThreadPriority(Handle h, s32 p) { h_prio[slot(h)] = p; return 0; }
static void svcSleepThread(long long ns) { (void)ns; }
static u64 armGetSystemTick(void) { return now_tick; }
static uint64_t thread_ticks(Handle h) { return h_ticks[slot(h)]; }
static void wine_nx_runtime_trace(const char *line)
{
    assert(nlines < 256);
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
void horizon_follow_thread_cores(void *teb, unsigned int mask) __attribute__((weak));
'''
globals_ = r'''
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct nx_prof_thread registry[NX_PROF_MAX_THREADS];
static int four_cores_enabled = 1;
static int spread_enabled = 1;
int wine_nx_balance_enabled = 1;
/* The runtime's named threads: tests/core_spread.c has their line. */
unsigned int wine_nx_threads_named_ticks(struct nx_spread_native *out, unsigned int max)
{
    (void)out; (void)max;
    return 0;
}
'''
scenarios = r'''
/* audio_unix.c's playback gaps. */
unsigned int wine_nx_audio_underruns;
/* runtime.c's count of frames drawn. */
static unsigned int frames;
unsigned int wine_nx_frames_now(void) { return frames; }

static void thread_at(int i, unsigned int tid, const char *name, s32 core, unsigned int permille)
{
    registry[i] = (struct nx_prof_thread){ .handle = 100 + i, .tid = tid, .kind = 'w' };
    snprintf(registry[i].name, sizeof(registry[i].name), "%s", name);
    h_core[i] = core; h_mask[i] = 1u << core; h_prio[i] = 59;
    registry[i].main = tid == 4;  /* wine_nx_thread_register: the first Wine thread */
    load[i] = permille;
}

/* TDU: 4w@0 96.4% (its server thread's half a percent with it),
 * 20w:wined3d_cs@3 43.7% at priority 63, 40w@2 4.4%. */
static void tdu(void)
{
    thread_at(0, 4, "", 0, 964);
    thread_at(1, 20, "wined3d_cs", 3, 437);
    thread_at(2, 40, "", 2, 44);
    if (four_cores_enabled)
    {
        registry[1].helper = 1;
        registry[1].app_core = 1; registry[1].app_mask = 2; registry[1].app_priority = 59;
        h_prio[1] = 63;
    }
    else h_core[1] = 1, h_mask[1] = 2;
}

/* Two seconds of the busy shares given, then the balancer's call. */
static void round_of(unsigned int b0, unsigned int b1, unsigned int b2, unsigned int b3)
{
    const unsigned int busy[4] = { b0, b1, b2, b3 };
    u64 span = 2000ull * 19200;
    unsigned int c, i;

    now_tick += span;
    for (c = 0; c < 4; c++) idle_ticks[c] += span * (1000 - busy[c]) / 1000;
    for (i = 0; i < NX_PROF_MAX_THREADS; i++) if (registry[i].handle) h_ticks[i] += span * load[i] / 1000;
    wine_nx_thread_balance();
    /* The measuring thread is back on its own cores every time. */
    assert(self_core == 1 && self_mask == 7);
}

static int logged(const char *text)
{
    unsigned int i;
    for (i = 0; i < nlines; i++) if (strstr(lines[i], text)) return 1;
    return 0;
}

static unsigned int spilled(const char *text)
{
    unsigned int i, n = 0;
    for (i = 0; i < nlines; i++) n += !!strstr(lines[i], text);
    return n;
}

static unsigned int moves(void)
{
    unsigned int i, n = 0;
    for (i = 0; i < nlines; i++) n += !strncmp(lines[i], "[BALANCE]", 9);
    return n;
}

int main(int argc, char **argv)
{
    const char *scenario = argc > 1 ? argv[1] : "";
    unsigned int r;

    if (!strcmp(scenario, "off-core-3"))
    {
        tdu();
        wine_nx_thread_balance();  /* the first call only reads */
        round_of(978, 10, 61, 837);
        assert(!moves() && h_mask[1] == 8);
        round_of(978, 10, 61, 837);
        assert(logged("[BALANCE] spread 20w:wined3d_cs 3->1 43.7%: waited on at priority 63, core 3 83.7% busy, "
                      "core 1 99.0% free (#1)"));
        assert(h_mask[1] == 2 && h_core[1] == 1 && h_prio[1] == 59);
        assert(!registry[1].helper && registry[1].spread && registry[1].spread_hold == NX_SPREAD_HOLD);
        /* Its own name again does not send it back to core 3. */
        wine_nx_thread_set_name(20, "wined3d_cs");
        assert(h_mask[1] == 2 && h_prio[1] == 59);
        load[1] = 600;
        for (r = 0; r < 20; r++) round_of(978, 610, 61, 400);
        assert(moves() == 1 && h_mask[0] == 1);
        assert(logged("[CORES] busy over 10 s: 0 97.8% 1 61.0% 2 6.1% 3 40.0%; moves: 1 off core 3, 0 back, "
                      "0 over, 0 apart, 0 spilled"));
        assert(visits[0] && visits[1] && visits[2] && visits[3]);
    }
    else if (!strcmp(scenario, "back-to-core-3"))
    {
        tdu();
        wine_nx_thread_balance();
        round_of(978, 10, 61, 837);
        round_of(978, 10, 61, 837);
        assert(moves() == 1 && h_mask[1] == 2);
        /* A 60% thread of the game's joins it and cores 0-2 are full: back to
         * core 3, but only once its hold is over and that is wanted twice. */
        thread_at(3, 70, "", 1, 600);
        load[1] = 400;
        for (r = 1; r < NX_SPREAD_HOLD + NX_SPREAD_CONFIRM - 1; r++)
        {
            round_of(990, 1000, 960, 400);
            assert(moves() == 1 && h_mask[1] == 2);
        }
        round_of(990, 1000, 960, 400);
        assert(logged("[BALANCE] spread 20w:wined3d_cs 1->3 40.0%: core 1 100.0% busy, no room on cores 0-2 (#1)"));
        assert(h_mask[1] == 8 && h_prio[1] == 63 && registry[1].helper && !registry[1].spread);
        assert(h_mask[0] == 1 && h_mask[3] == 2);
        for (r = 0; r < 20; r++) round_of(990, 1000, 960, 400);
        assert(moves() == 2);
    }
    else if (!strcmp(scenario, "spread-off"))
    {
        wine_nx_thread_configure_spread(0);
        assert(logged("[CORES] thread spread off (thread-spread=0)"));
        tdu();
        wine_nx_thread_balance();
        for (r = 0; r < 20; r++) round_of(978, 10, 61, 837);
        assert(!moves() && h_mask[1] == 8 && h_prio[1] == 63);
        assert(logged("[CORES] busy over 10 s: 0 97.8% 1 1.0% 2 6.1% 3 83.7%; thread spread off"));
    }
    else if (!strcmp(scenario, "four-cores-off"))
    {
        four_cores_enabled = 0;
        tdu();
        wine_nx_thread_balance();
        for (r = 0; r < 20; r++) round_of(978, 437 + 10, 61, 300);
        assert(!moves() && h_mask[1] == 2 && !visits[3] && visits[0] && visits[2]);
        assert(logged("[CORES] busy over 10 s: 0 97.8% 1 44.7% 2 6.1%; moves: 0 off core 3"));
    }
    else if (!strcmp(scenario, "peak"))
    {
        /* A worker of the game at 85% on core 1 for three rounds, then still:
         * wined3d_cs, waited on from then, goes to core 2 (30%), not core 1. */
        tdu();
        thread_at(3, 44, "", 1, 850);
        load[1] = 200;
        wine_nx_thread_balance();
        for (r = 0; r < 3; r++) round_of(978, 860, 300, 600);
        load[1] = 437;
        load[3] = 0;
        round_of(978, 10, 300, 837);
        round_of(978, 10, 300, 837);
        assert(logged("[BALANCE] spread 20w:wined3d_cs 3->2 43.7%: waited on at priority 63, core 3 83.7% busy, "
                      "core 2 70.0% free (#1)"));
        assert(h_mask[1] == 4 && h_prio[1] == 59);
    }
    else if (!strcmp(scenario, "main-core"))
    {
        /* The main thread waits on core 0, cores 1 and 2 are full: wined3d_cs
         * stays on core 3 rather than share the main thread's core. */
        tdu();
        load[0] = 0;
        wine_nx_thread_balance();
        for (r = 0; r < 20; r++) round_of(5, 900, 900, 837);
        assert(!moves() && h_mask[1] == 8 && h_prio[1] == 63);
    }
    else if (!strcmp(scenario, "balancer-off"))
    {
        wine_nx_balance_enabled = 0;
        tdu();
        wine_nx_thread_balance();
        for (r = 0; r < 20; r++) round_of(978, 10, 61, 837);
        assert(!moves() && h_mask[1] == 8 && visits[3]);
        assert(logged("; thread spread off"));
    }
    else if (!strcmp(scenario, "other-fps"))
    {
        /* [CORES] other and fps, balancer off so nothing moves:
         * TDU's threads on their one core each, and 60w free on cores 0-2 at
         * 10%, seen on core 2 at its system calls in the first 10 s and not
         * at all in the next. 30 frames a second, then 45. The threads ran
         * before the first round, which counts on no core's account. */
        wine_nx_balance_enabled = 0;
        tdu();
        thread_at(3, 60, "", 2, 100);
        h_mask[3] = 7;
        for (r = 0; r < 4; r++) h_ticks[r] = 5000000;
        wine_nx_thread_balance();
        for (r = 0; r < 4; r++)
        {
            registry[3].core_seen[2] += 2;
            frames += 60;
            round_of(978, 10, 161, 837);
        }
        assert(nlines == 1);
        assert(logged("[CORES] busy over 10 s: 0 97.8% 1 1.0% 2 16.1% 3 83.7%; thread spread off; "
                      "other 0 1.4% 1 1.0% 2 1.7% 3 40.0%; fps=30.0"));
        for (r = 0; r < 5; r++)
        {
            frames += 90;
            round_of(978, 10, 161, 837);
        }
        assert(nlines == 2 && strstr(lines[1], "; other 0 1.4% 1 1.0% 2 11.7% 3 40.0%; ours unplaced 10.0%; fps=45.0"));
        assert(!moves());
    }
    else if (!strcmp(scenario, "spill"))
    {
        /* Mafia II's heavy scenes: three cores near full, FMOD's
         * unnamed mixer sharing core 0 with the main thread, dxvk-cs light on
         * core 3. The mixer goes to core 3 at priority 63 (Worker#1, heavier,
         * would not fit there), and once core 3 is full comes back to the
         * core with room, at its own priority. */
        thread_at(0, 4, "MafiaMainThread", 0, 600);
        thread_at(1, 144, "", 0, 300);
        thread_at(2, 108, "Render thread", 2, 900);
        thread_at(3, 80, "Worker#1", 1, 880);
        thread_at(4, 124, "dxvk-cs", 3, 50);  /* under NX_SPREAD_LIGHT: it stays on core 3 */
        registry[4].helper = 1;
        registry[4].app_core = 3; registry[4].app_mask = 8; registry[4].app_priority = 59;
        h_prio[4] = 63;
        wine_nx_thread_balance();
        for (r = 0; r < 4 && !moves(); r++) round_of(950, 900, 920, 300);
        assert(moves() == 1);
        assert(logged("[BALANCE] spill 144w 0->3 30.0%"));
        assert(h_mask[1] == 8 && h_prio[1] == 63 && registry[1].helper && registry[1].spilled && !registry[1].spread);
        assert(registry[1].spill_load == 300);
        assert(h_mask[3] == 2 && h_mask[0] == 1);
        /* Still full: it stays, nothing else goes. */
        for (r = 0; r < NX_SPREAD_HOLD + 4; r++) round_of(950, 900, 920, 500);
        assert(moves() == 1 && h_mask[1] == 8);
        /* Core 3 without idle, core 2 has room, but the mixer runs its 30%
         * there as on core 0: it stays. */
        load[2] = 400;
        for (r = 0; r < 6; r++) round_of(650, 900, 400, 1000);
        assert(moves() == 1 && h_mask[1] == 8);
        /* It gets 15% there: back, at priority 59. */
        load[1] = 150;
        for (r = 0; r < 6 && moves() == 1; r++) round_of(650, 900, 400, 1000);
        assert(moves() == 2);
        assert(logged("[BALANCE] spread 144w 3->2"));
        assert(logged("spilled, back"));
        assert(h_mask[1] != 8 && h_prio[1] == 59 && !registry[1].spilled && !registry[1].helper);
        for (r = 0; r < 10; r++) round_of(650, 900, 400, 600);
        assert(logged(", 1 spilled"));
    }
    else if (!strcmp(scenario, "audio") || !strcmp(scenario, "audio-off"))
    {
        /* Mafia II: FMOD's feeder writes to the device (~audio), cores
         * 0-2 95/70/82% busy -- not all full, the old rule spills nothing --
         * and core 3 has room: the sound thread goes there first. */
        int on = !strcmp(scenario, "audio");

        thread_at(0, 4, "MafiaMainThread", 0, 600);
        thread_at(1, 144, "", 0, 300);
        registry[1].audio = NX_AUDIO_WRITER;
        thread_at(2, 108, "Render thread", 2, 700);
        thread_at(3, 80, "Worker#1", 1, 600);
        wine_nx_thread_configure_audio_core3(on);
        assert(logged(on ? "[CORES] the game's sound thread to core 3 first: on, while cores 0-2 are 80% busy"
                         : "[CORES] the game's sound thread to core 3 first: off (audio-core3=0)"));
        wine_nx_thread_balance();
        for (r = 0; r < 6 && !logged("spill 144w"); r++) round_of(950, 700, 820, 300);
        if (!on)
        {
            assert(!logged("spill 144w") && h_mask[1] == 1);
            puts(scenario);
            return 0;
        }
        assert(logged("[BALANCE] spill 144w 0->3 30.0%: the game's sound thread, audio-core3=0 keeps it; cores 0-2 "
                      "95.0% 70.0% 82.0% busy"));
        assert(h_mask[1] == 8 && h_prio[1] == 63 && registry[1].spilled);
        /* Gaps as before: it stays. Three more in a round: back, none again
         * for a minute. */
        for (r = 0; r < 8; r++) round_of(850, 700, 820, 600);
        assert(h_mask[1] == 8);
        wine_nx_audio_underruns += 3;
        round_of(850, 700, 820, 600);
        assert(logged("the game's sound thread back, 3 playback gaps on core 3 against 0 in the 10 s before; none "
                      "goes there for a minute"));
        assert(h_mask[1] != 8 && h_prio[1] == 59 && !registry[1].spilled && !registry[1].helper);
        for (r = 0; r < 25; r++) round_of(950, 700, 820, 300);
        assert(spilled("spill 144w") == 1 && h_mask[1] != 8);
        /* After the minute again, and more gaps again: none this run. */
        for (r = 0; r < 10 && spilled("spill 144w") < 2; r++) round_of(950, 700, 820, 300);
        assert(spilled("spill 144w") == 2 && h_mask[1] == 8);
        wine_nx_audio_underruns += 2;
        round_of(850, 700, 820, 600);
        assert(logged("no sound thread goes to core 3 again this run") && h_mask[1] != 8);
        for (r = 0; r < 60; r++) round_of(950, 950, 950, 300);
        assert(spilled("spill 144w") == 2);
    }
    else return 2;
    puts(scenario);
    return 0;
}
'''


def definition(source, name):
    match = re.search(r'^(?:static )?(?:int|void|Result) ' + re.escape(name) + r'\([^;{]*\)\s*\{', source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[match.start():pos] + '\n'


def section(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


def runtime_part(name, source):
    text = fixture + section(source, 'enum nx_shader_affinity', '/* horizon.c:') + globals_
    text += ''.join(definition(source, f) for f in (
        '__wrap_svcSetThreadCoreMask', 'wine_nx_thread_configure_spread', 'offload_claimed_locked',
        'offload_thread_locked', 'restore_claimed_locked', 'restore_thread_locked', 'migrate_shader_locked',
        'wine_nx_thread_set_name'))
    text += section(source, '/* Thread spreading (core_spread.h): how idle', '/* Threads start pinned round-robin')
    text += definition(source, 'wine_nx_thread_balance') + scenarios
    exe = build('runtime-' + name, {'test.c': text}, ['-pthread', f'-I{root / "dlls/ntdll/unix"}'])
    failed = []
    for scenario in ('off-core-3', 'back-to-core-3', 'spread-off', 'four-cores-off', 'balancer-off', 'peak',
                     'main-core', 'other-fps', 'spill', 'audio', 'audio-off'):
        result = subprocess.run([str(exe), scenario], capture_output=True, text=True, timeout=60)
        if result.returncode:
            failed.append((scenario, result.stderr.strip().splitlines()[-1:] if result.stderr else ''))
    return failed


failed = runtime_part('original', profile)
assert not failed, f'the runtime part fails: {failed}'
print('runtime: wined3d_cs off core 3 and back after its hold, idle read on each core, '
      'the measuring thread back on its cores, nothing moved with spread or balancer off, '
      'a core busy a round ago and the main thread\'s core passed over, [CORES] other and fps')
profile_mutants = {
    # The game's sound thread first and its gap guard.
    'sound marks not passed': ('        t->audio = spread_audio_enabled && thread->audio;\n', ''),
    'gap guard never run': ('    if (spread_audio_enabled && spread_audio_guard_locked( threads, owner, count, line, size )) return;\n',
                            '    if (0 && spread_audio_guard_locked( threads, owner, count, line, size )) return;\n'),
    'sound not brought back': ('        if (!restore_thread_locked( thread, to, spread_state.shared ? spread_state.shared : 1u << to )) continue;',
                               '        if (1) continue;'),
    'audio-core3=0 ignored': ('    spread_audio_enabled = enabled;\n', ''),
    'gaps not read': ('&wine_nx_audio_underruns ? __atomic_load_n( &wine_nx_audio_underruns, __ATOMIC_RELAXED ) : 0', '0'),
    'kept sound not marked': ('    for (i = 0; i < count; i++) threads[i].stay = threads[i].audio && !nx_spread_audio_allowed( &spread_audio );\n', ''),
    'brought back still spilled': ('        thread->spilled = 0;\n        thread->spread_hold = NX_SPREAD_HOLD;\n        snprintf(',
                                   '        thread->spread_hold = NX_SPREAD_HOLD;\n        snprintf('),
    'guard told nothing spilled': ('if (threads[i].audio && threads[i].spilled && threads[i].helper) on = 1;', 'if (0) on = 1;'),
    'idle read wherever it runs': (
        '    if (R_FAILED( __real_svcSetThreadCoreMask( CUR_THREAD_HANDLE, (s32)core, 1u << core ) )) return 0;\n', ''),
    'measuring thread left on the last core': (
        '    __real_svcSetThreadCoreMask( CUR_THREAD_HANDLE, core, (u32)mask );\n', ''),
    'core 3 visited with four-cores off': (
        'count = four_cores_enabled ? NX_SPREAD_CORES : NX_SPREAD_CORE3', 'count = NX_SPREAD_CORES'),
    'spread off still moves': ('if (spread_enabled && interval) spread_round_locked(', 'if (interval) spread_round_locked('),
    'no hold after a move': ('    thread->spread_hold = NX_SPREAD_HOLD;\n    spread_moves[move.kind]++;\n', '    spread_moves[move.kind]++;\n'),
    'renamed worker back to core 3': ('if (!thread->spread && (moved = offload_thread_locked( thread )))',
                                      'if ((moved = offload_thread_locked( thread )))'),
    'priority 63 kept off core 3': (
        'if ((done = restore_thread_locked( thread, move.to,\n'
        '                                           spread_state.shared ? spread_state.shared : 1u << move.to )))',
        'if ((done = !svcSetThreadCoreMask( thread->handle, move.to, 1u << move.to )))'),
    'holds never run down': ('        if (registry[i].spread_hold) registry[i].spread_hold--;\n', ''),
    'peaks not kept': ('    nx_spread_remember( &spread_state, spread_cores );\n', ''),
    'the main thread not told': ('        t->main = thread->main;\n        t->hold = thread->spread_hold;\n',
                                 '        t->hold = thread->spread_hold;\n'),
    # [CORES] other and fps.
    'our threads not counted': ('    spread_ours( &ours );\n', '    if (0) spread_ours( &ours );\n'),
    'the first round counted': ('    if (!rounds) memset( &ours, 0, sizeof(ours) );\n', ''),
    'ours kept from line to line': ('    memset( &ours, 0, sizeof(ours) );\n    for (c = 0;', '    for (c = 0;'),
    'looks of a round counted again': ('            thread->core_measured[c] = looks;\n', ''),
    'a thread\'s ticks counted again': ('        thread->cores_ticks = ticks;\n', ''),
    'fps over the whole run': ('    frames_when = now;\n    frames_last = frames;\n    for (c = 0;', '    for (c = 0;'),
    # The spill.
    'a spill not done': ('    case NX_SPREAD_SPILL:\n        if ((done = offload_thread_locked( thread ) > 0))',
                         '    case NX_SPREAD_SPILL:\n        if ((done = 0))'),
    'a spilled thread not marked': ('            thread->spilled = 1;\n', ''),
    'the mark kept after coming back': ('            thread->spread = 1;\n            thread->spilled = 0;\n',
                                        '            thread->spread = 1;\n'),
    'the balancer not told of a spill': ('        t->spilled = thread->spilled;\n', ''),
    'the load at the spill not kept': ('            thread->spill_load = threads[move.thread].load;\n', ''),
    'the balancer not told the load at the spill': (
        '        t->before = thread->spilled ? thread->spill_load : 0;\n', ''),
}
for name, (old, new) in profile_mutants.items():
    assert profile.count(old) == 1, name
    assert runtime_part(re.sub(r'\W+', '-', name), profile.replace(old, new)), f'mutant survived: runtime, {name}'
    print(f'mutant fails as it should: runtime, {name}')
# The first Wine thread to register is the main thread: runtime.c registers it
# before Wine's loader runs (runtime_start_wow64, and the AMD64 path), so
# before the program can start another.
register = definition(profile, 'wine_nx_thread_register')
assert "if (kind == 'w' && !main_registered) registry[slot].main = main_registered = 1;" in register
runtime_main = runtime.index("        wine_nx_thread_register( 'w', HandleToULong( teb->ClientId.UniqueThread ), teb );\n"
                             "        call_pe_entry_point( initialize );")
print('runtime: the first Wine thread registered, before the loader runs, is the main thread')
print(f'Thread spread check passed; scratch in {work}')
