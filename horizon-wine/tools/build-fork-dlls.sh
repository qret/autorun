#!/bin/sh
# The fork's own Windows modules (dlls/ntdll/unix/horizon_fork_dlls.h), built
# in the PE tree build-amd64-components.sh configures, the way the DLL
# repository builds its own (horizon-dlls/tools/build-dlls.py: Wine's make,
# then llvm-strip --strip-debug), into build-fork-dlls/<folder>/<name> with
# the list the runtime reads, fork-dlls.txt. tools/package-autorun.py puts
# them in the archive's fork-dlls/, beside the DLL repository's modules and
# out of its updater's sight.
#   WINE_NX_LLVM_MINGW=... sh horizon-wine/tools/build-fork-dlls.sh
set -eu
horizon_wine="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
root="$(CDPATH= cd -- "$horizon_wine/.." && pwd)"
pe="${WINE_NX_PE_BUILD_DIR:-$horizon_wine/build-wine-amd64-pe}"
out="$horizon_wine/build-fork-dlls"
# folder, make target, and what the module needs besides itself ("fex": the
# fork's FEX as the CPU module). wow64.dll suspends a thread of the program
# through BTCpuSuspendLocalThread (Carafe wine-pe 0001, 0002), which needs the
# thread state of the fork's FEX (Carafe FEX 0023). The 32-bit dinput8.dll
# and dinput.dll call a game's callbacks so that one that is not WINAPI does
# not take their stack with it (dlls/dinput/dinput.c, enum_callback_wrapper);
# the DLL repository's are the same source without that. 64-bit code has one
# calling convention, so system32 keeps the DLL repository's. The ARM64X
# combase.dll puts a thread that creates a COM object before any CoInitialize
# into an implicit MTA, as Windows does once some thread made one
# (dlls/combase/combase.c, 8c325ff0): Helldivers asks for XAudio2 that way.
# Only system32's for now, the 64-bit game it was made for. ntdll.dll (ARM64X,
# as the DLL repository's) carries the heap traps (dlls/ntdll/heap.c,
# HEAPTRAP); the runtime maps it for a 64-bit game with
# fork-ntdll.txt in its folder only (runtime.c, runtime_prepare_arm64ec). No
# game ran it lately, so it is built only with
# WINE_NX_FORK_NTDLL=1, for a build that hunts a heap fault again; without
# it, fork-ntdll.txt gets a line in the log that this build has none.
# user32.dll, ARM64X for 64-bit games and i386 for 32-bit ones, asks the
# process's DPI awareness context once instead of before every GetClientRect
# (dlls/user32/sysparams.c, get_process_dpi_awareness_context), for every
# game. load_builtin keeps every module here by its Unix path
# (horizon_fork_dlls.h, horizon_fork_dlls_find_nt); before, only ntdll.dll
# ran and the others were the DLL repository's. user32.dll
# talks to win32u through include/ntuser.h, which the DLL repository's
# win32u.dll is checked against (iface:win32u.dll, check_dll_store_features.py).
# The 32-bit kernelbase.dll answers GetOsSafeBootMode (dlls/kernelbase/memory.c,
# autorunhq/autorun PR #116): the DLL repository's has it as a stub, and a
# 32-bit game that imports it from api-ms-win-core-sysinfo-l1-2-0 is stopped
# there (Shaun White Snowboarding, autorunhq/autorun issue #95). Both builds
# read QueryPerformanceCounter without the system call (dlls/kernelbase/sync.c,
# fast-qpc), so system32's (ARM64X) is the fork's too; before that
# Every 64-bit game once kept the DLL repository's. The source is the DLL
# repository's otherwise: the authors have not changed kernelbase since.
# binkw32.dll (i386) and binkw64.dll (ARM64X), the fork's own, are the Bink
# player: RAD's DLL keeps the file, the sound and the clock, FFmpeg in the
# runtime decodes the pictures ahead on a core of their own
# (dlls/binkw32/main.c). The DLL repository has neither; the runtime loads
# them in place of a game's own whose exports and version they cover
# (runtime.c, runtime_bink_prepare).
modules="system32:dlls/wow64/aarch64-windows/wow64.dll:fex
system32:dlls/combase/aarch64-windows/combase.dll:
system32:dlls/user32/aarch64-windows/user32.dll:
syswow64:dlls/user32/i386-windows/user32.dll:
syswow64:dlls/dinput8/i386-windows/dinput8.dll:
syswow64:dlls/dinput/i386-windows/dinput.dll:
syswow64:dlls/kernelbase/i386-windows/kernelbase.dll:
system32:dlls/kernelbase/aarch64-windows/kernelbase.dll:
syswow64:dlls/binkw32/i386-windows/binkw32.dll:
system32:dlls/binkw64/aarch64-windows/binkw64.dll:"
if [ "${WINE_NX_FORK_NTDLL:-0}" = 1 ]; then
    modules="$modules
system32:dlls/ntdll/aarch64-windows/ntdll.dll:"
fi

if [ -n "${WINE_NX_LLVM_MINGW:-}" ]; then
    export PATH="$WINE_NX_LLVM_MINGW/bin:$PATH"
fi
for tool in make git llvm-strip aarch64-w64-mingw32-clang; do
    command -v "$tool" >/dev/null || { echo "Missing $tool; set WINE_NX_LLVM_MINGW." >&2; exit 1; }
done
[ -f "$pe/Makefile" ] || { echo "No configured PE tree in $pe; run build-amd64-components.sh." >&2; exit 1; }
targets=""
for module in $modules; do
    target="${module#*:}"
    targets="$targets ${target%:*}"
done
# shellcheck disable=SC2086
make -C "$pe" -s -j"${WINE_NX_JOBS:-4}" $targets
mkdir -p "$out/system32" "$out/syswow64"
# The runtime takes the modules only with the runtime of the same commit
# (AUTORUN_COMMIT: git rev-parse --short=10 HEAD, as CMakeLists.txt reads it).
list="$out/fork-dlls.txt"
{
    echo "# The fork's own Windows modules (dlls/ntdll/unix/horizon_fork_dlls.h); written by the build."
    echo "commit $(git -C "$root" rev-parse --short=10 HEAD)"
} > "$list"
for module in $modules; do
    folder="${module%%:*}"
    rest="${module#*:}"
    target="${rest%:*}"
    needs="${rest#*:}"
    name="$(basename "$target")"
    llvm-strip --strip-debug -o "$out/$folder/$name" "$pe/$target"
    echo "$folder/$name $(wc -c < "$out/$folder/$name" | tr -d ' ')${needs:+ $needs}" >> "$list"
done
cat "$list"
