#!/usr/bin/env python3
"""Exercise runtime thread placement with mocked kernel permissions."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / "horizon-wine/source/thread_profile.c").read_text()


def definition(name, structure=False):
    pattern = r"^struct " + name + r"\s*\{" if structure else r"^(?:static )?(?:int|void|Result) " + name + r"\([^;{]*\)\s*\{"
    match = re.search(pattern, source, re.M)
    assert match, name
    pos, depth = match.end(), 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[match.start():pos] + (";\n" if structure else "\n")


fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include "thread_profile.h"
#include "horizon_sync_lock.h"
typedef uint64_t u64;
typedef uint32_t u32, Handle, Result;
typedef int32_t s32;
#define NX_PROF_MAX_THREADS 4
#define NX_PROF_LINE 1000
#define CUR_PROCESS_HANDLE 0
#define InfoType_CoreMask 0
#define InfoType_PriorityMask 1
#define R_SUCCEEDED(r) (!(r))
#define R_FAILED(r) (!!(r))
#define CUR_THREAD_HANDLE 10
static u64 allowed_cores = 7, priorities = ~(UINT64_C(1) << 63), current_mask = 2;
static s32 current_core = 1, current_priority = 59;
static int fail_info, fail_core, fail_priority, calls, followed;
static u64 tick;
static char log_line[160];
static int svcGetInfo(u64 *out, int type, Handle process, int subtype) {
    (void)process; (void)subtype;
    *out = type == InfoType_CoreMask ? allowed_cores : priorities;
    return fail_info;
}
static int svcGetThreadCoreMask(s32 *core, u64 *mask, Handle handle) {
    assert(handle == 10); *core = current_core; *mask = current_mask; return 0;
}
static int svcGetThreadPriority(s32 *priority, Handle handle) {
    assert(handle == 10); *priority = current_priority; return 0;
}
Result __wrap_svcSetThreadCoreMask(Handle handle, s32 core, u32 mask);
#define svcSetThreadCoreMask __wrap_svcSetThreadCoreMask
Result __real_svcSetThreadCoreMask(Handle handle, s32 core, u32 mask) {
    assert(handle == 10); calls++;
    if (fail_core || !mask || (mask & ~allowed_cores)) return 1;
    assert(core == -1 || (mask & (1u << core))); current_core = core; current_mask = mask; return 0;
}
static int svcSetThreadPriority(Handle handle, s32 priority) {
    assert(handle == 10); calls++;
    if (fail_priority || !(priorities & (UINT64_C(1) << priority))) return 1;
    current_priority = priority; return 0;
}
static void wine_nx_runtime_trace(const char *line) { snprintf(log_line, sizeof(log_line), "%s", line); }
static Handle threadGetCurHandle(void) { return 10; }
static uint64_t thread_ticks(Handle handle) { assert(handle == 10); return tick; }
static u64 armGetSystemTick(void) { return tick += 100; }
static int appendf(char *line, int len, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line + len, NX_PROF_LINE - len, format, args);
    va_end(args);
    assert(n >= 0 && n < NX_PROF_LINE - len);
    return len + n;
}
void horizon_follow_thread_cores(void *teb, unsigned mask) __attribute__((weak));
void horizon_follow_thread_cores(void *teb, unsigned mask) { assert(teb == (void *)123); followed = mask; }
'''
globals_ = r'''
static struct nx_prof_thread registry[NX_PROF_MAX_THREADS];
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static int four_cores_enabled;
int wine_nx_balance_enabled = 1;
static __thread int affinity_fixed;
/* affinity-all-cores-free (horizon.c), weak as thread_profile.c has it. */
int wine_nx_affinity_all_cores_free __attribute__((weak)) = 1;
static unsigned int affinity_all_cores;
/* Thread spreading runs in tests/check_core_spread.py. */
static int spread_enabled = 1;
static int main_registered;
static void spread_measure(void) {}
static void spread_round_locked(const unsigned int *loads, char *line, size_t size) {
    (void)loads; (void)size; line[0] = 0;
}
/* Shared cores run in tests/check_core_place.py: off here, the balancer's. */
static unsigned int place_shared_mask;
static void place_round_locked(const unsigned int *loads, char *line, char *own, char *opening, size_t size) {
    (void)loads; (void)size; line[0] = own[0] = opening[0] = 0;
}
'''
test = r'''
int main(void) {
    assert(!wine_nx_four_cores_available());
    allowed_cores = 15;
    assert(!wine_nx_four_cores_available());
    priorities = UINT64_MAX;
    assert(wine_nx_four_cores_available());
    assert(!svcSetThreadCoreMask(10, -1, 15));
    assert(current_mask == 7);
    assert(svcSetThreadCoreMask(10, 3, 8));
    assert(current_mask == 7);
    assert(!svcSetThreadCoreMask(10, 1, 2));
    calls = 0;
    fail_info = 1; assert(!wine_nx_four_cores_available()); fail_info = 0;
    assert(nx_thread_graphics_worker("dxvk-cs"));
    assert(nx_thread_graphics_worker("wined3d_cs"));
    assert(nx_thread_graphics_worker("vkd3d_queue"));
    assert(!nx_thread_graphics_worker("dxvk-submit"));
    assert(!nx_thread_graphics_worker("game-render-thread"));
    assert(nx_thread_shader_worker("dxvk-shader"));
    assert(nx_thread_shader_worker("dxvk-shader-h"));
    assert(nx_thread_shader_worker("dxvk-shader-n"));
    assert(nx_thread_shader_worker("dxvk-shader-l"));
    assert(!nx_thread_shader_worker("dxvk-submit"));
    assert(!nx_thread_shader_worker("dxvk-cache"));
    assert(!nx_thread_shader_worker("dxvk-shader-helper"));
    registry[0] = (struct nx_prof_thread){.handle = 10, .tid = 4, .kind = 'w', .teb = 123};
    wine_nx_thread_configure_cores(0);
    wine_nx_thread_set_name(4, "dxvk-cs");
    assert(!calls && !registry[0].helper);
    wine_nx_thread_configure_cores(1);
    registry[0].fixed = 1;
    wine_nx_thread_set_name(4, "dxvk-cs");
    assert(!calls); registry[0].fixed = 0;
    fail_core = 1;
    wine_nx_thread_set_name(4, "dxvk-cs");
    assert(!registry[0].helper && current_mask == 2 && current_priority == 59);
    fail_core = 0; fail_priority = 1;
    wine_nx_thread_set_name(4, "dxvk-cs");
    assert(!registry[0].helper && current_mask == 2 && current_priority == 59);
    fail_priority = 0;
    wine_nx_thread_set_name(4, "dxvk-cs");
    assert(registry[0].helper && current_mask == 8 && current_priority == 63);
    assert(registry[0].app_mask == 2 && registry[0].app_priority == 59);
    int previous = calls;
    wine_nx_thread_set_name(4, "dxvk-cs");
    assert(calls == previous);
    wine_nx_thread_set_name(4, "ordinary-worker");
    assert(!registry[0].helper && current_mask == 2 && current_priority == 59);
    wine_nx_thread_set_name(4, "dxvk-cs");
    fail_core = 1;
    wine_nx_thread_set_affinity(4, 4);
    assert(registry[0].helper && current_mask == 8 && current_priority == 63);
    fail_core = 0;
    wine_nx_thread_set_affinity(4, 4);
    assert(!registry[0].helper && registry[0].fixed && current_mask == 4 && current_priority == 59);
    assert(followed == 4);
    /* All the process's cores (7 of 15) asked for (PhysX 2.x's threads, a
     * main thread put back after timing on core 0): no pin, and this one,
     * pinned to core 2 a moment ago, is the placement's again. */
    previous = calls;
    wine_nx_thread_set_affinity(4, 7);
    assert(!registry[0].fixed && calls == previous && current_mask == 4 && affinity_all_cores == 1);
    /* Some of them is the program's choice still. */
    wine_nx_thread_set_affinity(4, 6);
    assert(registry[0].fixed && current_mask == 6 && current_core == 1 && affinity_all_cores == 1);
    /* Off: pinned there at core 0, as before, and counted. */
    wine_nx_affinity_all_cores_free = 0;
    wine_nx_thread_set_affinity(4, 7);
    assert(registry[0].fixed && current_mask == 7 && current_core == 0 && affinity_all_cores == 2);
    wine_nx_affinity_all_cores_free = 1;
    registry[0].fixed = 0;
    wine_nx_thread_set_affinity(4, 7);
    assert(!registry[0].fixed && current_mask == 7 && affinity_all_cores == 3);
    wine_nx_thread_set_affinity(4, 4);
    assert(registry[0].fixed && current_mask == 4 && followed == 4);
    previous = calls;
    wine_nx_thread_set_name(4, "dxvk-cs");
    wine_nx_thread_set_name(999, "dxvk-cs");
    wine_nx_thread_set_affinity(4, 8);
    assert(calls == previous);
    registry[0].parked = 1;
    wine_nx_thread_register('c', 0, NULL);
    assert(registry[0].helper && !registry[0].fixed && !registry[0].parked);
    assert(!strcmp(registry[0].name, "compositor") && current_mask == 8 && current_priority == 63);
    current_core = 1; current_mask = 2; current_priority = 59;
    wine_nx_thread_register('w', 5, (void *)123);
    assert(!registry[0].helper && !registry[0].name[0] && registry[0].tid == 5);
    assert(current_mask == 2 && current_priority == 59);
    wine_nx_thread_configure_cores(0);
    wine_nx_thread_set_name(5, "dxvk-shader-h");
    assert(registry[0].migratable && !registry[0].helper);
    assert(current_mask == 7 && current_core == -1 && current_priority == 59 && followed == 7);
    previous = calls;
    wine_nx_thread_set_name(5, "dxvk-shader-l");
    assert(calls == previous && registry[0].app_mask == 2);
    wine_nx_thread_balance();
    wine_nx_thread_balance();
    assert(calls == previous && current_mask == 7);
    wine_nx_thread_set_name(5, "ordinary-worker");
    assert(!registry[0].migratable && current_mask == 2 && current_priority == 59 && followed == 2);
    fail_info = 1;
    wine_nx_thread_set_name(5, "dxvk-shader-h");
    assert(!registry[0].migratable && current_mask == 2);
    fail_info = 0; fail_core = 1;
    wine_nx_thread_set_name(5, "dxvk-shader-h");
    assert(!registry[0].migratable && current_mask == 2 && current_priority == 59);
    fail_core = 0;
    wine_nx_thread_set_name(5, "dxvk-shader-h");
    wine_nx_thread_set_affinity(5, 4);
    assert(!registry[0].migratable && registry[0].fixed && current_mask == 4 && followed == 4);
    previous = calls;
    wine_nx_thread_set_name(5, "dxvk-shader-l");
    assert(calls == previous && current_mask == 4);
    registry[0].fixed = 0;
    allowed_cores = 5;
    /* With cores 0 and 2 only, those two are all of them. */
    wine_nx_thread_set_affinity(5, 5);
    assert(!registry[0].fixed && current_mask == 4 && affinity_all_cores == 4);
    wine_nx_thread_set_name(5, "dxvk-shader-h");
    assert(current_mask == 5 && registry[0].migratable && current_priority == 59);
    assert(!svcSetThreadCoreMask(10, 2, 4));
    wine_nx_thread_affinity_fixed();
    assert(registry[0].fixed && !registry[0].migratable && affinity_fixed);
    previous = calls;
    wine_nx_thread_set_name(5, "dxvk-shader-n");
    assert(calls == previous && current_mask == 4);
    puts("Core affinity: graphics offload, shader migration, balancing, rollback and explicit affinity passed");
}
'''
def run(source_text, tmp, extra=()):
    global source
    source = source_text
    functions = "".join(definition(name) for name in (
        "__wrap_svcSetThreadCoreMask",
        "wine_nx_four_cores_available", "wine_nx_thread_configure_cores", "offload_claimed_locked",
        "offload_thread_locked", "restore_claimed_locked", "restore_thread_locked", "migrate_shader_locked",
        "wine_nx_thread_set_name", "wine_nx_thread_set_affinity",
        "wine_nx_thread_register", "wine_nx_thread_affinity_fixed", "wine_nx_thread_balance"))
    c, exe = Path(tmp) / "test.c", Path(tmp) / "test"
    # The structure's shader affinity (5a75cfb6) is an enum the test must carry too.
    affinity = re.search(r"^enum nx_shader_affinity\s*\{.*?^\};\n", source, re.M | re.S)
    assert affinity, "enum nx_shader_affinity"
    # Registering a thread also gives it its stop word (1e42dbec, SuspendThread).
    stop = "static __thread volatile int *wine_nx_stop_word;\nstatic __thread struct nx_prof_thread *self_thread;\n"
    # And its count of system calls for [THREADS] sc= (check_thread_cores.py).
    stop += "static __thread unsigned int *wine_nx_thread_syscalls;\n"
    # And notes its native stack for [MEMUSE] (check_memuse.py).
    stop += "static size_t nx_thread_own_stack(void) { return 1 << 20; }\n"
    c.write_text(fixture + affinity.group(0) + definition("nx_prof_thread", True) + stop + globals_ + functions + test)
    subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-pthread", "-fsanitize=address,undefined", *extra,
                    "-I" + str(root / "horizon-wine/source"), "-I" + str(root / "dlls/ntdll/unix"), str(c),
                    "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], timeout=15, capture_output=True, text=True).returncode


original = source
with tempfile.TemporaryDirectory(prefix="wine-nx-cores-") as tmp:
    assert run(original, tmp) == 0, "core affinity test fails"
print("Core affinity: graphics offload, shader migration, balancing, rollback and explicit affinity passed")
# affinity-all-cores-free: each mutant must fail.
mutants = {
    "all cores pinned as before": ("        if (whole) thread->fixed = 0;\n        else if",
                                   "        if (0) thread->fixed = 0;\n        else if"),
    "any overlap taken for all": ("mask == (allowed & 7);", "(mask & allowed) != 0;"),
    "the switch ignored": ("all && &wine_nx_affinity_all_cores_free && wine_nx_affinity_all_cores_free;", "all;"),
    "not counted": ("        if (all) __atomic_fetch_add( &affinity_all_cores, 1, __ATOMIC_RELAXED );\n", ""),
}
for name, (old, new) in mutants.items():
    assert original.count(old) == 1, name
    with tempfile.TemporaryDirectory(prefix="wine-nx-cores-") as tmp:
        # A mutant may leave a variable unused: a warning, not the failure it must show.
        assert run(original.replace(old, new), tmp, ("-Wno-unused-but-set-variable",)) != 0, \
            f"mutant survived: {name}"
    print(f"mutant fails as it should: {name}")
