#!/usr/bin/env python3
"""FEX's per-thread counters reach [FEXSTAT] (fex/thread-stats-to-the-runtime.patch,
source/fex_unix.c, runtime.c runtime_format_fexstat).

Upstream FEX hands its counters out of a shared memory file (StatAlloc, the
unixlib's GetSHMStatsVMA), which Horizon has not: the runtime's table has
entries 4 and 5 unsupported, so no thread was counted. On the host:
 1. the patch, as it is: the Horizon part of StatAlloc (asks the runtime's
    version, names each thread's block, takes it back, never frees it) built
    with the real FEXCore SHMStats.h (WINE_NX_FEX_DIR, as check_fex_heap.py)
    against the real query, stats_attach, stats_detach and
    wine_nx_fex_stats_total of fex_unix.c, through the table by number:
    eight threads count as FEX counts while the runtime sums them, every total
    only grows and ends exact; an ending thread still counts after its block
    is taken back (ASan: the block must still be there); a later thread gets
    the block zeroed; a full runtime and an older one (without version 5)
    leave the thread uncounted; the block's layout is fex/unixlib.h's;
 2. runtime_format_fexstat of runtime.c: the line, the units (19.2 ticks a
    microsecond), the interval, nothing before FEX ever counted;
 3. the build applies the patch to all three FEX builds, FEX_PROFILESTATS is on
    by default, runtime_report_interpreter prints the line after [PROGRESS].
Each of the mutants must fail."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import platform
import re
import subprocess
import sys
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
fex = Path(os.environ.get('WINE_NX_FEX_DIR', horizon_wine / 'toolchains/fex-2611-fork'))
texts = {
    'patch': (horizon_wine / 'fex/thread-stats-to-the-runtime.patch').read_text(),
    'unixlib': (horizon_wine / 'fex/unixlib.h').read_text(),
    'unix': (horizon_wine / 'source/fex_unix.c').read_text(),
    'runtime': (horizon_wine / 'source/runtime.c').read_text(),
    'build': (horizon_wine / 'tools/build-fex-window.sh').read_text(),
    'options': (horizon_wine / 'source/fex_options.h').read_text(),
}
shmstats = (fex / 'FEXCore/include/FEXCore/Utils/SHMStats.h').read_text()
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
work = Path(tempfile.mkdtemp(prefix='fex-stats-', dir=os.environ.get('TMPDIR')))


def function(source, head):
    begin = source.index(head)
    brace = source.index('{', begin)
    depth, stop = 1, brace + 1
    while depth:
        depth += (source[stop] == '{') - (source[stop] == '}')
        stop += 1
    return source[begin:stop]


def added(patch, path):
    section = patch.split(f'+++ b/{path}\n', 1)[1].split('\ndiff --git', 1)[0]
    return '\n'.join(line[1:] for line in section.splitlines() if line.startswith('+'))


def text_error(t):
    patch = t['patch']
    if '\n-' in patch.split('diff --git', 1)[1].replace('\n--- a/', ''):
        return 'the patch takes lines away'
    build = t['build']
    if 'fixes="$fixes $horizon_wine/fex/thread-stats-to-the-runtime.patch"' not in \
            build.split('if [ "$fork" = 1 ]', 1)[0]:
        return 'not every FEX build applies the patch'
    option = re.search(r'\{ NX_FEX_PROFILE_STATS, "FEX_PROFILESTATS",\s*"[^"]*",\s*(\d), (\d), 2, \{ "0", "1" \}',
                       t['options'])
    if not option or option.group(2) != '1':
        return 'FEX_PROFILESTATS is not on by default'
    report = function(t['runtime'], 'static void runtime_report_interpreter(void)' + chr(10) + '{')
    progress = report.find('log_line( "[PROGRESS]')
    line = report.find('runtime_format_fexstat( fex_line, sizeof(fex_line), fex_now, last_fex, threads, refused,')
    if progress < 0 or line < progress or report.find('log_line( "%s", fex_line );', line) < 0:
        return 'no [FEXSTAT] line after [PROGRESS]'
    if 'extern int wine_nx_fex_stats_total( uint64_t *total, unsigned int *refused ) __attribute__((weak));' not in report:
        return 'the runtime does not read the totals weakly'
    # A miss is counted always, its read lock timed in one of
    # HorizonReadLockSample only; the runtime scales by the same number.
    lookup = added(patch, 'FEXCore/Source/Interface/Core/LookupCache.h')
    if not re.search(r'Thread->ThreadStats && \(Thread->ThreadStats->AccumulatedCacheMissCount & '
                     r'\(FEXCore::SHMStats::HorizonReadLockSample - 1\)\) \?\n\s*nullptr :', lookup):
        return 'the read lock is timed on every miss'
    if 'static_assert(FEXCore::SHMStats::HorizonReadLockSample == WINE_NX_FEX_STAT_READ_LOCK_SAMPLE);' not in \
            added(patch, 'Source/Windows/Common/SHMStats.cpp'):
        return 'FEX does not check its sample against the runtime\'s'
    return None


fixture = r'''
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <string>
#include <thread>
#include <vector>
using NTSTATUS = uint32_t;
using u64 = uint64_t;
constexpr NTSTATUS STATUS_SUCCESS = 0, STATUS_INVALID_PARAMETER = 0xc000000d, STATUS_NO_MEMORY = 0xc0000017;
constexpr NTSTATUS STATUS_REVISION_MISMATCH = 0xc0000059, STATUS_NOT_SUPPORTED = 0xc00000bb;
using unixlib_entry_t = NTSTATUS (*)(void*);
#define C_ASSERT(e) static_assert(e, #e)
@@UNIXLIB@@
@@SHMSTATS@@
namespace fextl { template<typename T> using vector = std::vector<T>; }
static std::atomic<unsigned> fex_allocations;
static size_t fex_allocation_size, fex_allocation_alignment;
namespace FEXCore::Allocator {
void* aligned_alloc(size_t alignment, size_t size) {
  fex_allocations++;
  fex_allocation_size = size;
  fex_allocation_alignment = alignment;
  return std::aligned_alloc(alignment, size);
}
}
enum class FEXUnixLibFunctions : uint32_t {};
static int wine_nx_fex_exception_attach(void) { return 0; }
static NTSTATUS unsupported(void* args) { (void)args; return STATUS_NOT_SUPPORTED; }
static NTSTATUS other(void* args) { (void)args; return STATUS_SUCCESS; }
#define allocate other
#define release other
#define flush other
#define attach_thread other
#define heap_allocate other
#define heap_reallocate other
#define heap_free other
#define protect_code other
#define keep_memory other
@@QUERY@@
@@STATS@@
@@TABLE@@
#undef allocate
#undef release
#undef flush
#undef attach_thread
#undef heap_allocate
#undef heap_reallocate
#undef heap_free
#undef protect_code
#undef keep_memory
// A runtime from before the calls: its query has no version 5 and its table
// ends at WINE_NX_FEX_KEEP_MEMORY.
static bool old_runtime;
static unsigned calls_past_old_table;
namespace FEX::Windows::UnixLib {
NTSTATUS Call(FEXUnixLibFunctions code, void* args) {
  const auto number = static_cast<unsigned>(code);
  assert(number < sizeof(wine_nx_fex_unix_funcs) / sizeof(*wine_nx_fex_unix_funcs));
  if (old_runtime) {
    if (number > WINE_NX_FEX_KEEP_MEMORY) { calls_past_old_table++; return STATUS_SUCCESS; }
    auto* q = static_cast<wine_nx_fex_query*>(args);
    if (number == WINE_NX_FEX_QUERY && q->version != WINE_NX_FEX_ABI_VERSION && q->version != WINE_NX_FEX_ABI_KEEP_MEMORY)
      return STATUS_REVISION_MISMATCH;
  }
  return wine_nx_fex_unix_funcs[number](args);
}
}
namespace FEX::Windows {
class StatAlloc final {
public:
  StatAlloc(FEXCore::SHMStats::AppType AppType);
  // FEX's own (Source/Common/SHMStats.cpp): with no shared file it returns at once.
  void SaveHeader(FEXCore::SHMStats::AppType) {}
@@HEADER_PUBLIC@@
private:
@@HEADER_PRIVATE@@
};
StatAlloc::StatAlloc(FEXCore::SHMStats::AppType AppType) {
  (void)AppType;
@@CONSTRUCTOR@@
}
@@HORIZON@@
}
@@FORMAT@@

struct Thread { FEXCore::SHMStats::ThreadStats* ThreadStats; };
using FEX::Windows::StatAlloc;

static void totals(uint64_t* out, int* threads = nullptr, unsigned* refused = nullptr) {
  unsigned r;
  int n = wine_nx_fex_stats_total(out, &r);
  if (threads) *threads = n;
  if (refused) *refused = r;
}

int main() {
  uint64_t sum[WINE_NX_FEX_STAT_COUNT], before[WINE_NX_FEX_STAT_COUNT];
  unsigned refused;
  int threads;

  // Nothing named yet: no line.
  totals(sum, &threads, &refused);
  assert(threads == -1 && refused == 0);
  for (auto v : sum) assert(v == 0);
  // The DLL repository's FEX asks for shared memory: 4 and 5 stay unsupported.
  assert(wine_nx_fex_unix_funcs[4] == unsupported && wine_nx_fex_unix_funcs[5] == unsupported);

  {
    old_runtime = true;
    StatAlloc stale(FEXCore::SHMStats::AppType::WIN_WOW64);
    assert(!stale.AllocateSlot(7) && calls_past_old_table == 0);
    old_runtime = false;
  }

  StatAlloc stats(FEXCore::SHMStats::AppType::WIN_ARM64EC);
  // Eight threads count as FEX does, while the runtime sums them.
  constexpr unsigned workers = 8, rounds = 20000;
  std::atomic<unsigned> named {}, counted {}, done {};
  std::vector<std::thread> pool;
  std::vector<FEXCore::SHMStats::ThreadStats*> slots(workers);
  for (unsigned t = 0; t < workers; t++) pool.emplace_back([&, t] {
    Thread self {stats.AllocateSlot(100 + t)};
    assert(self.ThreadStats);
    slots[t] = self.ThreadStats;
    assert(!(reinterpret_cast<uintptr_t>(self.ThreadStats) & 63));
    // All named before any ends: no block goes to another of them.
    named++;
    while (named < workers) std::this_thread::yield();
    auto* state = &self;
    for (unsigned i = 0; i < rounds; i++) {
      FEXCORE_PROFILE_INSTANT_INCREMENT(state, AccumulatedCacheMissCount, 1);
      FEXCORE_PROFILE_INSTANT_INCREMENT(state, AccumulatedFloatFallbackCount, 2);
      if (!(i % 100)) {
        FEXCORE_PROFILE_INSTANT_INCREMENT(state, AccumulatedJITCount, 1);
        FEXCORE_PROFILE_ACCUMULATION(state, AccumulatedJITTime);
      }
      FEXCORE_PROFILE_INSTANT_INCREMENT(state, AccumulatedSMCCount, t);
    }
    counted++;
    while (counted < workers) std::this_thread::yield();
    stats.DeallocateSlot(self.ThreadStats);
    // On its way out the thread still counts (DestroyThread takes the lock).
    std::atomic_ref<uint64_t>(self.ThreadStats->AccumulatedCacheWriteLockTime).fetch_add(1, std::memory_order_relaxed);
    done++;
  });
  uint64_t last[WINE_NX_FEX_STAT_COUNT] = {};
  while (done < workers) {
    totals(sum);
    for (unsigned i = 0; i < WINE_NX_FEX_STAT_COUNT; i++) assert(sum[i] >= last[i]);
    memcpy(last, sum, sizeof(sum));
  }
  for (auto& thread : pool) thread.join();
  totals(sum, &threads, &refused);
  assert(threads == 0 && refused == 0);
  assert(sum[WINE_NX_FEX_STAT_CACHE_MISS] == workers * rounds);
  assert(sum[WINE_NX_FEX_STAT_FLOAT_FALLBACK] == 2ull * workers * rounds);
  assert(sum[WINE_NX_FEX_STAT_JIT_COUNT] == workers * (rounds / 100));
  assert(sum[WINE_NX_FEX_STAT_JIT_TIME] > 0);
  assert(sum[WINE_NX_FEX_STAT_SMC] == (uint64_t)rounds * (workers * (workers - 1) / 2));
  // What a thread counts after its block was taken back is not the runtime's.
  assert(sum[WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME] == 0);
  assert(fex_allocations == workers && fex_allocation_size >= 128 && fex_allocation_alignment >= 64);

  // A later thread gets an ended thread's block, zeroed, and counts from 0.
  auto* again = stats.AllocateSlot(200);
  bool reused = false;
  for (auto* slot : slots) reused |= slot == again;
  assert(reused && fex_allocations == workers && again->TID == 200 && again->AccumulatedCacheMissCount == 0);
  memcpy(before, sum, sizeof(sum));
  again->AccumulatedCacheMissCount += 5;
  totals(sum, &threads);
  assert(threads == 1 && sum[WINE_NX_FEX_STAT_CACHE_MISS] == before[WINE_NX_FEX_STAT_CACHE_MISS] + 5);
  stats.DeallocateSlot(again);
  totals(sum, &threads);
  assert(threads == 0 && sum[WINE_NX_FEX_STAT_CACHE_MISS] == before[WINE_NX_FEX_STAT_CACHE_MISS] + 5);

  // The runtime full: the thread runs uncounted, the refusal is said.
  std::vector<FEXCore::SHMStats::ThreadStats*> many;
  for (;;) {
    auto* slot = stats.AllocateSlot(1000 + many.size());
    if (!slot) break;
    many.push_back(slot);
    assert(many.size() <= 4096);
  }
  totals(sum, &threads, &refused);
  assert(threads == (int)many.size() && refused == 1 && many.size() >= 256);
  for (auto* slot : many) stats.DeallocateSlot(slot);
  totals(sum, &threads);
  assert(threads == 0);

  // No block, or one that is not a block, is refused.
  wine_nx_fex_stats bad {0, sizeof(wine_nx_fex_thread_stats), 1};
  assert(stats_attach(&bad) == STATUS_INVALID_PARAMETER);
  alignas(64) static wine_nx_fex_thread_stats block {};
  bad = {reinterpret_cast<uintptr_t>(&block) + 4, sizeof(block), 1};
  assert(stats_attach(&bad) == STATUS_INVALID_PARAMETER);
  bad = {reinterpret_cast<uintptr_t>(&block), sizeof(block) - 8, 1};
  assert(stats_attach(&bad) == STATUS_INVALID_PARAMETER);
  bad = {reinterpret_cast<uintptr_t>(&block), sizeof(block), 1};
  assert(stats_detach(&bad) == STATUS_INVALID_PARAMETER);
  assert(stats_attach(nullptr) == STATUS_INVALID_PARAMETER && stats_detach(nullptr) == STATUS_INVALID_PARAMETER);

  // The line: what moved since the last one, times in tenths of a ms.
  uint64_t now[WINE_NX_FEX_STAT_COUNT] = {}, prev[WINE_NX_FEX_STAT_COUNT] = {};
  char line[288];
  now[WINE_NX_FEX_STAT_JIT_COUNT] = 1234;
  now[WINE_NX_FEX_STAT_JIT_TIME] = 19200ull * 567 + 1920 * 8 + 5;  // 567.8 ms
  now[WINE_NX_FEX_STAT_CACHE_MISS] = 98765;
  now[WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME] = 1920 * 3;           // 0.3 ms in one of 64: 19.2
  now[WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME] = 19200ull * 12;     // 12.0 ms
  now[WINE_NX_FEX_STAT_SMC] = 2;
  now[WINE_NX_FEX_STAT_FLOAT_FALLBACK] = 4567;
  now[WINE_NX_FEX_STAT_SIGBUS] = 1;
  now[WINE_NX_FEX_STAT_SIGNAL_TIME] = 1919;                        // 0.0 ms
  now[WINE_NX_FEX_STAT_DISK_CACHE_HIT] = 77;
  int len = runtime_format_fexstat(line, sizeof(line), now, prev, 23, 0, 10);
  const std::string first = "[FEXSTAT] over=10s threads=23 jit=1234 jit_ms=567.8 l1_miss=98765 rlock_ms=19.2 "
                            "wlock_ms=12.0 smc=2 f80=4567 sigbus=1 exc_ms=0.0";
  if (line != first) { fprintf(stderr, "got: %s\n", line); abort(); }
  assert(len == (int)first.size());
  for (unsigned i = 0; i < WINE_NX_FEX_STAT_COUNT; i++) assert(prev[i] == now[i]);
  now[WINE_NX_FEX_STAT_CACHE_MISS] += 10;
  now[WINE_NX_FEX_STAT_JIT_TIME] += 19200 * 2;
  runtime_format_fexstat(line, sizeof(line), now, prev, 3, 2, 30);
  const std::string second = "[FEXSTAT] over=30s threads=3 jit=0 jit_ms=2.0 l1_miss=10 rlock_ms=0.0 "
                             "wlock_ms=0.0 smc=0 f80=0 sigbus=0 exc_ms=0.0 refused=2";
  if (line != second) { fprintf(stderr, "got: %s\n", line); abort(); }
  assert(runtime_format_fexstat(line, sizeof(line), now, prev, -1, 0, 10) == 0 && !line[0]);
  puts("fex stats: the runtime sums eight counting threads exactly, keeps ended ones, reuses blocks; "
       "old and full runtimes count nothing; the line and its units");
  return 0;
}
'''


def host_error(t, name):
    patch, unix = t['patch'], t['unix']
    header = added(patch, 'Source/Windows/Common/SHMStats.h')
    public = header.split('#ifdef FEX_HORIZON\n', 2)[2].split('#else\n', 1)[0]
    private = header.split('#ifdef FEX_HORIZON\n', 3)[3].split('#endif', 1)[0]
    cpp = added(patch, 'Source/Windows/Common/SHMStats.cpp')
    constructor = cpp.split('#ifdef FEX_HORIZON\n', 2)[2].split('#endif', 1)[0]
    horizon = cpp[cpp.index('#ifdef FEX_HORIZON\n// The runtime reads'):]
    horizon = horizon[len('#ifdef FEX_HORIZON\n'):horizon.rindex('#endif')]
    table = unix[unix.index('const unixlib_entry_t wine_nx_fex_unix_funcs[] ='):]
    table = table[:table.index('};') + 2]
    total = function(unix, 'int wine_nx_fex_stats_total(')
    stats = unix[unix.index('#define FEX_STATS_THREADS'):unix.index(total) + len(total)]
    shm = shmstats.replace('#pragma once', '')
    # The sample, as the patch adds it to FEXCore's SHMStats.h (unless the tree has it already).
    sample = added(patch, 'FEXCore/include/FEXCore/Utils/SHMStats.h')
    if 'HorizonReadLockSample' not in shm:
        shm = shm.replace('} // namespace FEXCore::SHMStats', sample + '\n} // namespace FEXCore::SHMStats')
    fmt = function(t['runtime'], 'static int runtime_format_fexstat(')
    # C's void * to a pointer, as C++ will not take it
    cplus = lambda text: re.sub(r'struct (\w+) \*p = args;', r'struct \1 *p = static_cast<struct \1 *>(args);', text)
    parts = {'UNIXLIB': t['unixlib'], 'SHMSTATS': shm, 'QUERY': cplus(function(unix, 'static NTSTATUS query(')),
             'STATS': cplus(stats), 'TABLE': table, 'HEADER_PUBLIC': public, 'HEADER_PRIVATE': private,
             'CONSTRUCTOR': constructor, 'HORIZON': horizon, 'FORMAT': fmt}
    source = fixture
    for key, value in parts.items():
        assert source.count(f'@@{key}@@') == 1, key
        source = source.replace(f'@@{key}@@', value)
    tree = work / name
    tree.mkdir()
    (tree / 'stats.cpp').write_text(source)
    arch = '-DARCHITECTURE_arm64=1' if platform.machine() in ('aarch64', 'arm64') else '-DARCHITECTURE_x86_64=1'
    built = subprocess.run([cxx, '-std=c++20', '-g', arch, '-DFEX_HORIZON_CACHE_TEST', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-Wno-unused-function', '-Wno-unused-const-variable', '-Wno-invalid-offsetof', '-Wno-missing-field-initializers',
                            '-Wno-c99-designator', '-Wno-gnu-zero-variadic-macro-arguments',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-pthread',
                            str(tree / 'stats.cpp'), '-o', str(tree / 'stats')], capture_output=True, text=True)
    if built.returncode:
        return 'build: ' + built.stderr[-1200:]
    # FEX never frees a block (it lives as long as the process): no leak check.
    ran = subprocess.run([str(tree / 'stats')], capture_output=True, text=True, timeout=120,
                         env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
    if ran.returncode:
        return 'run: ' + (ran.stdout + ran.stderr)[-1200:]
    print(ran.stdout.strip())
    return None


def error(t, name):
    return text_error(t) or host_error(t, name)


problem = error(texts, 'original')
if problem:
    sys.exit('FAIL: ' + problem)

# (key, old, new, a build failure is the catch)
mutants = {
    'block freed when the thread ends': ('patch', '+  std::scoped_lock Lock(SlotLock);\n+  FreeSlots.push_back(AllocatedSlot);\n+}\n',
                                         '+  std::free(AllocatedSlot);\n+}\n', False),
    'blocks share cache lines': ('patch', 'aligned_alloc(64, 128)', 'aligned_alloc(16, 112)', False),
    'the old version asked': ('patch', '+  wine_nx_fex_query Args {WINE_NX_FEX_ABI_STATS, sizeof(Args)};',
                              '+  wine_nx_fex_query Args {WINE_NX_FEX_ABI_VERSION, sizeof(Args)};', False),
    'a refusal taken as a block': ('patch', '!= STATUS_SUCCESS) {\n+    std::scoped_lock Lock(SlotLock);\n+    FreeSlots.push_back(Slot);\n+    return nullptr;',
                                   '!= STATUS_SUCCESS) {\n+    std::scoped_lock Lock(SlotLock);\n+    FreeSlots.push_back(Slot);\n+    return Slot;', False),
    'a reused block not zeroed': ('patch', '+  memset(Slot, 0, sizeof(*Slot));\n', '', False),
    'the block not taken back': ('patch', '+  UnixLib::Call(static_cast<FEXUnixLibFunctions>(WINE_NX_FEX_STATS_DETACH), &Args);\n',
                                 '+  (void)Args;\n', False),
    'counted without the runtime\'s word': ('patch', '+  if (!RuntimeTakesStats) {\n+    return nullptr;\n+  }\n', '', False),
    'not in every build': ('build', 'fixes="$fixes $horizon_wine/fex/thread-stats-to-the-runtime.patch"\n', '', False),
    'off by default': ('options', 'log line.",\n      1, 1, 2, { "0", "1" }', 'log line.",\n      1, 0, 2, { "0", "1" }', False),
    'no line printed': ('runtime', '                log_line( "%s", fex_line );\n', '', False),
    'version 5 refused': ('unix', ' &&\n         p->version != WINE_NX_FEX_ABI_STATS))', '))', False),
    'shared memory call taken': ('unix', '    unsupported, unsupported, unsupported, unsupported, unsupported, unsupported, unsupported,\n',
                                 '    unsupported, unsupported, unsupported, unsupported, stats_attach, unsupported, unsupported,\n', False),
    'calls off the table': ('unix', '    keep_memory, stats_attach, stats_detach\n', '    keep_memory, stats_detach, stats_attach\n', False),
    'an ended thread lost': ('unix', '        stats_add( stats_ended, stats_threads[i] );\n', '', False),
    'ended threads not summed': ('unix', '    memcpy( total, stats_ended, sizeof(stats_ended) );\n', '    memset( total, 0, sizeof(stats_ended) );\n', False),
    'no room checked': ('unix', '    if (stats_count < FEX_STATS_THREADS)\n', '    if (1)\n', False),
    'a short block taken': ('unix', ' || p->size != sizeof(struct wine_nx_fex_thread_stats))', ')', False),
    'a line before FEX counted': ('unix', '    threads = stats_named ? (int)stats_count : -1;', '    threads = (int)stats_count;', False),
    'counters out of FEX\'s order': ('unixlib', '    WINE_NX_FEX_STAT_SMC,\n    WINE_NX_FEX_STAT_FLOAT_FALLBACK,\n',
                                     '    WINE_NX_FEX_STAT_FLOAT_FALLBACK,\n    WINE_NX_FEX_STAT_SMC,\n', True),
    'the read lock timed on every miss': ('patch', ' ?\n+          nullptr :\n', ' ?\n+          &Thread->ThreadStats->AccumulatedCacheReadLockTime :\n', False),
    'the sample not scaled back': ('runtime', ' * WINE_NX_FEX_STAT_READ_LOCK_SAMPLE ),', ' ),', False),
    'FEX and the runtime sample apart': ('unixlib', '#define WINE_NX_FEX_STAT_READ_LOCK_SAMPLE 64\n', '#define WINE_NX_FEX_STAT_READ_LOCK_SAMPLE 32\n', True),
    'milliseconds off by ten': ('runtime', '(unsigned long long)((ticks) / 19200)', '(unsigned long long)((ticks) / 1920)', False),
    'the last line not kept': ('runtime', '    memcpy( last, now, sizeof(*last) * WINE_NX_FEX_STAT_COUNT );\n', '', False),
    'read and write lock swapped': ('runtime', '                    TENTHS_MS( d[WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME] * WINE_NX_FEX_STAT_READ_LOCK_SAMPLE ),\n                    TENTHS_MS( d[WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME] ),',
                                    '                    TENTHS_MS( d[WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME] ),\n                    TENTHS_MS( d[WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME] * WINE_NX_FEX_STAT_READ_LOCK_SAMPLE ),', False),
}
def mutant(i, key, old, new):
    mutated = dict(texts)
    mutated[key] = texts[key].replace(old, new)
    return error(mutated, f'mutant{i}')


# Side by side, each in a tree of its own; results in order (CHECK_JOBS=1: one by one).
pool = ThreadPoolExecutor(int(os.environ.get('CHECK_JOBS') or os.cpu_count() or 4))
futures = []
for i, (name, (key, old, new, by_build)) in enumerate(mutants.items()):
    assert texts[key].count(old) == 1, (name, texts[key].count(old))
    futures.append((name, by_build, pool.submit(mutant, i, key, old, new)))
caught = 0
for name, by_build, future in futures:
    why = future.result()
    if why is None:
        sys.exit('FAIL: mutant survived: ' + name)
    if why.startswith('build:') and not by_build:
        sys.exit(f'FAIL: mutant "{name}" does not build: {why}')
    print(f'caught: {name} -- {why.strip().splitlines()[-1][:140]}')
    caught += 1
print('PASS fex stats (%d mutants caught)' % caught)
