#!/usr/bin/env python3
"""FEX's errors to the runtime's log (horizon-wine/fex/errors-to-the-runtime-log.patch;
runtime.c, runtime_fex_errors).

FEX installs its LogMan handlers only with SilentLog off, on by default, so
An earlier build's Mewgenics stopped on "Couldn't allocate ... byte code buffer" with
nothing of it in the log. With FEX_HORIZON, LogMan passes on
errors and ERROR_AND_DIE's alone, formatted on the stack, and the handlers,
installed whatever SilentLog says, write [FEXLOG] lines through
__wine_dbg_output, 64 at most; WINE_NX_FEX_ERRORS=0 (no-fex-errors.txt in the
game's folder) installs none.

1. Static: the patch is in every FEX-2611 build; its parts are there; the
   runtime reads the mark, says it in [INIT] and sets the variable. Mutants
   must fail.
2. Host, with FEX's source (WINE_NX_FEX_DIR, as check_fex_stats.py; without it
   the check fails: a part not run is no pass): the patched LogManager.cpp, from the revision's own
   file, run with and without FEX_HORIZON -- errors and ERROR_AND_DIE's on,
   debug and info not, a long message cut at 511 bytes, and no heap of FEX's
   linked in; upstream as it was.
   Mutants must fail."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
patch = (horizon_wine / 'fex/errors-to-the-runtime-log.patch').read_text()
build = (horizon_wine / 'tools/build-fex-window.sh').read_text()
runtime = (horizon_wine / 'source/runtime.c').read_text(encoding='utf-8')
console = (horizon_wine / 'check-runtime-console.sh').read_text()
fex = Path(os.environ.get('WINE_NX_FEX_DIR', horizon_wine / 'toolchains/fex-2611-fork'))
cxx = os.environ.get('WINE_NX_HOST_CXX', 'clang++')
work = Path(tempfile.mkdtemp(prefix='fex-errors.', dir=os.environ.get('TMPDIR')))


def added(text, path):
    section = text.split(f'+++ b/{path}\n', 1)[1].split('\ndiff --git', 1)[0]
    return '\n'.join(line[1:] for line in section.splitlines() if line.startswith('+'))


def static_error(t):
    if 'fixes="$fixes $horizon_wine/fex/errors-to-the-runtime-log.patch"\n' not in t['build']:
        return 'not in every FEX-2611 build'
    log_manager = added(t['patch'], 'FEXCore/Source/Utils/LogManager.cpp')
    logging = added(t['patch'], 'Source/Windows/Common/Logging.cpp')
    if '    if (Handler && level <= ERROR) {' not in log_manager:
        return 'debug and info messages passed on'
    if '::fmt::vformat_to_n(Buffer, Size - 1, Format, Args);' not in log_manager or \
            'fextl::fmt::vformat' in log_manager:
        return 'formatted on FEX\'s heap'
    if 'HorizonLines.fetch_add(1, std::memory_order_relaxed) >= 64' not in logging:
        return 'no cap on the lines'
    if '"[FEXLOG] {} {:X} {}"' not in logging or 'fextl::fmt::format' in logging.split('#else')[0]:
        return 'the line is not [FEXLOG], or on FEX\'s heap'
    if 'getenv("WINE_NX_FEX_ERRORS")' not in logging or '"__wine_dbg_output"' not in logging:
        return 'no switch, or not to the runtime\'s log'
    errors_at = logging.find('  const char* Errors')
    if errors_at < 0:
        return 'no switch'
    horizon_init = logging[logging.rindex('#ifdef FEX_HORIZON', 0, errors_at):].split('#else', 1)[0]
    if 'SilentLog' in horizon_init:
        return 'still off by SilentLog'
    r = t['runtime']
    if '"%.*sno-fex-errors.txt"' not in r or \
            '        runtime_fex_errors = !(length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK ));\n' not in r:
        return 'no-fex-errors.txt not read'
    if '        static const char no_errors[] = "WINE_NX_FEX_ERRORS=0";\n' not in r or \
            '    if (!runtime_fex_errors)\n' not in r:
        return 'WINE_NX_FEX_ERRORS=0 never set'
    if '[INIT] FEX\'s errors in this log (no-fex-errors.txt turns it off): %s' not in r:
        return 'not said in [INIT]'
    if 'tests/check_fex_errors.py' not in t['console']:
        return 'not run with the rest'
    return None


texts = {'patch': patch, 'build': build, 'runtime': runtime, 'console': console}
assert static_error(texts) is None, static_error(texts)
static_mutants = {
    'not built': ('build', 'fixes="$fixes $horizon_wine/fex/errors-to-the-runtime-log.patch"\n', ''),
    'debug passed on': ('patch', '+    if (Handler && level <= ERROR) {', '+    if (Handler) {'),
    'no cap': ('patch', 'HorizonLines.fetch_add(1, std::memory_order_relaxed) >= 64', 'false'),
    'SilentLog asked': ('patch', '+#ifdef FEX_HORIZON\n+  const char* Errors',
                        '+#ifdef FEX_HORIZON\n+  FEX_CONFIG_OPT(SilentLog, SILENTLOG);\n+  const char* Errors'),
    'no switch': ('patch', 'getenv("WINE_NX_FEX_ERRORS")', 'nullptr'),
    'mark unread': ('runtime', '"%.*sno-fex-errors.txt"', '"%.*sno-fex-log.txt"'),
    'variable unset': ('runtime', '    if (!runtime_fex_errors)\n', '    if (0)\n'),
    'unsaid': ('runtime', '[INIT] FEX\'s errors in this log (no-fex-errors.txt turns it off): %s', '[INIT] %s'),
}
for name, (key, old, new) in static_mutants.items():
    assert texts[key].count(old) == 1, name
    assert static_error(dict(texts, **{key: texts[key].replace(old, new)})) is not None, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

probe = r'''
#include <FEXCore/Utils/LogManager.h>
#include <cassert>
#include <cstdio>
#include <cstring>
namespace FEXCore::Assert { void ForcedAssert() { __builtin_trap(); } }
#ifndef FEX_HORIZON
/* Upstream formats on FEX's heap; with FEX_HORIZON it links without one. */
#include <cstdlib>
namespace FEXCore::Allocator {
void* aligned_alloc(size_t a, size_t s) { return ::aligned_alloc(a, (s + a - 1) / a * a); }
void aligned_free(void* ptr) { ::free(ptr); }
}
#endif
static int calls;
static unsigned int last_level;
static char last[1024];
static void handler(LogMan::DebugLevels level, const char* message)
{
    calls++;
    last_level = level;
    snprintf(last, sizeof(last), "%s", message);
}
int main()
{
    LogMan::Msg::InstallHandler(handler);
    LogMan::Msg::DFmt("Exception: Code: {:X}", 0xc0000005u);
    LogMan::Msg::IFmt("info {}", 2);
#ifdef FEX_HORIZON
    assert(calls == 0);
#else
    assert(calls == 2);
    calls = 0;
#endif
    LogMan::Msg::EFmt("Couldn't allocate {} byte code buffer", 16777216);
    assert(calls == 1 && last_level == LogMan::ERROR && !strcmp(last, "Couldn't allocate 16777216 byte code buffer"));
    LogMan::Msg::MFmt(LogMan::ASSERT, "Couldn't allocate {} byte code buffer", 33554432);
    assert(calls == 2 && last_level == LogMan::ASSERT && !strcmp(last, "Couldn't allocate 33554432 byte code buffer"));
    LogMan::Msg::EFmt("{:->600}", "x");
#ifdef FEX_HORIZON
    assert(calls == 3 && strlen(last) == 511);
#else
    assert(calls == 3 && strlen(last) == 600);
#endif
    puts("LogMan: errors passed on, debug and info not, cut at 511 bytes");
    return 0;
}
'''


def host_run(name, source, horizon=True):
    tree = work / name
    tree.mkdir()
    (tree / 'LogManager.cpp').write_text(source)
    (tree / 'probe.cpp').write_text(probe)
    flags = ['-std=gnu++20', '-g', '-Wall', '-Werror', '-DFMT_HEADER_ONLY', '-fsanitize=address,undefined',
             '-I', str(fex / 'FEXCore/include'), '-I', str(fex / 'External/fmt/include')]
    if horizon:
        flags.append('-DFEX_HORIZON')
    built = subprocess.run([cxx, *flags, str(tree / 'probe.cpp'), str(tree / 'LogManager.cpp'), '-o', str(tree / 'probe')],
                           capture_output=True, text=True)
    # A mutant that does not build proves nothing: each must build and fail.
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'probe')], capture_output=True, text=True, timeout=60)


if not (fex / 'FEXCore/include/FEXCore/Utils/LogManager.h').exists() or not shutil.which(cxx):
    raise SystemExit(f'FAIL: FEX\'s source is not at {fex} (WINE_NX_FEX_DIR): LogMan not run on the host')
else:
    # The revision's own file, the patch's part of it applied.
    tree = work / 'pristine'
    (tree / 'FEXCore/Source/Utils').mkdir(parents=True)
    original = subprocess.run(['git', '-C', str(fex), 'show', 'HEAD:FEXCore/Source/Utils/LogManager.cpp'],
                              capture_output=True, text=True, check=True).stdout
    (tree / 'FEXCore/Source/Utils/LogManager.cpp').write_text(original)
    (work / 'errors.patch').write_text(patch)
    subprocess.run(['git', 'apply', '--include=FEXCore/Source/Utils/LogManager.cpp', str(work / 'errors.patch')],
                   cwd=tree, check=True)
    patched = (tree / 'FEXCore/Source/Utils/LogManager.cpp').read_text()
    result = host_run('horizon', patched)
    assert result.returncode == 0, result.stdout + result.stderr
    print(result.stdout, end='')
    result = host_run('upstream', patched, horizon=False)
    assert result.returncode == 0, 'upstream LogMan changed:\n' + result.stdout + result.stderr
    for name, (old, new) in {
        'debug and info formatted and passed on': ('    if (Handler && level <= ERROR) {', '    if (Handler) {'),
        'errors not passed on': ('    if (Handler && level <= ERROR) {', '    if (Handler && level < ASSERT) {'),
        'not cut to the buffer': ('::fmt::vformat_to_n(Buffer, Size - 1, Format, Args);',
                                  '::fmt::vformat_to_n(Buffer, Size + 256, Format, Args);'),
    }.items():
        assert patched.count(old) == 1, name
        assert host_run(name.replace(' ', '-'), patched.replace(old, new)).returncode != 0, f'mutant survived: {name}'
        print(f'mutant fails as it should: {name}')
print(f'FEX errors check passed; scratch in {work}')
