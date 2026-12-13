"""Exception slots (horizon-wine/source/fex_exceptions.c): every thread made
through threadCreate gets a dump and a stack of its own for its faults -- the
SD swap's build did this first; since then every build does. A
thread made when all slots are taken still starts, without one, and is
counted. FEX's thread init takes a slot the creation gave as it is, and says
so (wine_nx_fex_exception_slot_kind). Built with and without the SD swap,
with mutants that must fail."""
from pathlib import Path
import os
import subprocess
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
source = (horizon_wine / 'source/fex_exceptions.c').read_text().replace(
    '__asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );', 'tls = (uintptr_t)pthread_self();').replace(
    '#include "fex_window_tally.h"\n', (horizon_wine / 'source/fex_window_tally.h').read_text())
cmake = (horizon_wine / 'CMakeLists.txt').read_text()
tests = r'''
#include <assert.h>
#include <stdio.h>
static int fail_create;
int threadTlsAlloc(void (*destroy)(void *))
{
    pthread_key_t key;
    return pthread_key_create(&key, destroy) ? -1 : (int)key;
}
void *threadTlsGet(int key) { return pthread_getspecific(key); }
void threadTlsSet(int key, void *value) { assert(!pthread_setspecific(key, value)); }
void wine_nx_runtime_trace(const char *message) { (void)message; }
unsigned int wine_nx_thread_self_tid(void) { return 0; }
Result __real_threadCreate(Thread *t, ThreadFunc entry, void *arg, void *stack, size_t size, int priority, int core)
{
    (void)stack; (void)size; (void)priority; (void)core;
    if (fail_create) return 1;
    *t = (Thread){.entry = entry, .arg = arg};
    return 0;
}
Result __real_threadClose(Thread *t) { return t->started ? pthread_join(t->native, NULL) : 0; }
static void *run(void *arg)
{
    Thread *t = arg;
    t->entry(t->arg);
    return NULL;
}
static void entry(void *arg)
{
    struct fex_exception_slot *slot = get_slot();
    (void)arg;
    assert(slot && slot->tls == (uintptr_t)pthread_self());
    assert(slot->dump && slot->stack_top);
    /* A thread of the runtime's own until FEX takes it. */
    assert(wine_nx_fex_exception_slot_kind() == 1);
    assert(!wine_nx_fex_exception_attach() && get_slot() == slot);
    assert(wine_nx_fex_exception_slot_kind() == 2);
    wine_nx_fex_exception_detach();
#ifdef WINE_NX_SWAP_POC
    assert(get_slot() == slot && slot->tls);
#else
    assert(!get_slot() && !slot->tls && wine_nx_fex_exception_slot_kind() == 0);
#endif
}
static void unslotted(void *arg)
{
    (void)arg;
    assert(!get_slot() && wine_nx_fex_exception_slot_kind() == 0);
}
static void empty(void)
{
    unsigned int i;
    assert(!exception_threads);
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
        assert(!wine_nx_fex_exception_slots[i].tls && !wine_nx_fex_exception_slots[i].dump);
}
int main(void)
{
    Thread threads[FEX_EXCEPTION_SLOTS + 1];
    unsigned int i, n;
    fail_create = 1;
    assert(__wrap_threadCreate(&threads[0], entry, NULL, NULL, 16384, 0, 0));
    fail_create = 0;
    empty();
    assert(!wine_nx_threads_without_slot);
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
        assert(!__wrap_threadCreate(&threads[i], entry, NULL, NULL, 16384, 0, 0));
    /* All slots taken: the thread starts without one, as before. */
    assert(!__wrap_threadCreate(&threads[i], unslotted, NULL, NULL, 16384, 0, 0));
    assert(wine_nx_threads_without_slot == 1 && threads[i].entry == unslotted);
    threads[i].started = 1;
    assert(!pthread_create(&threads[i].native, NULL, run, &threads[i]));
    assert(!__wrap_threadClose(&threads[i]));
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++) assert(!__wrap_threadClose(&threads[i]));
    empty();
    for (n = 0; n < 128; n++)
    {
        for (i = 0; i < 4; i++)
        {
            assert(!__wrap_threadCreate(&threads[i], entry, NULL, NULL, 16384, 0, 0));
            threads[i].started = 1;
            assert(!pthread_create(&threads[i].native, NULL, run, &threads[i]));
        }
        for (i = 0; i < 4; i++) assert(!__wrap_threadClose(&threads[i]));
        empty();
    }
    puts("exception slots: creation failure, slot exhaustion (a thread without one), unstarted cleanup, "
         "the kind FEX sees and 512 thread lifetimes passed");
}
'''


