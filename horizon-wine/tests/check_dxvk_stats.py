#!/usr/bin/env python3
"""Our DXVK 3.1.1 patch 0003 (patches/dxvk-3.1.1): one [DXVK] line every
ten seconds of what the frames cost -- frames and fps, draws, CS chunks and
submits a frame, the game's waits on the CS thread, the GPU's idle share --
from the device's own counters.

DxvkDevice::autorunReportStats, as the patch adds it, is built on the host
against small stand-ins for DXVK's counters, clock, lock, environment and
logger, and run through ten-second windows. The hook in presentImage and
the members in the header are read from the patch. Mutants of either must
fail.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hw = root / 'horizon-wine'
patch_path = hw / 'patches/dxvk-3.1.1/0003-autorun-frame-costs-every-ten-seconds.patch'
patch = patch_path.read_text(encoding='utf-8')
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
work = Path(tempfile.mkdtemp(prefix='dxvk-stats-'))


def added(text, path):
    """The lines the patch adds to one file, as one text."""
    for block in re.split(r'(?m)^diff --git ', text)[1:]:
        if block.startswith(f'a/{path} '):
            return ''.join(line[1:] + '\n' for line in block.split('\n')
                           if line.startswith('+') and not line.startswith('+++'))
    raise AssertionError(f'the patch does not change {path}')


def function(text):
    start = text.index('  void DxvkDevice::autorunReportStats() {')
    end = text.index('\n  }\n', start) + len('\n  }\n')
    return text[start:end]


fixture = r'''
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace dxvk {
  enum class DxvkStatCounter : uint32_t {
    CmdDrawCalls, QueueSubmitCount, QueuePresentCount, CsSyncCount, CsSyncTicks, CsChunkCount, GpuIdleTicks,
    NumCounters
  };

  struct DxvkStatCounters {
    uint64_t c[uint32_t(DxvkStatCounter::NumCounters)] = { };
    uint64_t getCtr(DxvkStatCounter x) const { return c[uint32_t(x)]; }
    void addCtr(DxvkStatCounter x, uint64_t v) { c[uint32_t(x)] += v; }
    DxvkStatCounters diff(const DxvkStatCounters& other) const {
      DxvkStatCounters r;
      for (uint32_t i = 0; i < uint32_t(DxvkStatCounter::NumCounters); i++)
        r.c[i] = c[i] - other.c[i];
      return r;
    }
  };

  struct high_resolution_clock {
    using duration = std::chrono::microseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<high_resolution_clock, duration>;
    static time_point t;
    static time_point now() { return t; }
  };
  high_resolution_clock::time_point high_resolution_clock::t = high_resolution_clock::time_point(std::chrono::seconds(1000));

  namespace sync { using Spinlock = std::mutex; }
  namespace env {
    std::string getEnvVar(const char* name) { const char* v = getenv(name); return v ? v : ""; }
  }
  namespace str {
    template<typename... Args> std::string format(const Args&... args) {
      std::stringstream s;
      (s << ... << args);
      return s.str();
    }
  }

  std::vector<std::string> lines;
  struct Logger { static void info(const std::string& s) { lines.push_back(s); } };

  struct DxvkDevice {
    DxvkStatCounters counters;
    int reads = 0;
    DxvkStatCounters getStatCounters() { reads++; return counters; }
    void autorunReportStats();

    sync::Spinlock m_autorunStatLock;
    bool m_autorunStatStarted = false;
    bool m_autorunStatOff = false;
    high_resolution_clock::time_point m_autorunStatTime;
    DxvkStatCounters m_autorunStatLast;
  };

@FUNCTION@
}

using namespace dxvk;

static void later(long long us) { high_resolution_clock::t += std::chrono::microseconds(us); }

static void frames(DxvkDevice& d, uint64_t n, uint64_t draws, uint64_t chunks, uint64_t submits, uint64_t syncs,
                   uint64_t sync_us, uint64_t idle_us) {
  d.counters.addCtr(DxvkStatCounter::QueuePresentCount, n);
  d.counters.addCtr(DxvkStatCounter::CmdDrawCalls, draws);
  d.counters.addCtr(DxvkStatCounter::CsChunkCount, chunks);
  d.counters.addCtr(DxvkStatCounter::QueueSubmitCount, submits);
  d.counters.addCtr(DxvkStatCounter::CsSyncCount, syncs);
  d.counters.addCtr(DxvkStatCounter::CsSyncTicks, sync_us);
  d.counters.addCtr(DxvkStatCounter::GpuIdleTicks, idle_us);
}

static void line_is(size_t i, const char* want) {
  assert(lines.size() > i);
  if (lines[i] != want) {
    fprintf(stderr, "line %zu:\n  got  %s\n  want %s\n", i, lines[i].c_str(), want);
    abort();
  }
}

int main() {
  unsetenv("DXVK_AUTORUN_STATS");
  {
    DxvkDevice d;
    /* Counters from before the first present are not the first window's. */
    frames(d, 7, 7000, 70, 14, 3, 5000, 0);
    d.autorunReportStats();
    assert(lines.empty() && d.reads == 1);
    /* Under ten seconds: nothing read, nothing said. */
    later(5000000);
    frames(d, 150, 150 * 1234, 1845, 300, 20, 60000, 1750000);
    d.autorunReportStats();
    later(4999999);
    d.autorunReportStats();
    assert(lines.empty() && d.reads == 1);
    /* Ten seconds: 300 frames, 1234 draws, 12.3 CS chunks, 2 submits a
     * frame; 45 waits, 120.5 ms; 3.5 s of 10 the GPU idle. */
    frames(d, 150, 150 * 1234, 1845, 300, 25, 60500, 1750000);
    later(1);
    d.autorunReportStats();
    assert(d.reads == 2 && lines.size() == 1);
    line_is(0, "[DXVK] over 10.0 s: 300 frames (30.0 fps); a frame: 1234 draws, 12.3 CS chunks, 2.0 submits; "
               "the game waited on the CS thread 45 times, 120.5 ms; GPU idle 35%");
    /* The next window from there: 12.5 s, no frame, the idle count ahead
     * of the clock (read apart): at most 100%. */
    later(12500000);
    frames(d, 0, 50, 4, 1, 0, 0, 13000000);
    d.autorunReportStats();
    line_is(1, "[DXVK] over 12.5 s: 0 frames (0.0 fps); a frame: 50 draws, 4.0 CS chunks, 1.0 submits; "
               "the game waited on the CS thread 0 times, 0.0 ms; GPU idle 100%");
    /* Another thread presenting at the same moment: it says nothing. */
    later(10000000);
    frames(d, 599, 600, 600, 600, 0, 0, 0);
    {
      std::lock_guard<std::mutex> other(d.m_autorunStatLock);
      d.autorunReportStats();
    }
    assert(lines.size() == 2 && d.reads == 3);
    d.autorunReportStats();
    line_is(2, "[DXVK] over 10.0 s: 599 frames (59.9 fps); a frame: 1 draws, 1.0 CS chunks, 1.0 submits; "
               "the game waited on the CS thread 0 times, 0.0 ms; GPU idle 0%");
  }
  /* DXVK_AUTORUN_STATS=0: never a line. */
  setenv("DXVK_AUTORUN_STATS", "0", 1);
  {
    DxvkDevice d;
    d.autorunReportStats();
    for (int i = 0; i < 5; i++) {
      later(10000000);
      frames(d, 300, 300, 300, 300, 0, 0, 0);
      d.autorunReportStats();
    }
    assert(lines.size() == 3 && d.reads == 1);
  }
  puts("dxvk stats: ten-second windows, per frame, waits, GPU idle, the lock and the switch passed");
  return 0;
}
'''


def run(name, body):
    tree = work / name
    tree.mkdir(parents=True)
    (tree / 'test.cpp').write_text(fixture.replace('@FUNCTION@', body))
    build = subprocess.run([cxx, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            str(tree / 'test.cpp'), '-o', str(tree / 'test')], capture_output=True, text=True)
    if build.returncode:
        raise AssertionError(f'{name} does not build:\n{build.stderr}')
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True, timeout=60)


def patch_checks(text):
    device = added(text, 'src/dxvk/dxvk_device.cpp')
    header = added(text, 'src/dxvk/dxvk_device.h')
    # The hook: the first thing presentImage does, once.
    assert re.search(r'DxvkSubmitStatus\*\s+status\) \{\n\+    autorunReportStats\(\);\n', text), \
        'presentImage does not report first'
    assert device.count('autorunReportStats();') == 1, 'reported more than once a present'
    assert 'void autorunReportStats();' in header, 'not declared'
    for member in ('sync::Spinlock              m_autorunStatLock;', 'bool                        m_autorunStatStarted = false;',
                   'bool                        m_autorunStatOff = false;',
                   'high_resolution_clock::time_point m_autorunStatTime;',
                   'DxvkStatCounters            m_autorunStatLast;'):
        assert member in header, f'no member {member}'
    # Nothing under the device's own stat lock: getStatCounters takes it.
    body = function(device)
    assert 'm_statLock' not in body, 'the stat lock held around getStatCounters'
    return body


body = patch_checks(patch)
result = run('original', body)
assert result.returncode == 0, result.stderr + result.stdout
print(result.stdout.strip())


def must_fail(name, check):
    try:
        result = check()
    except AssertionError:
        print(f'mutant fails as it should: {name}')
        return
    assert result is not None and result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')


def mutate(text, name, old, new):
    assert text.count(old) == 1, f'{name}: {old!r} found {text.count(old)} times'
    return text.replace(old, new)


mutants = {
    'nine seconds a window': ('if (us < 10000000ull)', 'if (us < 9000000ull)'),
    'eleven seconds a window': ('if (us < 10000000ull)', 'if (us < 11000000ull)'),
    'the lock not tried': ('if (!lock || m_autorunStatOff)', 'if (m_autorunStatOff)'),
    'the switch ignored': ('if (!lock || m_autorunStatOff)', 'if (!lock)'),
    'the switch read wrong': ('getEnvVar("DXVK_AUTORUN_STATS") == "0"', 'getEnvVar("DXVK_AUTORUN_STATS") == "1"'),
    'the first window from the start of time': ('      m_autorunStatLast = getStatCounters();\n', ''),
    'every window from the first': ('    m_autorunStatLast = counters;\n', ''),
    'the clock not moved on': ('    m_autorunStatLast = counters;\n    m_autorunStatTime = now;\n',
                               '    m_autorunStatLast = counters;\n'),
    'draws not a frame\'s': ('draws / per', 'draws'),
    'chunks not a frame\'s': ('CsChunkCount) * 10u / per', 'CsChunkCount) * 10u'),
    'a frameless window divides by zero': ('uint64_t per = frames ? frames : 1u;', 'uint64_t per = frames;'),
    'idle over 100%': ('std::min<uint64_t>(idle * 100u / us, 100u)', 'idle * 100u / us'),
    'wait time in microseconds': ('CsSyncTicks) / 100u;', 'CsSyncTicks) / 10u;'),
    'fps in whole frames': ('frames * 10000000ull / us', 'frames * 1000000ull / us * 10u'),
}
for name, (old, new) in mutants.items():
    must_fail(name, lambda: run(re.sub(r'\W+', '-', name), mutate(body, name, old, new)))

patch_mutants = {
    'presentImage not hooked': ('          DxvkSubmitStatus*         status) {\n+    autorunReportStats();\n',
                                '          DxvkSubmitStatus*         status) {\n+\n'),
    'not declared': ('+    void autorunReportStats();\n', '+\n'),
    'no switch member': ('+    bool                        m_autorunStatOff = false;\n', '+\n'),
    'under the stat lock': ('    DxvkStatCounters counters = getStatCounters();',
                            '    std::lock_guard<sync::Spinlock> s(m_statLock);\n+    DxvkStatCounters counters = getStatCounters();'),
}
for name, (old, new) in patch_mutants.items():
    must_fail('patch, ' + name, lambda: patch_checks(mutate(patch, name, old, new)) and None)

print(f'dxvk stats: {len(mutants) + len(patch_mutants)} mutants fail; scratch in {work}')
