"""NVK's invalidation of GPU-written memory runs from EL0 for our own process:
the runtime links svcInvalidateProcessDataCache through __wrap_, which flushes
with armDCacheFlush for the own process (pseudo or real handle) and keeps the
kernel call for any other process or when NX_GPU_CACHE_SVC=1."""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]


def check(source, cmake):
    if '-Wl,--wrap=svcInvalidateProcessDataCache' not in cmake:
        return 'the runtime does not wrap svcInvalidateProcessDataCache'
    if not re.search(r'^\s*source/gpu_cache\.c$', cmake, re.M):
        return 'gpu_cache.c is not built'
    body = source[source.index('Result __wrap_svcInvalidateProcessDataCache('):]
    body = body[:body.index('\n}\n')]
    if 'envGetOwnProcessHandle()' not in body or 'CUR_PROCESS_HANDLE' not in body:
        return 'the own process is not told by both its handles'
    guard = re.search(r'if \(\(process != CUR_PROCESS_HANDLE && process != envGetOwnProcessHandle\(\)\) '
                      r'\|\| gpu_cache_through_kernel\)\s*return __real_svcInvalidateProcessDataCache', body)
    if not guard:
        return 'another process or NX_GPU_CACHE_SVC=1 does not reach the kernel'
    flush = body.find('armDCacheFlush( (void *)address, size )')
    if flush < 0 or flush < guard.end():
        return 'the own process is not flushed from EL0 after the guard'
    if not re.search(r'return 0;\s*$', body):
        return 'the EL0 path does not report success'
    if 'value[0] == \'1\'' not in body:
        return 'NX_GPU_CACHE_SVC=1 is not read'
    return None


def main():
    source = (ROOT / 'source/gpu_cache.c').read_text()
    cmake = (ROOT / 'CMakeLists.txt').read_text()
    error = check(source, cmake)
    if error:
        print('FAIL', error)
        return 1
    mutants = {
        'no wrap': (source, cmake.replace('-Wl,--wrap=svcInvalidateProcessDataCache', '', 1)),
        'not built': (source, cmake.replace('    source/gpu_cache.c\n', '', 1)),
        'pseudo handle only': (source.replace(' && process != envGetOwnProcessHandle()', '', 1), cmake),
        'kernel for own process': (source.replace('(process != CUR_PROCESS_HANDLE && ', '(process == CUR_PROCESS_HANDLE || ', 1), cmake),
        'no flush': (source.replace('if (size) armDCacheFlush( (void *)address, size );', '', 1), cmake),
        'no way back': (source.replace(' || gpu_cache_through_kernel)', ')', 1), cmake),
    }
    for name, (src, cm) in mutants.items():
        if (src, cm) == (source, cmake):
            print('FAIL mutant did not apply:', name)
            return 1
        if check(src, cm) is None:
            print('FAIL mutant survived:', name)
            return 1
    print('GPU cache: own-process invalidation from EL0, kernel call kept for others (%d mutants caught)' % len(mutants))
    return 0


if __name__ == '__main__':
    sys.exit(main())