def build_and_run(name, text, poc):
    with tempfile.TemporaryDirectory(prefix='autorun-swap-threads-') as directory:
        unit = Path(directory) / 'threads.c'
        binary = Path(directory) / 'threads'
        unit.write_text(text + tests)
        built = subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-pthread'] +
                               (['-DWINE_NX_SWAP_POC'] if poc else []) +
                               ['-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                                '-fno-sanitize-recover=undefined', '-I' + str(horizon_wine / 'tests/swap_threads'),
                                str(unit), '-o', str(binary)], capture_output=True, text=True)
        if built.returncode:
            return built
        return subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)


for poc in (True, False):
    result = build_and_run('real', source, poc)
    print(result.stdout, end='')
    assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    # the SD swap's earlier choice: no slot, no thread
    'no slot fails the thread': ('        __atomic_add_fetch( &wine_nx_threads_without_slot, 1, __ATOMIC_RELAXED );\n'
                                 '        return __real_threadCreate( thread, entry, arg, stack, size, priority, core );\n    }\n    start->thread',
                                 '        return MAKERESULT( Module_Libnx, LibnxError_OutOfMemory );\n    }\n    start->thread'),
    'FEX takes the slot unmarked': ('    if ((slot = get_slot()))\n    {\n        __atomic_store_n( &slot_from_fex[slot - wine_nx_fex_exception_slots], 1, __ATOMIC_RELAXED );',
                                    '    if ((slot = get_slot()))\n    {'),
    'the creation\'s slot called FEX\'s': ('        __atomic_store_n( &slot_from_fex[i], 0, __ATOMIC_RELAXED );\n        __atomic_store_n( &slot->tls, UINTPTR_MAX',
                                         '        __atomic_store_n( &slot_from_fex[i], 1, __ATOMIC_RELAXED );\n        __atomic_store_n( &slot->tls, UINTPTR_MAX'),
    'no slot at creation': ('    rc = __real_threadCreate( thread, exception_thread_entry, start, stack, size, priority, core );',
                            '    rc = __real_threadCreate( thread, entry, arg, stack, size, priority, core );'),
}
for name, (old, new) in mutants.items():
    assert source.count(old) == 1, name
    result = build_and_run(name, source.replace(old, new), False)
    assert result.returncode != 0, 'mutant survived: ' + name
    print('mutant fails as it should: ' + name)

# Every FEX build wraps threadCreate and threadClose: the SD swap in its list,
# every other build beside file pages' wrappers.
fex = cmake[cmake.index('if(WINE_NX_FEX)\n    target_sources(wine-nx-runtime PRIVATE source/fex_jit.c'):]
assert 'source/fex_exceptions.c' in fex[:fex.index('endif()')]
others = cmake[cmake.index('target_sources(wine-nx-runtime PRIVATE source/file_pages_native.c)'):]
others = others[:others.index('# File pages read back on an FS session of their own')]
assert 'if(WINE_NX_FEX)\n        target_link_options(wine-nx-runtime PRIVATE -Wl,--wrap=threadCreate -Wl,--wrap=threadClose)' in others
assert '#ifdef WINE_NX_SWAP_POC\nstruct exception_thread' not in source, 'the creation wrapper is the SD swap\'s only'
print('exception slots wired: every FEX build wraps threadCreate and threadClose')
