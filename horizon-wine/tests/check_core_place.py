#!/usr/bin/env python3
"""Shared cores, thread placement v2 (horizon-wine/source/core_place.h;
thread_profile.c place_round_locked, wine_nx_thread_configure_shared,
wine_nx_thread_shared_cores, the spread's rules while shared in core_spread.h;
dlls/ntdll/unix/horizon.c horizon_pin_current_thread; the setting
shared-cores in launcher_settings.h, launcher.c, runtime.c).

1. tests/core_place.c runs the guard and the own cores on numbers from the
   logs (CloverPit, TDU, DmC's black screen, Mafia II, Megabonk, BALDI) and
   the spread's rules while shared; each mutant of the two headers must fail.
2. The runtime's part, compiled from thread_profile.c against the mocked
   kernel of check_core_spread.py: pinned until frames flow, then the game's
   threads share cores 0-2 and the main thread keeps its core for itself, a
   thread the program pinned is not touched, the balancer stays out, a
   graphics worker leaves core 3 for the shared cores, server connection
   threads follow; frames falling a third send everyone back to one core and,
   pinned doing better, keep them there; off by the setting, with thread
   spread off, without frames. Each mutant of the source must fail it.
3. horizon_pin_current_thread on a model of KThread::SetCoreMask (a thread
   moves only when the core it runs on leaves its mask): a new thread while
   shared goes to the next shared core in turn, then shares; one step would
   leave every thread on core 0. Mutants must fail.
4. The setting: on by default, shared-cores=0 kept (tests/launcher_settings.c
   on mutants of the header), read by the runtime with shared-cores in
   settings.json and handed over after thread spread; the launcher's switch.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import os
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
place_h = (hw / 'source/core_place.h').read_text()
spread_h = (hw / 'source/core_spread.h').read_text()
test = (hw / 'tests/core_place.c').read_text()
profile = (hw / 'source/thread_profile.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
settings_h = (hw / 'source/launcher_settings.h').read_text()
runtime = (hw / 'source/runtime.c').read_text(encoding='utf-8')
launcher = (hw / 'source/launcher.c').read_text()
spread_check = (hw / 'tests/check_core_spread.py').read_text()
work = Path(tempfile.mkdtemp(prefix='core-place-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))


def build(name, sources, extra=()):
    tree = work / name
    tree.mkdir(parents=True, exist_ok=True)
    for file, text in sources.items():
        (tree / file).write_text(text)
    exe = tree / 'test'
    # A mutant may leave a variable or a parameter unused: a warning, not
    # the failure it must show.
    if not name.endswith('-original'):
        extra = [*extra, '-Wno-unused-but-set-variable', '-Wno-unused-variable', '-Wno-unused-parameter',
                 '-Wno-unused-function']
    built = subprocess.run([cc, *flags, *extra, f'-I{tree}', f'-I{hw / "source"}', str(tree / 'test.c'), '-o',
                            str(exe)], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return exe


def mutate(text, old, new, name):
    assert text.count(old) == 1, name
    return text.replace(old, new)


# 1. The rules.
def rules(name, place, spread):
    exe = build('rules-' + name, {'core_place.h': place, 'core_spread.h': spread, 'test.c': test})
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)


result = rules('original', place_h, spread_h)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr

place_mutants = {
    # The guard.
    'shared without frames': ('    if (nx_place_fps( frames, ticks ) < NX_PLACE_FLOW)\n', '    if (0)\n'),
    'a frameless round kept in the window': ('        state->rounds = 0;\n        state->frames = state->ticks = 0;\n'
                                             '        return NX_PLACE_NONE;\n', '        return NX_PLACE_NONE;\n'),
    'the round of a change measured': ('    if (state->settle)\n', '    if (0)\n'),
    'a short window': ('if (++state->rounds < NX_PLACE_SPAN)', 'if (++state->rounds < 2)'),
    'pinned for good without a check': ('            state->dropped = fps;\n            return nx_place_check( state, 0 );',
                                        '            state->dropped = fps;\n            state->mode = NX_PLACE_PINNED;\n'
                                        '            return NX_PLACE_BACK;'),
    'the first drop never checked': ('if (nx_place_under( fps, state->pinned, NX_PLACE_DROP ) && state->checks',
                                     'if (0 && state->checks'),
    'never pinned again for good': ('        if (nx_place_under( state->dropped, fps, NX_PLACE_WORSE ))\n',
                                    '        if (0)\n'),
    'pinned for good by the scene': ('        if (nx_place_under( state->dropped, fps, NX_PLACE_WORSE ))\n',
                                     '        if (1)\n'),
    'a drop while shared not checked': ('((nx_place_under( fps, before, NX_PLACE_DROP ) && state->checks < NX_PLACE_CHECKS) ||',
                                        '((0 && state->checks < NX_PLACE_CHECKS) ||'),
    'a drop against the last window only': (
        'before = state->shared > state->earlier ? state->shared : state->earlier;', 'before = state->shared;'),
    'checks without a gap': ('        if (state->since >= NX_PLACE_GAP &&\n', '        if (1 &&\n'),
    'checks without end': ('((nx_place_under( fps, before, NX_PLACE_DROP ) && state->checks < NX_PLACE_CHECKS) ||',
                           '((nx_place_under( fps, before, NX_PLACE_DROP )) ||'),
    # No frames while comparing drops the comparison.
    'a comparison across a load': ('        return nx_place_cancel( state );\n', ''),
    'a dropped comparison counted': ('    else if (state->mode != NX_PLACE_TRIAL && state->checks) state->checks--;\n', ''),
    'a dropped check every 5 min counted': ('state->drop == 2 && state->audits) state->audits--;', 'state->drop == 2 && 0) ;'),
    # Frames missing now and then swung the placement.
    'dropped on one round without frames': ('#define NX_PLACE_IDLE        2', '#define NX_PLACE_IDLE        1'),
    'dropped without end': ('state->idle >= NX_PLACE_IDLE && state->cancels < NX_PLACE_CANCELS &&',
                            'state->idle >= NX_PLACE_IDLE &&'),
    'shared again at once after a drop': ('        if (state->cancels && state->since < NX_PLACE_GAP) return NX_PLACE_NONE;\n', ''),
    # ... checks every 5 min ate the six, and noise pinned for good.
    'checks every 5 min among the six': ('    if (drop == 2) state->audits++;\n    else state->checks++;',
                                         '    if (drop == 2) state->audits++;\n    state->checks++;'),
    'checks every 5 min, never further apart': ('return NX_PLACE_AUDIT << (n < NX_PLACE_AUDITS ? n : NX_PLACE_AUDITS - 1);',
                                                'return NX_PLACE_AUDIT + 0 * n;'),
    'pinned for good on one comparison': ('#define NX_PLACE_WINS        2', '#define NX_PLACE_WINS        1'),
    'a lost comparison not starting the count again': ('        state->earlier = state->wins = 0;\n        return NX_PLACE_SETTLED;',
                                                       '        state->earlier = 0;\n        return NX_PLACE_SETTLED;'),
    'the second comparison against the first shared window': ('            if (state->wins) state->dropped = state->shared;\n', ''),
    'the first comparison dropped to shared': ('    state->mode = first ? NX_PLACE_WAIT : NX_PLACE_SHARED;',
                                               '    state->mode = NX_PLACE_SHARED + 0 * first;'),
    'a later comparison dropped to pinned': ('    state->mode = first ? NX_PLACE_WAIT : NX_PLACE_SHARED;',
                                             '    state->mode = NX_PLACE_WAIT + 0 * first;'),
    # ... and every 5 minutes it checks all the same, within the six.
    'never checked without a drop': ('             state->windows >= nx_place_audit( state->audits )))', '             0))'),
    'checked every window': ('             state->windows >= nx_place_audit( state->audits )))',
                             '             state->windows >= 1 + 0 * nx_place_audit( state->audits )))'),
    'the 5 minutes not started again': ('    state->since = 0;\n    state->windows = 0;\n', '    state->since = 0;\n'),
    'pinned for good only 15% better': ('#define NX_PLACE_WORSE       900', '#define NX_PLACE_WORSE       850'),
    'pinned for good by one side of a drop': (
        '        if (nx_place_under( state->dropped, state->pinned, NX_PLACE_WORSE ) &&\n'
        '            nx_place_under( fps, state->pinned, NX_PLACE_WORSE ))',
        '        if (nx_place_under( fps, state->pinned, NX_PLACE_WORSE ))'),
    'a drop never confirmed': ('            state->mode = NX_PLACE_CONFIRM;\n            return NX_PLACE_AGAIN;',
                               '            state->mode = NX_PLACE_PINNED;\n            return NX_PLACE_BACK;'),
    # The own cores.
    'the load not smoothed': ('t->smooth = (t->smooth + t->load + 1) / 2;', 't->smooth = t->load;'),
    'an own core on one busy round': ('t->high < NX_PLACE_OWN_ROUNDS) continue;', 't->high < 1) continue;'),
    'an own core without frames': ('if (!flowing || !known ||', 'if ((0 && !flowing) || !known ||'),
    'an own core for a pinned thread': ('if (!t->candidate || t->own >= 0 ||', 'if (t->own >= 0 ||'),
    # Two own cores at most and one left shared say the same on three cores:
    # either alone keeps the third, so the mutant drops both.
    'a third own core, none shared': ('n < 2 || (unsigned int)__builtin_popcount( owned ) >= NX_PLACE_OWN_MAX',
                                      'n < 1'),
    'the rest not fitted': ('> NX_PLACE_FIT * (n - 1))', '> 100000)'),
    'given back on one easy round': ('t->low >= NX_PLACE_FREE_ROUNDS) change->why', 't->low >= 1) change->why'),
    'holds ignored': ('if (!t->candidate || t->own >= 0 || t->hold ||', 'if (!t->candidate || t->own >= 0 ||'),
    'an own core kept by a thread pinned since': ('if (!t->candidate) change->why = NX_PLACE_UNPLACED;\n        else ',
                                                  ''),
    'never given back when crowded': ('state->full >= NX_PLACE_FREE_ROUNDS && (unsigned long long)',
                                      'state->full >= 100000 && (unsigned long long)'),
    'the heavier given back when crowded': ('(pick < 0 || t->smooth < threads[pick].smooth)) pick',
                                            '(pick < 0 || t->smooth > threads[pick].smooth)) pick'),
    'the core a pinned thread keeps given': ('avoid = ~shared | nx_place_taken( threads, count );',
                                             'avoid = ~shared;'),
    'not where it was seen': ('    else if (threads[pick].seen >= 0', '    else if (0 && threads[pick].seen >= 0'),
    'a compiling thread\'s own core taken': ('if (t->own < 0 || t->paused) continue;', 'if (t->own < 0) continue;'),
    'the main thread not first among equals': ('(t->smooth == threads[pick].smooth && t->main)', '0'),
    # An idle own core opened.
    'opened at 70%': ('t->paused || t->smooth >= NX_PLACE_OPEN_LOAD) continue;', 't->paused || t->smooth > NX_PLACE_OPEN_LOAD) continue;'),
    'opened with the shared cores under 90%': ('o->busy = o->others >= NX_PLACE_OPEN_BUSY ? o->busy + 1 : 0;',
                                               'o->busy = o->others + 2 >= NX_PLACE_OPEN_BUSY ? o->busy + 1 : 0;'),
    'opened on one busy round': ('if (o->busy < NX_PLACE_OPEN_ROUNDS || !o->closed', 'if (o->busy < 1 || !o->closed'),
    'opened before the frames closed are known': ('if (o->busy < NX_PLACE_OPEN_ROUNDS || !o->closed || ',
                                                  'if (o->busy < NX_PLACE_OPEN_ROUNDS || '),
    'opened again within a minute of the guard': (' || o->since < NX_PLACE_GAP)\n        return NX_PLACE_OPEN_NONE;',
                                                  ')\n        return NX_PLACE_OPEN_NONE;'),
    'opened with a core unread': ('    if (!known || !n) return NX_PLACE_OPEN_NONE;', '    if (!n) return NX_PLACE_OPEN_NONE;'),
    'the busier owner opened': ('if (pick < 0 || t->smooth < threads[pick].smooth) pick = (int)i;\n    }\n    if (pick < 0) return NX_PLACE_OPEN_NONE;',
                                'if (pick < 0 || t->smooth > threads[pick].smooth) pick = (int)i;\n    }\n    if (pick < 0) return NX_PLACE_OPEN_NONE;'),
    'a compiling owner opened': ('if (t->own < 0 || t->own >= NX_PLACE_CORES || t->paused ||', 'if (t->own < 0 || t->own >= NX_PLACE_CORES ||'),
    'the owner\'s share counted as the others\'': ('else if (cores[c].busy > threads[owner].smooth) busy += cores[c].busy - threads[owner].smooth;',
                                                  'else busy += cores[c].busy;'),
    'the open core counted as a shared one': ('        if (!open) n++;\n', '        n++;\n'),
    'closed on one calm round': ('if (o->calm < NX_PLACE_FREE_ROUNDS) return NX_PLACE_OPEN_NONE;', 'if (o->calm < 1) return NX_PLACE_OPEN_NONE;'),
    'never closed when calm': ('o->calm = o->others < NX_PLACE_OPEN_CALM ? o->calm + 1 : 0;', 'o->calm = 0;'),
    'kept with its owner filling it': ('        if (threads[owner].smooth >= NX_PLACE_OPEN_FULL)', '        if (0)'),
    'kept with the owner\'s core gone': ('threads[owner].own != o->core || threads[owner].paused))',
                                         'threads[owner].paused))'),
    'kept pinned': ('(owner < 0 || !sharing || threads[owner].own', '(owner < 0 || threads[owner].own'),
    'kept with its owner gone': ('if (o->core >= 0 && (owner < 0 || !sharing ||', 'if (o->core >= 0 && owner >= 0 && (!sharing ||'),
    'the guard never closes': ('            else if (nx_place_under( o->open = fps, o->closed, NX_PLACE_OPEN_WORSE ))',
                               '            else if (0 && (o->open = fps))'),
    'the guard at 80%': ('nx_place_under( o->open = fps, o->closed, NX_PLACE_OPEN_WORSE )', 'nx_place_under( o->open = fps, o->closed, 800 )'),
    'the guard never gives up': ('if (++o->fails >= NX_PLACE_OPEN_FAILS) o->mode = NX_PLACE_OPEN_OFF;', '++o->fails;'),
    'the guard waits no minute': ('                o->since = 0;\n', ''),
    'no settling after a change': ('    o->settle = NX_PLACE_SETTLE;\n    if (o->mode != NX_PLACE_OPEN_OFF)', '    if (o->mode != NX_PLACE_OPEN_OFF)'),
    'frameless rounds measured': ('if (++o->idle >= NX_PLACE_IDLE || o->mode == NX_PLACE_OPEN_SHUT) nx_place_open_window( o );',
                                  '{ o->frames += frames; o->ticks += ticks; o->rounds++; }'),
    'frames closed kept past a close': ('    o->busy = o->calm = 0;\n    o->closed = 0;\n', '    o->busy = o->calm = 0;\n'),
    'two open': ('if (threads[i].open && owner < 0 && o->core >= 0) owner = (int)i;', 'if (threads[i].open && o->core >= 0) owner = (int)i;'),
    'an unknown open kept': ('if (threads[i].open && owner < 0 && o->core >= 0) owner = (int)i;', 'if (threads[i].open && owner < 0) owner = (int)i;'),
    'the open core not shared': ('if (threads[i].open && threads[i].own >= 0 && threads[i].own < NX_PLACE_CORES) return 1u << threads[i].own;',
                                 'if (0) return 1;'),
    'refused: still open': ('    o->was = o->core;\n    o->core = -1;\n    o->busy = o->calm = 0;\n    o->settle = 0;\n',
                            '    o->was = o->core;\n    o->busy = o->calm = 0;\n    o->settle = 0;\n'),
    'refused: tried again at once': ('    o->settle = 0;\n    o->since = 0;\n', '    o->settle = 0;\n'),
    'refused: as a close': ('    o->settle = 0;\n    o->since = 0;\n', '    o->settle = 0;\n    o->since = 0;\n    o->closed = 0;\n'),
    'refused: still on trial': ('    o->since = 0;\n    if (o->mode != NX_PLACE_OPEN_OFF) o->mode = NX_PLACE_OPEN_SHUT;\n    return NX_PLACE_OPEN_REFUSED;',
                                '    o->since = 0;\n    return NX_PLACE_OPEN_REFUSED;'),
}
spread_mutants = {
    'shared: moved over anyway': ('            if (shared) continue;  /* the kernel takes it there */\n', ''),
    'shared: moved apart anyway': ('    if (shared) return NX_SPREAD_NONE;\n    for (i = 0; i < count; i++)',
                                   '    for (i = 0; i < count; i++)'),
    'shared: own cores taken': ('unsigned int led = shared ? 7u & ~shared : nx_spread_led( threads, count );',
                                'unsigned int led = nx_spread_led( threads, count );'),
    'shared: never told': ('nx_spread_want_shared( cores, four, state->shared, threads, count, move );',
                           'nx_spread_want_shared( cores, four, 0, threads, count, move );'),
}
runs = {}
for name, (old, new) in place_mutants.items():
    runs[name] = pool.submit(rules, re.sub(r'\W+', '-', name), mutate(place_h, old, new, name), spread_h)
for name, (old, new) in spread_mutants.items():
    runs[name] = pool.submit(rules, re.sub(r'\W+', '-', name), place_h, mutate(spread_h, old, new, name))
for name, run in runs.items():
    assert run.result().returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


# 2. The runtime's part, on check_core_spread.py's mocked kernel.
def quoted(name):
    match = re.search(r"^" + name + r" = r'''(.*?)^'''", spread_check, re.S | re.M)
    assert match, name
    return match.group(1)


fixture, globals_ = quoted('fixture'), quoted('globals_')
# open-no58: a process whose main.npdm does not allow priority 58.
fixture = mutate(fixture, 'static Result svcGetInfo(', 'static int no_58;\nstatic Result svcGetInfo(', 'no_58')
fixture = mutate(fixture, 'if (type == InfoType_PriorityMask) { *out = UINT64_MAX; return 0; }',
                 'if (type == InfoType_PriorityMask) { *out = no_58 ? UINT64_MAX & ~(1ull << 58) : UINT64_MAX; return 0; }',
                 'no_58')
scenarios = r'''
static unsigned int frames, follows;
static unsigned int followed[NX_PROF_MAX_THREADS];
unsigned int wine_nx_frames_now(void) { return frames; }
void horizon_follow_thread_cores(void *teb, unsigned int mask)
{
    followed[(uintptr_t)teb - 1] = mask;
    follows++;
}

static void thread_at(int i, unsigned int tid, const char *name, s32 core, unsigned int permille)
{
    registry[i] = (struct nx_prof_thread){ .handle = 100 + i, .tid = tid, .kind = 'w', .teb = i + 1 };
    snprintf(registry[i].name, sizeof(registry[i].name), "%s", name);
    h_core[i] = core; h_mask[i] = 1u << core; h_prio[i] = 59;
    registry[i].main = tid == 4;
    load[i] = permille;
}

/* TDU-like: the main thread 95% on core 0, two workers, wined3d_cs light on
 * core 3, and a thread the program pinned to core 1. */
static void world(void)
{
    thread_at(0, 4, "", 0, 950);
    thread_at(1, 40, "", 1, 300);
    thread_at(2, 44, "", 2, 200);
    thread_at(3, 20, "wined3d_cs", 3, 150);
    registry[3].helper = 1;
    registry[3].app_core = 1; registry[3].app_mask = 2; registry[3].app_priority = 59;
    h_prio[3] = 63;
    thread_at(4, 60, "", 1, 300);
    registry[4].fixed = 1;
    /* A shader worker, which the balancer leaves alone: all of 0-2 when
     * pinned, as migrate_shader_locked has it. */
    thread_at(5, 64, "", 2, 10);
    registry[5].migratable = NX_SHADER_AFFINITY_WORKER;
    h_mask[5] = 7;
    /* Compiling a pipeline on all of 0-2 (wine_nx_thread_pipeline_begin):
     * left alone. */
    thread_at(6, 68, "", 1, 20);
    registry[6].migratable = NX_SHADER_AFFINITY_PIPELINE;
    h_mask[6] = 7;
    /* dxvk-cs busier than the main thread on core 2: a graphics worker,
     * never a core of its own. */
    thread_at(7, 72, "dxvk-cs", 2, 990);
}

/* Two seconds at fps frames a second, then the balancer's call. */
static void round_of(unsigned int fps, unsigned int b0, unsigned int b1, unsigned int b2, unsigned int b3)
{
    const unsigned int busy[4] = { b0, b1, b2, b3 };
    u64 span = 2000ull * 19200;
    unsigned int c, i;

    now_tick += span;
    frames += fps * 2;
    for (c = 0; c < 4; c++) idle_ticks[c] += span * (1000 - busy[c]) / 1000;
    for (i = 0; i < NX_PROF_MAX_THREADS; i++) if (registry[i].handle) h_ticks[i] += span * load[i] / 1000;
    wine_nx_thread_balance();
    assert(self_core == 1 && self_mask == 7);
}

static int logged(const char *text)
{
    unsigned int i;
    for (i = 0; i < nlines; i++) if (strstr(lines[i], text)) return 1;
    return 0;
}

static unsigned int counted(const char *text)
{
    unsigned int i, n = 0;
    for (i = 0; i < nlines; i++) n += !!strstr(lines[i], text);
    return n;
}

static int one_core(u64 mask) { return mask && !(mask & (mask - 1)) && mask < 8; }

/* Pinned until the guard has 10 s of frames: the round it shares. */
static unsigned int until_shared(unsigned int fps)
{
    unsigned int r;

    for (r = 1; r <= 20 && !wine_nx_thread_shared_cores(); r++)
    {
        assert(one_core(h_mask[1]) && one_core(h_mask[2]));
        round_of(fps, 950, 600, 300, 400);
    }
    return r - 1;
}

int main(int argc, char **argv)
{
    const char *scenario = argc > 1 ? argv[1] : "";
    unsigned int r, busiest;

    world();
    if (!strcmp(scenario, "shared"))
    {
        wine_nx_thread_configure_shared(1);
        assert(logged("[CORES] shared cores on: once frames flow"));
        wine_nx_thread_balance();
        assert(until_shared(30) == NX_PLACE_SPAN);
        assert(logged("[PLACE] shared cores on: 30.0 fps pinned over 10 s"));
        /* The main thread, 75%+ for three rounds, keeps core 0 for itself
         * in the same round; the rest share 1 and 2. */
        assert(logged("[PLACE] own core 0 for 4w"));
        assert(wine_nx_thread_shared_cores() == 6);
        assert(h_mask[0] == 1 && h_mask[1] == 6 && h_mask[2] == 6 && h_mask[5] == 6);
        assert(h_mask[6] == 7 && h_mask[7] == 6);
        assert(followed[1] == 6 && followed[2] == 6);
        /* Not the program's pinned thread, nor the worker on core 3. */
        assert(h_mask[4] == 2 && h_mask[3] == 8 && h_prio[3] == 63);
        /* The worker becomes waited on: off core 3, onto the shared cores. */
        load[3] = 437;
        busiest = counted("[BALANCE] busiest");
        for (r = 0; r < 4 && !logged("[BALANCE] spread 20w:wined3d_cs 3->"); r++)
            round_of(30, 950, 600, 300, 837);
        assert(logged("[BALANCE] spread 20w:wined3d_cs 3->2") && h_mask[3] == 6 && h_prio[3] == 59);
        for (r = 0; r < 20; r++) round_of(30, 950, 900, 900, 300);
        assert(logged("[PLACE] guard: shared 30.0 fps against 30.0 pinned: kept"));
        assert(logged("; placement shared 1+2, own 0"));
        /* The balancer, which pins every busy thread free on several cores,
         * stays out while they share. */
        assert(counted("[BALANCE] busiest") == busiest);
        assert(h_mask[0] == 1 && h_mask[1] == 6 && h_mask[2] == 6 && h_mask[4] == 2);
        /* The main thread compiles a pipeline on all cores for a while: its
         * own core is kept for it, not taken back and given again. */
        registry[0].migratable = NX_SHADER_AFFINITY_PIPELINE;
        h_mask[0] = 7;
        for (r = 0; r < 10; r++) round_of(30, 950, 900, 900, 300);
        assert(registry[0].place_own == 1 && h_mask[0] == 7 && !logged("[PLACE] own core 0 back"));
    }
    else if (!strcmp(scenario, "back"))
    {
        wine_nx_thread_configure_shared(1);
        wine_nx_thread_balance();
        until_shared(30);
        /* A third fewer frames shared: one core each again to compare. */
        for (r = 0; r < 10 && wine_nx_thread_shared_cores(); r++) round_of(20, 950, 600, 300, 400);
        assert(logged("[PLACE] guard: shared 20.0 fps against 30.0 pinned: pinned for 10 s to compare"));
        assert(!wine_nx_thread_shared_cores());
        assert(one_core(h_mask[0]) && one_core(h_mask[1]) && one_core(h_mask[2]) && h_mask[4] == 2);
        assert(h_mask[5] == 7);
        assert(one_core(followed[1]) && one_core(followed[2]));
        /* Pinned does as well as before, twice running (shared once more in
         * between): pinned for the rest of the run. */
        for (r = 0; r < 60; r++) round_of(wine_nx_thread_shared_cores() ? 20 : 30, 950, 600, 300, 400);
        assert(logged("[PLACE] guard: pinned again 30.0 fps, 30.0 before, against 20.0 shared: shared once more"));
        assert(logged("[PLACE] guard: pinned again 30.0 fps, 30.0 before, against 20.0 shared: pinned for the rest"));
        assert(!wine_nx_thread_shared_cores() && one_core(h_mask[1]) && one_core(h_mask[2]));
        assert(logged("; placement pinned (the guard)"));
    }
    else if (!strcmp(scenario, "tie"))
    {
        /* Two threads as busy, the main thread second: it gets the core. */
        thread_at(0, 40, "", 1, 950);
        thread_at(1, 4, "", 0, 950);
        wine_nx_thread_configure_shared(1);
        wine_nx_thread_balance();
        until_shared(30);
        assert(logged("[PLACE] own core 0 for 4w"));
    }
    else if (!strcmp(scenario, "pinned-again"))
    {
        /* A thread that started on the shared cores just as the guard pinned
         * them again, light, the balancer leaving it: pinned next round. */
        wine_nx_thread_configure_shared(1);
        wine_nx_thread_balance();
        until_shared(30);
        for (r = 0; r < 10 && wine_nx_thread_shared_cores(); r++) round_of(20, 950, 600, 300, 400);
        assert(!wine_nx_thread_shared_cores());
        thread_at(8, 76, "", 1, 10);
        h_mask[8] = 6;
        round_of(30, 950, 600, 300, 400);
        assert(one_core(h_mask[8]));
    }
    else if (!strcmp(scenario, "open") || !strcmp(scenario, "open-off") || !strcmp(scenario, "open-no58"))
    {
        /* Mafia II: the main thread owns core 0 and eases to 60%, the
         * rest fill cores 1 and 2: core 0 opened to them, 4w at 58. */
        if (!strcmp(scenario, "open-no58")) no_58 = 1;
        snprintf(registry[0].name, sizeof(registry[0].name), "%s", "GameMain");
        wine_nx_thread_configure_shared(1);
        wine_nx_thread_configure_open(!!strcmp(scenario, "open-off"));
        wine_nx_thread_balance();
        until_shared(30);
        assert(logged("[PLACE] own core 0 for 4w") && h_mask[0] == 1);
        load[0] = 600;
        for (r = 0; r < 40 && !logged("opened to the other threads: it ran"); r++) round_of(30, 650, 920, 920, 300);
        if (strcmp(scenario, "open"))
        {
            assert(!logged("opened to the other threads: it ran") && h_prio[0] == 59 && h_mask[1] == 6);
            assert(logged(!strcmp(scenario, "open-off") ? "[CORES] own core opening off (own-core-open=0)"
                                                         : "[CORES] own core opening off (this process may not use "
                                                           "priority 58)"));
            puts(scenario);
            return 0;
        }
        assert(logged("[CORES] own core opening on: an own core under 70%"));
        assert(logged("[PLACE] own core 0 of 4w:GameMain opened to the other threads: it ran 6"));
        assert(h_prio[0] == 58 && h_mask[0] == 1 && registry[0].place_open && registry[0].place_raised);
        assert(h_mask[1] == 7 && h_mask[2] == 7 && h_mask[5] == 7 && h_mask[7] == 7 && followed[1] == 7);
        assert(wine_nx_thread_shared_cores() == 7);
        /* Not the program's pinned thread, nor core 3's. */
        assert(h_mask[4] == 2 && h_prio[4] == 59 && h_mask[3] == 8);
        /* 26 frames a second open against 30 closed: closed again. The
         * program gave 4w 57 meanwhile: kept. */
        round_of(26, 900, 920, 920, 300);
        h_prio[0] = 57;
        for (r = 0; r < 10 && !logged("closed again"); r++) round_of(26, 900, 920, 920, 300);
        assert(logged("[PLACE] guard: own core 0 open 26.0 fps, under 90% of closed: closed again (1 of 2"));
        assert(h_prio[0] == 57 && h_mask[1] == 6 && h_mask[2] == 6 && !registry[0].place_open);
        assert(!registry[0].place_raised && wine_nx_thread_shared_cores() == 6);
        /* Its priority set by the program meanwhile: picked, not raised, so
         * not opened -- no line says it opened, none says it closed -- and a
         * minute before the next try. */
        h_prio[0] = 60;
        for (r = 0; r < 60 && !logged("of 4w:GameMain not opened"); r++) round_of(30, 650, 920, 920, 300);
        assert(logged("[PLACE] own core 0 of 4w:GameMain not opened: it is not at 59 to raise to 58"));
        assert(counted("opened to the other threads: it ran") == 1 && !logged("closed: taken back"));
        assert(h_prio[0] == 60 && h_mask[1] == 6 && !registry[0].place_open && !registry[0].place_raised);
        for (r = 0; r < 20; r++) round_of(30, 650, 920, 920, 300);
        assert(counted("opened to the other threads: it ran") == 1 && counted("not opened") == 1);
        /* At 59 again: opened. Filled by its owner while it waits for a lock
         * at 58: closed, its 59 given back the round after the wait. */
        h_prio[0] = 59;
        for (r = 0; r < 60 && counted("opened to the other threads: it ran") < 2; r++) round_of(30, 650, 920, 920, 300);
        assert(h_prio[0] == 58 && h_mask[1] == 7);
        registry[0].boost = NX_LOCK_BOOST_WAITING;
        load[0] = 950;
        for (r = 0; r < 5 && !logged("of 4w:GameMain closed: it runs"); r++) round_of(30, 950, 920, 920, 300);
        assert(logged("of 4w:GameMain closed: it runs") && h_prio[0] == 58 && registry[0].place_raised);
        assert(h_mask[1] == 6);
        registry[0].boost = 0;
        round_of(30, 950, 920, 920, 300);
        assert(h_prio[0] == 59 && !registry[0].place_raised);
    }
    else if (!strcmp(scenario, "balance-off"))
    {
        wine_nx_balance_enabled = 0;
        wine_nx_thread_configure_shared(1);
        assert(logged("[CORES] shared cores off (core balancing is off)"));
    }
    else if (!strcmp(scenario, "off"))
    {
        wine_nx_thread_configure_shared(0);
        assert(logged("[CORES] shared cores off (shared-cores=0)"));
        wine_nx_thread_configure_open(1);
        assert(logged("[CORES] own core opening off (shared cores are off)"));
        wine_nx_thread_balance();
        for (r = 0; r < 20; r++) round_of(30, 950, 600, 300, 400);
        assert(!wine_nx_thread_shared_cores() && !logged("[PLACE]") && one_core(h_mask[1]));
        assert(!logged("; placement"));
    }
    else if (!strcmp(scenario, "spread-off"))
    {
        wine_nx_thread_configure_spread(0);
        wine_nx_thread_configure_shared(1);
        assert(logged("[CORES] shared cores off (thread spread is off)"));
        wine_nx_thread_balance();
        for (r = 0; r < 20; r++) round_of(30, 950, 600, 300, 400);
        assert(!wine_nx_thread_shared_cores() && !logged("[PLACE]"));
    }
    else if (!strcmp(scenario, "no-frames"))
    {
        wine_nx_thread_configure_shared(1);
        wine_nx_thread_balance();
        for (r = 0; r < 20; r++) round_of(0, 999, 150, 40, 300);
        assert(!wine_nx_thread_shared_cores() && !logged("[PLACE]") && one_core(h_mask[1]));
        assert(logged("; placement pinned, measuring"));
    }
    else return 2;
    puts(scenario);
    return 0;
}
'''


def definition(source, name):
    match = re.search(r'^(?:static )?(?:int|void|Result|unsigned int|ULONG_PTR) ' + re.escape(name) + r'\([^;{]*\)\s*\{',
                      source, re.M)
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
    for scenario in ('shared', 'back', 'tie', 'pinned-again', 'balance-off', 'off', 'spread-off', 'no-frames', 'open',
                     'open-off', 'open-no58'):
        result = subprocess.run([str(exe), scenario], capture_output=True, text=True, timeout=60)
        if result.returncode:
            failed.append((scenario, result.stderr.strip().splitlines()[-1:] if result.stderr else ''))
    return failed


failed = runtime_part('original', profile)
assert not failed, f'the runtime part fails: {failed}'
print('runtime: pinned until 10 s of frames, then shared with the main thread on its own core, the program\'s '
      'pinned thread and core 3 left alone, the balancer out, a graphics worker off core 3 onto the shared cores, '
      'connection threads following; pinned again on a drop and for good when pinned does better; off by the '
      'setting, with thread spread off, without frames')
profile_mutants = {
    'the balancer pins shared threads': ('interval && cores > 1 && !sharing && i <', 'interval && cores > 1 && (!sharing || 1) && i <'),
    'the cores never set': ('        if (want && want != masks[i]) place_set_locked( thread, want, ideals[i] );\n', ''),
    'connection threads not told': ('    if (thread->teb && &horizon_follow_thread_cores)\n'
                                    '        horizon_follow_thread_cores( (void *)(uintptr_t)thread->teb, want );\n',
                                    ''),
    'the shared cores not published': ('__atomic_store_n( &place_shared_mask, shared | opened, __ATOMIC_RELAXED );',
                                       '__atomic_store_n( &place_shared_mask, 0, __ATOMIC_RELAXED );'),
    'a pinned thread moved': ('t->movable = masks[count] && !thread->fixed && !thread->helper &&',
                              't->movable = masks[count] && !thread->helper &&'),
    'a compiling thread moved': ('!thread->helper &&\n                     thread->migratable != NX_SHADER_AFFINITY_PIPELINE;',
                                 '!thread->helper;'),
    'a graphics worker given a core': ('t->candidate = t->movable && !thread->migratable && !nx_thread_graphics_worker( thread->name );',
                                       't->candidate = t->movable && !thread->migratable;'),
    'the main thread not first': ('        t->main = thread->main;\n        owner[count++] = i;', '        owner[count++] = i;'),
    'on with balancing off': (': !wine_nx_balance_enabled ? "core balancing is off"', ': 0 ? "core balancing is off"'),
    'pinned again only leaving shared': ('else if (t->movable && !now && (masks[i] & (masks[i] - 1)))',
                                        'else if (0 && t->movable && !now && (masks[i] & (masks[i] - 1)))'),
    'a compiling thread loses its core': ('        t->paused = thread->migratable == NX_SHADER_AFFINITY_PIPELINE;\n', ''),
    'a worker on core 3 moved': ('t->movable = masks[count] && !thread->fixed && !thread->helper &&',
                                 't->movable = masks[count] && !thread->fixed &&'),
    'on with thread spread off': (': !spread_enabled ? "thread spread is off" : NULL;', ': NULL;'),
    'on with the setting off': ('const char *off = !enabled ? "shared-cores=0"', 'const char *off = 0 ? "shared-cores=0"'),
    'frames of the whole run': ('place_frames = &wine_nx_frames_now ? frames - round_frames : 0;',
                                'place_frames = &wine_nx_frames_now ? frames : 0;'),
    'the spread not told': ('    spread_state.shared = place_shared_mask;\n', ''),
    'a worker off core 3 onto one core while shared': (
        'spread_state.shared ? spread_state.shared : 1u << move.to )))', '1u << move.to )))'),
    'the guard never run': ('    if (interval) place_round_locked( loads, place_line, own_line, open_line, sizeof(place_line) );\n',
                            ''),
    'the [PLACE] lines not written': ('        if (place_line[0]) wine_nx_runtime_trace( place_line );\n'
                                      '        if (own_line[0]) wine_nx_runtime_trace( own_line );\n'
                                      '        if (open_line[0]) wine_nx_runtime_trace( open_line );\n'
                                      '        if (spread_line[0])', '        if (spread_line[0])'),
    # An idle own core opened.
    'open: never round': ('    open_event = nx_place_open_round( &place_open_state, now,',
                          '    open_event = NX_PLACE_OPEN_NONE * nx_place_open_round( &place_open_state, 0 * now,'),
    'open: the others not given it': ('want = t->own >= 0 ? 1u << t->own : shared | opened;',
                                      'want = t->own >= 0 ? 1u << t->own : shared;'),
    'open: new threads not given it': ('__atomic_store_n( &place_shared_mask, shared | opened, __ATOMIC_RELAXED );',
                                       '__atomic_store_n( &place_shared_mask, shared, __ATOMIC_RELAXED );'),
    'open: the owner not raised': ('svcSetThreadPriority( thread->handle, NX_PLACE_OPEN_PRIORITY )', 'svcSetThreadPriority( thread->handle, 59 )'),
    'open: the owner not lowered': ('                svcSetThreadPriority( thread->handle, NX_LOCK_BOOST_FROM );\n', ''),
    'open: raised past the lock boost': ('    if (!nx_lock_boost_claim( &thread->boost, NX_LOCK_BOOST_SETTING )) return 0;\n    if (R_SUCCEEDED( svcGetThreadPriority( &priority, thread->handle ) ))\n    {\n        if (!raise)',
                                         '    if (R_SUCCEEDED( svcGetThreadPriority( &priority, thread->handle ) ))\n    {\n        if (!raise)'),
    'open: raised from another priority': ('else if (priority == NX_LOCK_BOOST_FROM && !thread->helper &&', 'else if (!thread->helper &&'),
    'open: lowered from another priority': ('if (priority == NX_PLACE_OPEN_PRIORITY && !thread->helper)\n', 'if (!thread->helper)\n'),
    # Not raised as it is picked (the only way one is open unraised since
    # a review; the branch after it is a guard): not opened, a minute.
    'open: kept open unraised': ('                open_event = nx_place_open_refused( &place_open_state, threads, count );\n',
                                 '                place_open_state.since = 0;\n'),
    'open: tried again at once': ('                open_event = nx_place_open_refused( &place_open_state, threads, count );\n',
                                  '                threads[i].open = 0;\n'),
    'open: said opened when not raised': (
        '            if (open_event == NX_PLACE_OPEN_OPENED && threads[i].id == place_open_state.id)\n'
        '                open_event = nx_place_open_refused( &place_open_state, threads, count );\n            else\n',
        '            if (0) ;\n            else\n'),
    'open: not kept': ('        thread->place_open = t->open;\n', ''),
    'open: not read': ('        t->open = thread->place_open;\n', ''),
    'open: no line': ('            nx_place_open_line( opening, size, open_event, &place_open_state, thread->name );\n', '            ;\n'),
    'open: line not written': ('        if (open_line[0]) wine_nx_runtime_trace( open_line );\n        if (spread_line[0])',
                               '        if (spread_line[0])'),
    'open: on with the setting off': ('const char *off = !enabled ? "own-core-open=0"', 'const char *off = 0 ? "own-core-open=0"'),
    'open: on without shared cores': (': place_state.mode == NX_PLACE_OFF ? "shared cores are off" : NULL;', ': NULL;'),
    'open: on without 58': ('!(priorities & (1ull << NX_PLACE_OPEN_PRIORITY))))', '0))'),
    'the placement not in [CORES]': ('                         mode, __atomic_load_n( &place_shared_mask',
                                     '                         NX_PLACE_OFF, __atomic_load_n( &place_shared_mask'),
}
runs = {name: pool.submit(runtime_part, re.sub(r'\W+', '-', name), mutate(profile, old, new, name))
        for name, (old, new) in profile_mutants.items()}
for name in profile_mutants:
    assert runs[name].result(), f'mutant survived: runtime, {name}'
    print(f'mutant fails as it should: runtime, {name}')

# 3. horizon_pin_current_thread on a model of the kernel.
pin_fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef unsigned long ULONG_PTR;
typedef int LONG;
typedef unsigned int u32, Handle, Result;
typedef int s32;
#define InterlockedIncrement(p) (++*(p))
#define CUR_THREAD_HANDLE 0
#define R_FAILED(r) (!!(r))
#define WARN(...) ((void)0)
#define TRACE(...) ((void)0)
static LONG next_core_index;
static ULONG_PTR horizon_get_system_affinity_mask(void) { return 7; }
static unsigned int horizon_get_processor_count(void) { return 3; }
/* KThread::SetCoreMask: a thread moves only when the core it runs on leaves
 * its mask, to its ideal core. A new thread runs on core 0. */
static int active;
static u32 thread_mask = 15;
static Result svcSetThreadCoreMask(Handle h, s32 core, u32 mask)
{
    assert(!h && mask && mask < 8 && (core < 0 || (mask & (1u << core))));
    if (!(mask & (1u << active))) active = core;
    thread_mask = mask;
    return 0;
}
struct horizon_pipe { unsigned int client_cores; };
static struct horizon_pipe pipe;
static struct { int request_fd; } data;
#define get_thread_data() (&data)
static struct horizon_pipe *horizon_pipe_from_fd(int fd) { (void)fd; return &pipe; }
static unsigned int shared;
static unsigned int shared_cores(void) { return shared; }
static unsigned int (*wine_nx_thread_shared_cores)(void) = shared_cores;
static int fixed;
static void affinity_fixed(void) { fixed++; }
static void (*wine_nx_thread_affinity_fixed)(void) = affinity_fixed;
static int wine_nx_affinity_all_cores_free = 1;
'''
pin_main = r'''
int main(void)
{
    static const int cores[4] = { 1, 2, 1, 2 };
    int i;

    /* Shared 1+2 (core 0 the main thread's own): each new thread on the
     * next of them in turn, then sharing both; its connection thread too. */
    shared = 6;
    for (i = 0; i < 4; i++)
    {
        active = 0;
        thread_mask = 15;
        horizon_pin_current_thread(0);
        assert(active == cores[i] && thread_mask == 6 && pipe.client_cores == 6);
    }
    /* Pinned: one core each in turn, as the authors had it. */
    shared = 0;
    for (i = 0; i < 3; i++)
    {
        active = 0;
        horizon_pin_current_thread(0);
        assert(thread_mask == 1u << ((4 + i) % 3) && active == (4 + i) % 3 && pipe.client_cores == thread_mask);
    }
    /* All of 0-2 shared (no own core yet): core 0, where a new thread
     * starts, is in the mask, so the kernel would leave every thread there;
     * the first step spreads them in turn. */
    shared = 7;
    for (i = 0; i < 3; i++)
    {
        int want = next_core_index % 3;

        active = 0;
        horizon_pin_current_thread(0);
        assert(active == want && thread_mask == 7 && pipe.client_cores == 7);
    }
    /* The program's own affinity stays the program's, shared or not. */
    shared = 6;
    active = 0;
    horizon_pin_current_thread(1);
    assert(thread_mask == 1 && active == 0 && fixed == 1);
    /* All of 0-2 asked for (PhysX 2.x's threads, a main thread put back
     * after timing on core 0) is no request: the next shared core, then the
     * shared ones, not fixed (affinity-all-cores-free). */
    active = 0;
    horizon_pin_current_thread(7);
    assert(thread_mask == 6 && (active == 1 || active == 2) && fixed == 1 && pipe.client_cores == 6);
    /* Off: pinned at core 0 on all three and fixed, as before. */
    wine_nx_affinity_all_cores_free = 0;
    active = 0;
    horizon_pin_current_thread(7);
    assert(thread_mask == 7 && active == 0 && fixed == 2);
    puts("pin");
    return 0;
}
'''


def pin_part(name, source):
    text = pin_fixture + ''.join(definition(source, f) for f in (
        'lowest_set_core', 'nth_core_mask', 'count_mask_bits', 'horizon_pin_current_thread')) + pin_main
    tree = work / ('pin-' + name)
    tree.mkdir(parents=True, exist_ok=True)
    (tree / 'test.c').write_text(text)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-fsanitize=address,undefined', str(tree / 'test.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'pin {name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True, timeout=60).returncode


assert pin_part('original', horizon) == 0, 'horizon_pin_current_thread fails'
print('pin: a new thread while shared goes to the next shared core, then shares; pinned as before otherwise')
pin_mutants = {
    'one step': ('            svcSetThreadCoreMask( CUR_THREAD_HANDLE, preferred, (u32)first );\n', ''),
    'the shared cores ignored': ('        if (shared)\n        {\n            /* Shared cores',
                                 '        if (0)\n        {\n            /* Shared cores'),
    'all of 0-2 while shared': ('            mask = shared;\n', '            mask = system_mask;\n'),
    'all cores pinned': ('    if (mask == system_mask && wine_nx_affinity_all_cores_free) requested_mask = mask = 0;\n', ''),
    'all cores freed, still fixed': ('requested_mask = mask = 0;\n', 'mask = 0;\n'),
    'the switch ignored': ('mask == system_mask && wine_nx_affinity_all_cores_free)', 'mask == system_mask)'),
}
for name, (old, new) in pin_mutants.items():
    assert pin_part(re.sub(r'\W+', '-', name), mutate(horizon, old, new, name)) != 0, f'mutant survived: pin, {name}'
    print(f'mutant fails as it should: pin, {name}')


# 4. The setting.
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
    default = runtime.index('        runtime_shared_cores = 1;\n')
    read = runtime.index('            runtime_shared_cores = settings.shared_cores;\n')
    spread = runtime.index('    wine_nx_thread_configure_spread( runtime_thread_spread );\n')
    shared = runtime.index('    wine_nx_thread_configure_shared( runtime_shared_cores_all && runtime_shared_cores );\n')
    assert default < runtime.index('launcher_settings_read( &kv, &settings );', default) < read < spread < shared
    config = runtime.index('    runtime_shared_cores_all = wine_nx_config_bool( &runtime_config, "shared-cores", 1 );\n')
    assert config < shared
    assert 'static int runtime_shared_cores_all = 1, runtime_shared_cores;' in runtime
    assert 'ADD_ROW( ROW_SHARED_CORES, SECTION_EMULATION, "Shared cores",' in launcher
    assert 'p->settings.shared_cores = action == UI_ACTION_RESET ? 1 : !p->settings.shared_cores;' in launcher
    assert '    p->settings.shared_cores = 1;' in launcher
    # own-core-open: on unless 0 or off in the game's settings, handed over after the lock boost.
    assert 'static int runtime_own_core_open = 1;' in runtime
    reset = runtime.index('        runtime_own_core_open = 1;\n')
    read = runtime.index('                if (launcher_kv_get( &kv, "own-core-open", value, sizeof(value) ))\n'
                         '                    runtime_own_core_open = strcmp( value, "0" ) && strcasecmp( value, "off" );\n')
    boost = runtime.index('    wine_nx_lock_boost_configure( runtime_lock_boost );\n')
    opened = runtime.index('    wine_nx_thread_configure_open( runtime_own_core_open );\n')
    assert reset < read < shared < boost < opened


assert settings_test('original', settings_h) == 0, 'the settings host test fails'
setting_checks(runtime, launcher)
settings_mutants = {
    'off by default': ('launcher_setting_state( kv, "shared-cores" ) != 0',
                       'launcher_setting_state( kv, "shared-cores" ) == 1'),
    'never read': ('settings->shared_cores = launcher_setting_state( kv, "shared-cores" ) != 0;',
                   'settings->shared_cores = 1;'),
    'never written': ('launcher_kv_set( kv, "shared-cores", settings->shared_cores ? NULL : "0" ) &&', ''),
    'on written too': ('settings->shared_cores ? NULL : "0"', 'settings->shared_cores ? "1" : "0"'),
    'thread spread turned off with it': ('settings->shared_cores = launcher_setting_state( kv, "shared-cores" ) != 0;',
                                         'settings->shared_cores = launcher_setting_state( kv, "shared-cores" ) != 0;'
                                         ' if (!settings->shared_cores) settings->thread_spread = 0;'),
}
runs = {name: pool.submit(settings_test, re.sub(r'\W+', '-', name), mutate(settings_h, old, new, name))
        for name, (old, new) in settings_mutants.items()}
for name in settings_mutants:
    assert runs[name].result() != 0, f'mutant survived: settings, {name}'
    print(f'mutant fails as it should: settings, {name}')
runtime_mutants = {
    'the setting not taken': ('            runtime_shared_cores = settings.shared_cores;\n', ''),
    'never handed over': ('    wine_nx_thread_configure_shared( runtime_shared_cores_all && runtime_shared_cores );\n',
                          ''),
    'off by default': ('        runtime_shared_cores = 1;\n', '        runtime_shared_cores = 0;\n'),
    'settings.json not read': ('    runtime_shared_cores_all = wine_nx_config_bool( &runtime_config, "shared-cores", 1 );\n',
                               ''),
    'own-core-open off by default': ('static int runtime_own_core_open = 1;', 'static int runtime_own_core_open = 0;'),
    'own-core-open not reset': ('        runtime_own_core_open = 1;\n', ''),
    'own-core-open not read': ('if (launcher_kv_get( &kv, "own-core-open", value, sizeof(value) ))', 'if (0)'),
    'own-core-open off taken for on': ('runtime_own_core_open = strcmp( value, "0" ) && strcasecmp( value, "off" );',
                                       'runtime_own_core_open = 1;'),
    'own-core-open never handed over': ('    wine_nx_thread_configure_open( runtime_own_core_open );\n', ''),
    'own-core-open before the shared cores': (
        '    wine_nx_thread_configure_shared( runtime_shared_cores_all && runtime_shared_cores );\n    wine_nx_lock_boost_configure( runtime_lock_boost );\n    wine_nx_thread_configure_open( runtime_own_core_open );\n',
        '    wine_nx_thread_configure_open( runtime_own_core_open );\n    wine_nx_thread_configure_shared( runtime_shared_cores_all && runtime_shared_cores );\n    wine_nx_lock_boost_configure( runtime_lock_boost );\n'),
}
for name, (old, new) in runtime_mutants.items():
    try:
        setting_checks(mutate(runtime, old, new, name), launcher)
    except (AssertionError, ValueError):
        print(f'mutant fails as it should: runtime, {name}')
        continue
    raise AssertionError(f'mutant survived: runtime, {name}')
print(f'Shared cores check passed; scratch in {work}')
