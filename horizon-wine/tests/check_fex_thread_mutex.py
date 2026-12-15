#!/usr/bin/env python3
"""FEX's ThreadCreationMutex taken again by the thread that holds it
(horizon-wine/fex/thread-mutex-taken-again.patch; runtime.c).

wow64's NtProtectVirtualMemory holds the mutex across the call
(BTCpuNotifyMemoryProtect before and after) and writes the old protection
where the program asked. On a page of the program's code that MTrack keeps
unwritable the write faults, the fault comes to BTCpuResetToConsistentState,
and its SMC path takes the mutex again: FEX-2611's std::mutex waits for itself
for ever (Carafe's FEX 0028). With FEX_HORIZON the
patch's mutex lets its holder take it again, counts it, says it in [FEXLOG] at
1, 16, 256 and 4096 times; WINE_NX_FEX_RECURSIVE_LOCK=0
(no-fex-recursive-lock.txt in the game's folder) keeps the plain mutex.

1. Static: the patch is in every FEX-2611 build, the runtime reads the mark,
   says it in [INIT] and sets the variable; this check runs with the rest.
   Mutants must fail.
2. Host: the patch's mutex itself, cut out of the patch and built with a
   DWORD, GetCurrentThreadId and LogMan of the host's: taken again it goes on
   and is let go whole; four threads that take it twice over keep a count
   that is not atomic right; with the switch off it waits as FEX's did; the
   notes come at 1 and 16. Mutants must fail.
3. With FEX's source (WINE_NX_FEX_DIR; fails without it): the
   patch applies after horizon-2611.patch and the fixes before it in the
   list, as tools/build-fex-window.sh applies them."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
patch_path = horizon_wine / 'fex/thread-mutex-taken-again.patch'
patch = patch_path.read_text()
build = (horizon_wine / 'tools/build-fex-window.sh').read_text()
runtime = (horizon_wine / 'source/runtime.c').read_text(encoding='utf-8')
console = (horizon_wine / 'check-runtime-console.sh').read_text()
fex = Path(os.environ.get('WINE_NX_FEX_DIR', horizon_wine / 'toolchains/fex-2611-fork'))
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
work = Path(tempfile.mkdtemp(prefix='fex-mutex.', dir=os.environ.get('TMPDIR')))


def added(text, path):
    section = text.split(f'+++ b/{path}\n', 1)[1].split('\ndiff --git', 1)[0]
    return '\n'.join(line[1:] for line in section.splitlines() if line.startswith('+'))


def the_class(text):
    module = added(text, 'Source/Windows/WOW64/Module.cpp')
    start = module.index('class HorizonThreadMutex final {')
    end = module.index('HorizonThreadMutex ThreadCreationMutex;', start)
    return module[start:end]


def static_error(t):
    if 'fixes="$fixes $horizon_wine/fex/thread-mutex-taken-again.patch"\n' not in t['build']:
        return 'not in every FEX-2611 build'
    module = added(t['patch'], 'Source/Windows/WOW64/Module.cpp')
    if '+HorizonThreadMutex ThreadCreationMutex;\n+#else\n std::mutex ThreadCreationMutex;\n+#endif\n' not in t['patch'] \
            or not module.startswith('#include <cstdlib>') or '+#ifdef FEX_HORIZON\n+// Taken again' not in t['patch']:
        return 'ThreadCreationMutex is not the patch\'s mutex on Horizon, or not FEX\'s elsewhere'
    if 'getenv("WINE_NX_FEX_RECURSIVE_LOCK")' not in module:
        return 'no switch'
    r = t['runtime']
    if '"%.*sno-fex-recursive-lock.txt"' not in r or \
            '        runtime_fex_recursive_lock = !(length > 0 && (size_t)length < sizeof(marker) && ' \
            '!access( marker, F_OK ));\n' not in r:
        return 'no-fex-recursive-lock.txt not read'
    if '        static const char plain_lock[] = "WINE_NX_FEX_RECURSIVE_LOCK=0";\n' not in r or \
            '    if (!runtime_fex_recursive_lock)\n' not in r:
        return 'WINE_NX_FEX_RECURSIVE_LOCK=0 never set'
    if '[INIT] FEX\'s thread mutex taken again (no-fex-recursive-lock.txt turns it off): %s' not in r:
        return 'not said in [INIT]'
    if 'tests/check_fex_thread_mutex.py' not in t['console']:
        return 'not run with the rest'
    return None


texts = {'patch': patch, 'build': build, 'runtime': runtime, 'console': console}
assert static_error(texts) is None, static_error(texts)
for name, (key, old, new) in {
    'not built': ('build', 'fixes="$fixes $horizon_wine/fex/thread-mutex-taken-again.patch"\n', ''),
    'plain mutex on Horizon too': ('patch', '+HorizonThreadMutex ThreadCreationMutex;\n',
                                   '+std::mutex ThreadCreationMutex;\n'),
    'no switch': ('patch', 'getenv("WINE_NX_FEX_RECURSIVE_LOCK")', 'getenv("WINE_NX_FEX_RECURSIVE")'),
    'mark not read': ('runtime', '"%.*sno-fex-recursive-lock.txt"', '"%.*sno-fex-recursive.txt"'),
    'variable never set': ('runtime', '    if (!runtime_fex_recursive_lock)\n', '    if (0)\n'),
    'not said': ('runtime', '[INIT] FEX\'s thread mutex taken again (no-fex-recursive-lock.txt turns it off): %s', '%s'),
    'not run with the rest': ('console', 'tests/check_fex_thread_mutex.py', 'tests/check_fex_thread.py'),
}.items():
    mutated = dict(texts)
    assert mutated[key].count(old) >= 1, name
    mutated[key] = mutated[key].replace(old, new)
    assert static_error(mutated) is not None, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

probe = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <sys/syscall.h>

typedef uint32_t DWORD;
static DWORD GetCurrentThreadId() { return (DWORD)syscall(SYS_gettid); }
static std::atomic<int> notes;
namespace LogMan::Msg {
template<typename... Args> void EFmt(const char*, Args...) { notes++; }
}

#include "mutex.inc"

static HorizonThreadMutex M;
static long shared_count;

static bool within(int ms, void (*fn)()) {
  static std::atomic<bool> done;
  done = false;
  std::thread([fn] { fn(); done = true; }).detach();
  for (int i = 0; i < ms && !done; i++) usleep(1000);
  return done;
}

int main(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "plain")) {
    // FEX's mutex as it was: its holder waits for itself.
    bool returned = within(300, [] { M.lock(); M.lock(); });
    printf("plain: taken again %s\n", returned ? "went on" : "waits");
    fflush(stdout);
    _exit(returned ? 1 : 0);
  }
  // Taken again, as BTCpuResetToConsistentState does inside the notification.
  if (!within(2000, [] { M.lock(); M.lock(); M.unlock(); M.unlock(); })) {
    puts("taken again: waits for itself");
    fflush(stdout);
    _exit(1);
  }
  // Let go whole: another thread gets it.
  if (!within(2000, [] { M.lock(); M.unlock(); })) {
    puts("let go: another thread never gets it");
    fflush(stdout);
    _exit(1);
  }
  if (notes != 1) {
    printf("notes: %d after one time again, 1 wanted\n", notes.load());
    return 1;
  }
  for (int i = 0; i < 15; i++) {
    M.lock();
    M.lock();
    M.unlock();
    M.unlock();
  }
  if (notes != 2) {
    printf("notes: %d after 16 times again, 2 wanted\n", notes.load());
    return 1;
  }
  // Mutual exclusion still: four threads, each taking it twice over.
  std::thread threads[4];
  for (auto& t : threads) {
    t = std::thread([] {
      for (int i = 0; i < 200000; i++) {
        M.lock();
        long v = shared_count;
        if (i % 7 == 0) {
          M.lock();
          v++;
          M.unlock();
          shared_count = v;
        } else {
          shared_count = v + 1;
        }
        M.unlock();
      }
    });
  }
  for (auto& t : threads) t.join();
  if (shared_count != 4 * 200000) {
    printf("four threads: %ld, %d wanted\n", shared_count, 4 * 200000);
    return 1;
  }
  puts("taken again by its holder: goes on, let go whole, exclusive across threads, noted at 1 and 16");
  return 0;
}
'''


def host_run(name, cls):
    tree = work / name
    tree.mkdir()
    (tree / 'mutex.inc').write_text(cls)
    (tree / 'probe.cpp').write_text(probe)
    built = subprocess.run([cxx, '-std=gnu++20', '-O1', '-g', '-Wall', '-Werror', '-pthread',
                            str(tree / 'probe.cpp'), '-o', str(tree / 'probe')], capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'

    def go(args, env):
        try:
            return subprocess.run([str(tree / 'probe'), *args], capture_output=True, text=True, timeout=120,
                                  env=dict(os.environ, **env))
        except subprocess.TimeoutExpired:
            return subprocess.CompletedProcess([], 1, '', 'timed out')
    on = go([], {})
    off = go(['plain'], {'WINE_NX_FEX_RECURSIVE_LOCK': '0'})
    return on, off


if not shutil.which(cxx):
    print(f'no {cxx}: the mutex not run on the host')
else:
    cls = the_class(patch)
    on, off = host_run('original', cls)
    assert on.returncode == 0, on.stdout + on.stderr
    assert off.returncode == 0, 'the switch does not keep the plain mutex:\n' + off.stdout + off.stderr
    print(on.stdout + off.stdout, end='')
    for name, (old, new) in {
        'never taken again': ('    if (Recursive() && Owner.load(std::memory_order_relaxed) == Self) {',
                              '    if (false) {'),
        'switch ignored': ('      Known = !(Switch && !strcmp(Switch, "0"));', '      Known = Switch || 1;'),
        'let go at the first unlock': ('    if (--Depth) {\n      return;\n    }', '    Depth = 0;'),
        'never let go': ('    Owner.store(0, std::memory_order_relaxed);\n    Mutex.unlock();', '    (void)0;'),
        'never noted': ('    if (Times == 1 || Times == 16 || Times == 256 || Times == 4096) {', '    if (false) {'),
        'noted every time': ('    if (Times == 1 || Times == 16 || Times == 256 || Times == 4096) {', '    if (true) {'),
    }.items():
        assert cls.count(old) == 1, name
        on, off = host_run(name.replace(' ', '-'), cls.replace(old, new))
        assert on.returncode != 0 or off.returncode != 0, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')

# 3. The patch where the build puts it.
if not (fex / '.git').exists() or not shutil.which('git'):
    raise SystemExit(f'FAIL: FEX\'s source is not at {fex} (WINE_NX_FEX_DIR): the patch not applied to it')
else:
    clone = work / 'fex'
    subprocess.run(['git', 'clone', '-q', '--shared', '--no-checkout', str(fex), str(clone)], check=True)
    revision = re.search(r'^revision=([0-9a-f]{40})$', build, re.M).group(1)
    subprocess.run(['git', '-C', str(clone), 'checkout', '-q', '--detach', revision], check=True)
    fixes = re.findall(r'\$horizon_wine/fex/([\w-]+)\.patch', build.split('if [ "$fork" = 1 ]', 1)[0])
    assert fixes[-1] == 'thread-mutex-taken-again' or 'thread-mutex-taken-again' in fixes
    for name in ['horizon-2611', *fixes]:
        subprocess.run(['git', '-C', str(clone), 'apply', str(horizon_wine / 'fex' / f'{name}.patch')], check=True)
    module = (clone / 'Source/Windows/WOW64/Module.cpp').read_text()
    assert module.count('HorizonThreadMutex ThreadCreationMutex;') == 1
    # Every place takes it as a lock: scoped_lock or lock()/unlock(), nothing else of std::mutex.
    assert not re.search(r'ThreadCreationMutex\.(try_lock|native_handle)', module)
    print(f'applied after horizon-2611.patch and {len(fixes) - 1} fixes')
print(f'FEX thread mutex check passed; scratch in {work}')
