#!/usr/bin/env python3
"""Our FEX-2611.1 builds keep two things of FEX-2609
below:
 1. no clang preserve_all: tools/build-fex-window.sh, whose one cmake call
    builds all three modules (window, fork WoW64, ARM64EC), sets
    HAS_CLANG_PRESERVE_ALL=FALSE, so FEX's check_cxx_source_compiles is
    skipped, the JIT spills the guest's registers around its helpers
    (SupportsPreserveAllABI = 0) and the modules keep asynchronous unwind
    tables, as FEX-2609 under MinGW;
 2. no 3DNow! in CPUID: fex/horizon-2611.patch sets Supports3DNow to false
    under FEX_HORIZON in FetchHostFeatures, where FEX-2609 did under _WIN32,
    and both patch lists start with that patch.
With WINE_NX_FEX_SOURCE set to a FEX checkout at the build's revision, the
patch is applied to a shared clone of it: FetchHostFeatures, as FEX_HORIZON
sees it, ends with 3DNow! off before the config's overrides, and FEX's CMake
still gates preserve_all and the unwind tables on that one variable. With
WINE_NX_FEX_BUILD_DIRS (colon-separated build folders of the script), each
cache holds the variable FALSE and no object is built with preserve_all or
without unwind tables. Each of a few mutants must fail."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
texts = {
    'build': (horizon_wine / 'tools/build-fex-window.sh').read_text(),
    'patch': (horizon_wine / 'fex/horizon-2611.patch').read_text(),
}
FLAG = '-DHAS_CLANG_PRESERVE_ALL=FALSE'
HOST_FEATURES = 'Source/Common/HostFeatures.cpp'


def cmake_calls(build):
    """Each cmake configure call of the script, its continued lines joined."""
    calls = []
    lines = build.splitlines()
    for i, line in enumerate(lines):
        if line.startswith('cmake -S '):
            call = [line]
            while call[-1].endswith('\\'):
                i += 1
                call.append(lines[i])
            calls.append('\n'.join(call))
    return calls


def section(patch, path):
    if f'+++ b/{path}\n' not in patch:
        return None
    return patch.split(f'+++ b/{path}\n', 1)[1].split('\ndiff --git', 1)[0]


def resolve_horizon(source):
    """The lines FEX_HORIZON compiles: #ifdef/#ifndef FEX_HORIZON blocks
    resolved, other conditionals kept as they are."""
    out, stack = [], []
    for line in source.splitlines():
        s = line.strip()
        if s.startswith('#if'):
            if s in ('#ifdef FEX_HORIZON', '#ifndef FEX_HORIZON'):
                stack.append(['h', s == '#ifdef FEX_HORIZON'])
                continue
            stack.append(['o', True])
        elif s.startswith('#else') and stack and stack[-1][0] == 'h':
            stack[-1][1] = not stack[-1][1]
            continue
        elif s.startswith('#endif') and stack:
            if stack.pop()[0] == 'h':
                continue
        if all(on for kind, on in stack if kind == 'h'):
            out.append(line)
    return '\n'.join(out)


def static_error(t):
    calls = cmake_calls(t['build'])
    if len(calls) != 1:
        return 'the build script has %d cmake calls, not one for all three modules' % len(calls)
    if not re.search(r'^    ' + re.escape(FLAG) + r' \\$', calls[0], re.M):
        return 'the cmake call does not set HAS_CLANG_PRESERVE_ALL=FALSE'
    if len(re.findall(r'-DHAS_CLANG_PRESERVE_ALL=', t['build'])) != 1:
        return 'HAS_CLANG_PRESERVE_ALL is set more than once'
    # Both lists start with horizon-2611.patch (the fork's also serves ARM64EC).
    lists = re.findall(r'^ +patches="\$horizon_wine/fex/([\w-]+)\.patch ', t['build'], re.M)
    if lists != ['horizon-2611', 'horizon-2611']:
        return 'the patch lists do not both start with horizon-2611.patch: %s' % lists
    hunk = section(t['patch'], HOST_FEATURES)
    if hunk is None:
        return 'horizon-2611.patch does not change HostFeatures.cpp'
    if '\n-' in '\n' + hunk:
        return 'the HostFeatures.cpp hunk takes lines away'
    new = '\n'.join(line[1:] for line in hunk.splitlines() if line[:1] in '+ ')
    kept = resolve_horizon(new)
    if 'HostFeatures.Supports3DNow = false;' not in kept or 'Supports3DNow = true' in kept:
        return 'under FEX_HORIZON 3DNow! is not kept out of CPUID'
    if 'Supports3DNow = false' in resolve_horizon(new.replace('#ifdef FEX_HORIZON', '#ifndef FEX_HORIZON')):
        return 'without FEX_HORIZON 3DNow! is changed as well'
    return None


def tree_error(source):
    work = Path(tempfile.mkdtemp(prefix='fex-build-options-', dir=os.environ.get('TMPDIR')))
    clone = work / 'fex'
    subprocess.run(['git', 'clone', '-q', '--shared', '--no-checkout', source, str(clone)], check=True)
    revision = re.search(r'^revision=([0-9a-f]{40})$', texts['build'], re.M).group(1)
    subprocess.run(['git', '-C', str(clone), 'checkout', '-q', '--detach', revision], check=True)
    subprocess.run(['git', '-C', str(clone), 'apply', str(horizon_wine / 'fex/horizon-2611.patch')], check=True)
    features = (clone / HOST_FEATURES).read_text()
    begin = features.index('\nvoid FetchHostFeatures(')
    body = resolve_horizon(features[begin:features.index('\n}\n', begin)])
    sets = re.findall(r'HostFeatures\.Supports3DNow = (\w+);', body)
    override = body.index('OverrideFeatures(&HostFeatures')
    if sets != ['false'] or body.index('Supports3DNow = false') > override:
        return 'FetchHostFeatures sets 3DNow! %s, not false before the overrides' % sets
    cmake = (clone / 'CMakeLists.txt').read_text()
    core = (clone / 'FEXCore/Source/CMakeLists.txt').read_text()
    if 'HAS_CLANG_PRESERVE_ALL)\n' not in cmake.split('check_cxx_source_compiles(', 2)[1]:
        return "FEX's preserve_all check no longer sets HAS_CLANG_PRESERVE_ALL"
    gate = cmake.split('if (HAS_CLANG_PRESERVE_ALL)\n', 1)
    if len(gate) != 2 or '-fno-asynchronous-unwind-tables' not in gate[1].split('\nendif()\n', 1)[0] + '\nendif()':
        return 'the unwind tables are no longer dropped only under HAS_CLANG_PRESERVE_ALL'
    if cmake.count('-fno-asynchronous-unwind-tables') != 1 or 'ARCHITECTURE_arm64 AND HAS_CLANG_PRESERVE_ALL)' not in cmake \
            or 'ARCHITECTURE_arm64 AND HAS_CLANG_PRESERVE_ALL)' not in core:
        return 'preserve_all is gated on something else now'
    return None


def built_error(build):
    cache = (build / 'CMakeCache.txt').read_text()
    if not re.search(r'^HAS_CLANG_PRESERVE_ALL(:\w+)?=FALSE$', cache, re.M):
        return f'{build}: HAS_CLANG_PRESERVE_ALL is not FALSE in the cache'
    ninja = (build / 'build.ninja').read_text()
    if '-fno-asynchronous-unwind-tables' in ninja or 'PRESERVE_ALL_ATTR=1' in ninja:
        return f'{build}: built with preserve_all or without unwind tables'
    if '-DFEX_HAS_PRESERVE_ALL_ATTR=0' not in ninja or '-DFEXCORE_HAS_PRESERVE_ALL_ATTR=0' not in ninja:
        return f'{build}: the preserve_all definitions are missing'
    return None


problem = static_error(texts)
if problem:
    sys.exit('FAIL: ' + problem)
print('fex build options: one cmake call without preserve_all; 3DNow! off under FEX_HORIZON')
if os.environ.get('WINE_NX_FEX_SOURCE'):
    problem = tree_error(os.environ['WINE_NX_FEX_SOURCE'])
    if problem:
        sys.exit('FAIL: ' + problem)
    print('fex build options: the patch applies; FetchHostFeatures and the CMake gate as assumed')
for folder in filter(None, os.environ.get('WINE_NX_FEX_BUILD_DIRS', '').split(':')):
    problem = built_error(Path(folder))
    if problem:
        sys.exit('FAIL: ' + problem)
    print(f'fex build options: {folder} configured without preserve_all, with unwind tables')

mutants = {
    'flag dropped': ('build', '    ' + FLAG + ' \\\n', ''),
    'flag turned on': ('build', FLAG, '-DHAS_CLANG_PRESERVE_ALL=TRUE'),
    'a second cmake call without it': ('build', 'cmake --build "$build"',
                                       'cmake -S "$source_dir" -B "$build.2" -G Ninja\ncmake --build "$build"'),
    'window list without the patch': ('build', 'patches="$horizon_wine/fex/horizon-2611.patch $horizon_wine/fex/alias-window.patch',
                                      'patches="$horizon_wine/fex/alias-window.patch'),
    '3DNow! on again': ('patch', '+  HostFeatures.Supports3DNow = false;\n', '+  HostFeatures.Supports3DNow = true;\n'),
    '3DNow! off outside Horizon only': ('patch', '+#ifdef FEX_HORIZON\n+  // FEX-2609 kept 3DNow!',
                                        '+#ifndef FEX_HORIZON\n+  // FEX-2609 kept 3DNow!'),
    'hunk gone': ('patch', '+++ b/' + HOST_FEATURES + '\n', '+++ b/Source/Common/HostFeatures.h\n'),
}
caught = 0
for name, (key, old, new) in mutants.items():
    assert texts[key].count(old) == 1, (name, texts[key].count(old))
    mutated = dict(texts)
    mutated[key] = texts[key].replace(old, new)
    why = static_error(mutated)
    if why is None:
        sys.exit('FAIL: mutant survived: ' + name)
    print(f'caught: {name} -- {why}')
    caught += 1
print('PASS fex build options (%d mutants caught)' % caught)
