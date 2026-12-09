#!/usr/bin/env python3
"""FEX's thread state and call-ret stack are never compressed
(fex/thread-state-never-compressed.patch, source/fex_unix.c keep_memory;


FEX allocates both with VirtualAlloc, which reaches horizon_cmem_track as the
program's own memory: the thread state holds State.xmm, where the guest's
xmm0-xmm15 wait whenever translated code leaves the JIT, and the call-ret
stack is read on every guest RET. On the host:
 1. the patch: the thread state is kept where CreateThread allocates it, the
    call-ret stack where it is committed and after every reset (each
    VirtualDontNeed decommits and commits it anew), through
    HorizonKeepMemory and WINE_NX_FEX_KEEP_MEMORY; the fork builds apply it,
    the window build does not;
 2. the unixlib: keep_memory is entry WINE_NX_FEX_KEEP_MEMORY of the table;
    the runtime's query takes version 3 (the DLL repository's FEX, the
    window's) and WINE_NX_FEX_ABI_KEEP_MEMORY, and the patched FEX asks for
    the latter first and calls the entry only when it was taken: a runtime
    from before it would have run past its table;
 3. the real horizon_cmem_track, horizon_cmem_exclude, cmem_mark and
    cmem_mark_locked of horizon.c over a table of mappings, with the flag test
    of cmem_usable: memory VirtualAlloc gave is the program's until FEX keeps
    it, and a reset call-ret stack, tracked again, is kept again.
With WINE_NX_FEX_SOURCE set to a FEX checkout at the build's revision, the
fork's whole patch stack is applied to a shared clone of it and every reset
of a call-ret stack in the tree must be followed by its keep.
Each of a few mutants must fail."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
root = horizon_wine.parent
texts = {
    'patch': (horizon_wine / 'fex/thread-state-never-compressed.patch').read_text(),
    'unixlib': (horizon_wine / 'fex/unixlib.h').read_text(),
    'unix': (horizon_wine / 'source/fex_unix.c').read_text(),
    'build': (horizon_wine / 'tools/build-fex-window.sh').read_text(),
    'horizon': (root / 'dlls/ntdll/unix/horizon.c').read_text(),
}
cc = os.environ.get('CC', 'clang')
work = Path(tempfile.mkdtemp(prefix='fex-state-kept-', dir=os.environ.get('TMPDIR')))
KEEP_RESET = 'HorizonKeepMemory(Thread->CallRetStackBase, FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);'


def function(source, head):
    begin = source.index(head)
    brace = source.index('{', begin)
    depth, stop = 1, brace + 1
    while depth:
        depth += (source[stop] == '{') - (source[stop] == '}')
        stop += 1
    return source[begin:stop]


def hunks(patch, path):
    """One file's diff as (added, after) pairs: each added run of lines with
    the context line just before it."""
    section = patch.split(f'+++ b/{path}\n', 1)[1].split('\ndiff --git', 1)[0]
    runs, before, added = [], None, []
    for line in section.splitlines():
        if line.startswith('+'):
            added.append(line[1:])
            continue
        if added:
            runs.append((before, '\n'.join(added)))
            added = []
        if line.startswith(' '):
            before = line[1:]
    if added:
        runs.append((before, '\n'.join(added)))
    return runs


def keeps_after(runs, context, keep):
    return any(before is not None and context in before and keep in added and '#ifdef FEX_HORIZON' in added
               for before, added in runs)


def patch_error(t):
    patch = t['patch']
    if '\n-' in patch.split('diff --git', 1)[1].replace('\n--- a/', ''):
        return 'the patch takes lines away'
    core = hunks(patch, 'FEXCore/Source/Interface/Core/Core.cpp')
    if not keeps_after(core, 'VirtualName("FEXMem_ThreadState", Thread, sizeof(*Thread));',
                       'FEXCore::Allocator::HorizonKeepMemory(Thread, sizeof(*Thread));'):
        return 'the thread state is not kept where CreateThread allocates it'
    resets = [r for r in core if r[0] and 'VirtualDontNeed(Thread->CallRetStackBase' in r[0] and KEEP_RESET in r[1]]
    if len(resets) != 2:
        return 'a reset of the call-ret stack in Core.cpp is not kept again (%d of 2)' % len(resets)
    jit = hunks(patch, 'FEXCore/Source/Interface/Core/JIT/JIT.cpp')
    if not keeps_after(jit, 'VirtualDontNeed(ThreadState->CallRetStackBase',
                       'HorizonKeepMemory(ThreadState->CallRetStackBase, FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);'):
        return 'the reset of the call-ret stack in the JIT is not kept again'
    callret = hunks(patch, 'Source/Windows/Common/CallRetStack.h')
    if not keeps_after(callret, 'MEM_COMMIT, PAGE_READWRITE);',
                       'FEXCore::Allocator::HorizonKeepMemory(Thread->CallRetStackBase, '
                       'FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);'):
        return 'the call-ret stack is not kept where it is committed'
    if 'void HorizonKeepMemory(const void* Pointer, size_t Size);' not in \
            '\n'.join(a for _, a in hunks(patch, 'FEXCore/include/FEXCore/Utils/Horizon.h')):
        return 'HorizonKeepMemory is not declared'
    runs = hunks(patch, 'Source/Windows/Common/Horizon.cpp')
    body = '\n'.join(a for _, a in runs)
    # The runtime's word first: FEX asks for the version with the entry, and
    # only a runtime that took it is asked to keep.
    asked = [a for b, a in runs if b and 'UnixLib::Init(GetModuleHandleW(L"ntdll.dll"))) return false;' in b]
    if not asked or not re.search(r'  wine_nx_fex_query Keep \{WINE_NX_FEX_ABI_KEEP_MEMORY, sizeof\(Keep\)\};\n'
                                  r'  if \(Call\(WINE_NX_FEX_QUERY, &Keep\) == 0\) \{\n'
                                  r'    KeepMemory = true;\n    return true;\n  \}', asked[0]):
        return 'FEX does not ask whether the runtime has the entry'
    if not any(b and 'std::mutex MappingLock;' in b and 'bool KeepMemory;' in a for b, a in runs):
        return 'FEX has no word of the runtime to keep'
    if not re.search(r'void HorizonKeepMemory\(const void\* Pointer, size_t Size\) \{\n'
                     r'  if \(!KeepMemory \|\| !Pointer \|\| !Size\) return;\n'
                     r'  wine_nx_fex_range Args \{reinterpret_cast<uintptr_t>\(Pointer\), Size\};\n'
                     r'  Call\(WINE_NX_FEX_KEEP_MEMORY, &Args\);\n\}', body):
        return 'HorizonKeepMemory does not ask the runtime'
    # The fork builds (WoW64 and ARM64EC) take it after their own patches; the window's does not.
    build = t['build']
    fork = build.split('if [ "$fork" = 1 ]; then', 1)[1].split('\nelse\n', 1)[0]
    loop_end = fork.index('    done\n')
    if fork.find('patches="$patches $horizon_wine/fex/thread-state-never-compressed.patch"', loop_end) < 0:
        return 'the fork builds do not apply the patch'
    if 'never-compressed' in build.split('\nelse\n    source_dir="${WINE_NX_FEX_WINDOW_DIR', 1)[1].split('\nfi\n', 1)[0] or \
            'never-compressed' in build.split('fixes=', 1)[1].split('if [ "$fork" = 1 ]', 1)[0]:
        return 'the window build applies it'
    # The unixlib: the entry's number is its place in the table.
    number = re.search(r'#define WINE_NX_FEX_KEEP_MEMORY (\d+)\n', t['unixlib'])
    if not number or 'struct wine_nx_fex_range { uint64_t address, size; };' not in t['unixlib']:
        return 'no WINE_NX_FEX_KEEP_MEMORY in unixlib.h'
    table = t['unix'].split('const unixlib_entry_t wine_nx_fex_unix_funcs[] =\n{', 1)[1].split('};', 1)[0]
    entries = [e.strip() for e in table.replace('\n', ' ').split(',') if e.strip()]
    if int(number.group(1)) >= len(entries) or entries[int(number.group(1))] != 'keep_memory':
        return 'keep_memory is not entry WINE_NX_FEX_KEEP_MEMORY of the table'
    if 'C_ASSERT( sizeof(struct wine_nx_fex_range) == 16 );' not in t['unix']:
        return 'the range has no fixed size'
    keep = re.search(r'#define WINE_NX_FEX_ABI_KEEP_MEMORY (\d+)\n', t['unixlib'])
    if not keep or int(keep.group(1)) == 3:
        return 'no version of its own for the entry'
    return None


fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t NTSTATUS;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER 0xc000000d
#define STATUS_NO_MEMORY 0xc0000017
#define STATUS_REVISION_MISMATCH 0xc0000059
static unsigned int attached;
static int wine_nx_fex_exception_attach( void ) { attached++; return 0; }
#define PAGE_OUT_PROGRAM 0x01
#define PAGE_OUT_KEEP    0x02
UNIXLIB
struct horizon_mapping { void *addr; size_t size; unsigned char page_out_flags; };
static struct horizon_mapping maps[8];
static unsigned int map_count;
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;
static int cmem_on = 1;
static unsigned int resident_asked;

static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    struct horizon_mapping *found = NULL;
    unsigned int i;

    for (i = 0; i < map_count; i++)
        if ((char *)maps[i].addr < (char *)addr + size && (char *)addr < (char *)maps[i].addr + maps[i].size &&
            (!found || maps[i].addr < found->addr))
            found = &maps[i];
    return found;
}
static void *wine_nx_window_address( const void *addr ) { return (void *)addr; }
static BOOL mapping_lock_from_wrapper(void) { pthread_mutex_lock( &mapping_mutex ); return TRUE; }
static void page_out_defer_mark( const void *addr, size_t size, unsigned char flag ) { abort(); }
static void page_out_drain_marks_locked(void) {}
static void cmem_unhold_locked( const void *addr, size_t size ) {}
static int horizon_file_pages_resident( const void *addr, size_t size ) { resident_asked++; return 0; }

MARK_LOCKED
MARK
TRACK
EXCLUDE

/* cmem_usable's test of the flags: the only one about who allocated it */
static BOOL flags_usable( const struct horizon_mapping *mapping )
{
USABLE_FLAGS
    return TRUE;
}

KEEP_MEMORY
QUERY

/* The query FEX starts with: the DLL repository's FEX and the window's ask
 * version 3 and must start; ours asks WINE_NX_FEX_ABI_KEEP_MEMORY first. */
static NTSTATUS asked( uint32_t version, uint32_t size )
{
    struct wine_nx_fex_query q = { version, size };
    return query( &q );
}

/* virtual.c: what VirtualAlloc gives is the program's */
static struct horizon_mapping *virtual_alloc( uintptr_t base, size_t size )
{
    struct horizon_mapping *m = &maps[map_count++];

    m->addr = (void *)base;
    m->size = size;
    m->page_out_flags = 0;
    horizon_cmem_track( m->addr, size );
    return m;
}

int main( void )
{
    struct wine_nx_fex_range range;
    struct horizon_mapping *state, *other, *callret;

    assert( asked( 3, 8 ) == STATUS_SUCCESS && attached == 1 );
    assert( asked( WINE_NX_FEX_ABI_KEEP_MEMORY, 8 ) == STATUS_SUCCESS && attached == 2 );
    assert( asked( 2, 8 ) == STATUS_REVISION_MISMATCH && asked( WINE_NX_FEX_ABI_STATS + 1, 8 ) ==
            STATUS_REVISION_MISMATCH && asked( 3, 16 ) == STATUS_REVISION_MISMATCH && attached == 2 );

    /* CreateThread: the thread state, then the program's own block beside it */
    state = virtual_alloc( 0x10000000, 0x14000 );
    other = virtual_alloc( 0x10014000, 0x10000 );
    assert( flags_usable( state ) && flags_usable( other ) );
    range.address = 0x10000000;
    range.size = 0x14000;
    assert( keep_memory( &range ) == STATUS_SUCCESS );
    assert( !flags_usable( state ) );
    assert( flags_usable( other ) );   /* nothing else is kept */
    assert( resident_asked == 1 );     /* what was out comes back */

    /* the call-ret stack, committed, kept; a reset decommits it and commits it
     * again: a new mapping, the program's again until it is kept again */
    callret = virtual_alloc( 0x20001000, 0x80000 );
    range.address = 0x20001000;
    range.size = 0x80000;
    assert( keep_memory( &range ) == STATUS_SUCCESS && !flags_usable( callret ) );
    memset( callret, 0, sizeof(*callret) );
    map_count--;
    callret = virtual_alloc( 0x20001000, 0x80000 );
    assert( flags_usable( callret ) );
    assert( keep_memory( &range ) == STATUS_SUCCESS && !flags_usable( callret ) );
    /* and it stays kept when the program's track comes over it once more */
    horizon_cmem_track( callret->addr, callret->size );
    assert( !flags_usable( callret ) );

    /* nothing, or a range that wraps, is no range */
    range.address = 0;
    assert( keep_memory( &range ) == STATUS_INVALID_PARAMETER );
    range.address = 0x1000;
    range.size = 0;
    assert( keep_memory( &range ) == STATUS_INVALID_PARAMETER );
    range.address = ~(uint64_t)0xfff;
    range.size = 0x2000;
    assert( keep_memory( &range ) == STATUS_INVALID_PARAMETER );
    assert( flags_usable( other ) );
    puts( "fex state kept: the thread state and the call-ret stack, kept from compression, again after a reset" );
    return 0;
}
'''


def host_error(t, name):
    h, u = t['horizon'], t['unix']
    usable = function(h, 'static BOOL cmem_usable(')
    flags = [line for line in usable.splitlines() if 'page_out_flags' in line]
    assert len(flags) == 1, flags
    keep = function(u, 'static NTSTATUS keep_memory(')
    keep = re.sub(r'#ifdef WINE_NX_SWAP_POC\n.*?#else\n(.*?)#endif\n', r'\1', keep, flags=re.S)
    source = fixture.replace('MARK_LOCKED', function(h, 'static void cmem_mark_locked(')) \
        .replace('MARK\n', function(h, 'static void cmem_mark(') + '\n') \
        .replace('TRACK', function(h, '\nvoid horizon_cmem_track(').lstrip()) \
        .replace('EXCLUDE', function(h, '\nvoid horizon_cmem_exclude(').lstrip()) \
        .replace('USABLE_FLAGS', flags[0]).replace('KEEP_MEMORY\n', keep + '\n') \
        .replace('QUERY', function(u, 'static NTSTATUS query(')).replace('UNIXLIB', t['unixlib'])
    tree = work / name
    tree.mkdir()
    (tree / 'kept.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-Wno-unused-function', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-pthread', str(tree / 'kept.c'), '-o', str(tree / 'kept')], capture_output=True, text=True)
    if built.returncode:
        return 'build: ' + built.stderr[-800:]
    ran = subprocess.run([str(tree / 'kept')], capture_output=True, text=True, timeout=60)
    if ran.returncode:
        return 'run: ' + (ran.stdout + ran.stderr)[-800:]
    print(ran.stdout.strip())
    return None


def error(t, name):
    return patch_error(t) or host_error(t, name)


def applied_stack(source):
    """The fork's patches, this one last, applied to a shared clone of a FEX
    checkout: every reset of a call-ret stack in the tree is kept again."""
    clone = work / 'fex'
    subprocess.run(['git', 'clone', '-q', '--shared', '--no-checkout', source, str(clone)], check=True)
    build = texts['build']
    revision = re.search(r'^revision=([0-9a-f]{40})$', build, re.M).group(1)
    subprocess.run(['git', '-C', str(clone), 'checkout', '-q', '--detach', revision], check=True)
    fixes = re.findall(r'\$horizon_wine/fex/([\w-]+)\.patch', build.split('if [ "$fork" = 1 ]', 1)[0])
    fork = build.split('if [ "$fork" = 1 ]; then', 1)[1].split('\nelse\n', 1)[0]
    listed = re.search(r'for patch in ([^;]+); do', fork).group(1).replace('\\\n', ' ').split()
    first = re.search(r'patches="\$horizon_wine/fex/([\w-]+)\.patch \$fixes"', fork).group(1)
    for name in [first, *fixes, *listed, 'thread-state-never-compressed']:
        subprocess.run(['git', '-C', str(clone), 'apply', str(horizon_wine / 'fex' / f'{name}.patch')], check=True)
    resets = 0
    for path in list(clone.glob('FEXCore/Source/**/*.cpp')) + list(clone.glob('FEXCore/Source/**/*.h')) + \
            list(clone.glob('Source/Windows/**/*.cpp')) + list(clone.glob('Source/Windows/**/*.h')):
        lines = path.read_text(errors='replace').splitlines()
        for i, line in enumerate(lines):
            if 'VirtualDontNeed(' in line and 'CallRetStackBase' in line:
                resets += 1
                follow = '\n'.join(lines[i + 1:i + 3])
                assert '#ifdef FEX_HORIZON' in follow and 'HorizonKeepMemory(' in follow, f'{path}:{i + 1}'
    assert resets == 3, resets
    state = (clone / 'FEXCore/Source/Interface/Core/Core.cpp').read_text()
    assert 'FEXCore::Allocator::HorizonKeepMemory(Thread, sizeof(*Thread));' in function(
        state, 'FEXCore::Core::InternalThreadState* ContextImpl::CreateThread(')
    return resets


problem = error(texts, 'original')
if problem:
    sys.exit('FAIL: ' + problem)
if os.environ.get('WINE_NX_FEX_SOURCE'):
    print('fex state kept: the fork stack applies; %d call-ret resets, each kept again'
          % applied_stack(os.environ['WINE_NX_FEX_SOURCE']))

mutants = {
    'thread state not kept': ('patch', '+#ifdef FEX_HORIZON\n+  FEXCore::Allocator::HorizonKeepMemory(Thread, sizeof(*Thread));\n+#endif\n', ''),
    'ClearCodeCache reset not kept': ('patch', '   Allocator::VirtualDontNeed(Thread->CallRetStackBase, '
                                      'FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);\n+#ifdef FEX_HORIZON\n'
                                      '+  Allocator::HorizonKeepMemory(Thread->CallRetStackBase, '
                                      'FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);\n+#endif\n',
                                      '   Allocator::VirtualDontNeed(Thread->CallRetStackBase, '
                                      'FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);\n'),
    'JIT reset not kept': ('patch', '+    Allocator::HorizonKeepMemory(ThreadState->CallRetStackBase', '+    (void)(ThreadState->CallRetStackBase'),
    'call-ret commit not kept': ('patch', '+  FEXCore::Allocator::HorizonKeepMemory(Thread->CallRetStackBase, '
                                 'FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);\n',
                                 '+  (void)Thread->CallRetStackBase;\n'),
    'keep asks the wrong entry': ('patch', 'Call(WINE_NX_FEX_KEEP_MEMORY, &Args);', 'Call(WINE_NX_FEX_PROTECT_CODE, &Args);'),
    'not in the fork builds': ('build', '    patches="$patches $horizon_wine/fex/thread-state-never-compressed.patch"\n', ''),
    'keep_memory not in the table': ('unix', 'protect_code,\n    keep_memory, ', 'protect_code,\n    '),
    'keep_memory marks the program\'s': ('unix', '    horizon_cmem_exclude( (const void *)(uintptr_t)p->address, p->size );\n#endif',
                                         '    horizon_cmem_track( (const void *)(uintptr_t)p->address, p->size );\n#endif'),
    'keep_memory takes a wrapping range': ('unix', ' || p->address + p->size < p->address)', ')'),
    'entry number off the table': ('unixlib', '#define WINE_NX_FEX_KEEP_MEMORY 16\n', '#define WINE_NX_FEX_KEEP_MEMORY 17\n'),
    'exclude marks nothing': ('horizon', '    cmem_mark( addr, size, PAGE_OUT_KEEP );\n', ''),
    # M1: a FEX newer than the runtime
    'the DLL repository\'s FEX refused': ('unix', '(p->version != WINE_NX_FEX_ABI_VERSION && ', '('),
    'the entry never granted': ('unix', ' && p->version != WINE_NX_FEX_ABI_KEEP_MEMORY &&\n', ' &&\n'),
    'the version bumped for the entry': ('unixlib', '#define WINE_NX_FEX_ABI_VERSION 3\n', '#define WINE_NX_FEX_ABI_VERSION 4\n'),
    'FEX keeps without the runtime\'s word': ('patch', '+  if (!KeepMemory || !Pointer || !Size) return;', '+  if (!Pointer || !Size) return;'),
    'FEX asks the old version for the entry': ('patch', '+  wine_nx_fex_query Keep {WINE_NX_FEX_ABI_KEEP_MEMORY, sizeof(Keep)};',
                                               '+  wine_nx_fex_query Keep {WINE_NX_FEX_ABI_VERSION, sizeof(Keep)};'),
    'FEX takes a refusal for the entry': ('patch', '+  if (Call(WINE_NX_FEX_QUERY, &Keep) == 0) {', '+  if (Call(WINE_NX_FEX_QUERY, &Keep) != 0) {'),
}
caught = 0
for i, (name, (key, old, new)) in enumerate(mutants.items()):
    assert texts[key].count(old) == 1, (name, texts[key].count(old))
    mutated = dict(texts)
    mutated[key] = texts[key].replace(old, new)
    why = error(mutated, f'mutant{i}')
    if why is None:
        sys.exit('FAIL: mutant survived: ' + name)
    if why.startswith('build:'):
        sys.exit(f'FAIL: mutant "{name}" does not build: {why}')
    print(f'caught: {name} -- {why.strip().splitlines()[-1][:140]}')
    caught += 1
print('PASS fex state kept (%d mutants caught)' % caught)
