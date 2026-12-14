#!/bin/sh
# Our WoW64 FEX for fixed-low 32-bit games in the alias window: FEX-2611.1 with
# the Horizon patch the DLL repository builds its FEX-2609 libwow64fex.dll
# with (horizon-dlls/tools/build-fex.sh, fex/horizon.patch), carried over to
# FEX-2611.1 (fex/horizon-2611.patch), plus fex/alias-window.patch. It is shipped
# in the Autorun package under its own name, libwow64fex-window.dll, so the
# DLL repository's libwow64fex.dll stays exactly what it is; the runtime loads
# ours only for a game in the window (runtime.c, runtime_fex_window).
# --fork builds the same FEX without the window, libwow64fex-fork.dll, for
# the other 32-bit games (runtime.c, runtime_fex_fork), in a checkout and
# build folder of its own. Both carry Carafe's FEX fixes the fork takes:
# fex/thread-state-in-virtual-memory.patch (FEX-2609: SuspendThread of a
# 32-bit thread in translated code, with the fork's wow64.dll; FEX-2611
# suspends through CHPEv2, and the state stays in the runtime's pages),
# fex/locked-instructions-are-full-barriers.patch (lost wakeups on the A57) and
# fex/invalidation-skips-memory-without-code.patch (a ReadFile, a free or a
# flush of memory that holds no translated code takes no invalidation lock:
# Cryostasis reads a few bytes at a time while loading, and each read dropped
# code in every thread). The window's game addresses are what FEX tracks and
# what a ReadFile names, so the check holds there as well.
# The fork build also carries Carafe's fixes for the game's own 4 GB and its
# threads (fex/restarted-compile-drops-stale-rip-entries.patch,
# smaller-call-return-stack.patch, compile-buffers-sized-by-block-limit.patch)
# and BridgeReturn (fex/bridge-leaves-as-a-return.patch: returns stop missing
# after each system and unix call) and L1SpreadAligned
# (fex/l1-lookup-spreads-aligned-targets.patch: 16-byte aligned call targets
# no longer share one L1 slot in 16, FEX_L1SPREADALIGNED=0 turns it off), and
# keeps FEX's thread state and call-ret stack out of compressed memory
# (fex/thread-state-never-compressed.patch, fex_unix.c keep_memory); the
# window build takes only the three above, the block map in pieces
# (fex/block-list-in-segments.patch) and the counters for the log
# (fex/thread-stats-to-the-runtime.patch), below.
# --arm64ec builds the ARM64EC FEX for 64-bit games, libarm64ecfex-fork.dll
# (runtime.c, runtime_fex_arm64ec_fork), from the fork's checkout and patches
# (Carafe builds only the WoW64 one; this is ours). The DLL repository's
# libarm64ecfex.dll is FEX-2609 with horizon.patch alone, so no barrier after
# locked instructions (Styx: its rendering thread reads a stale pointer at
# TSO=0). BridgeReturn does nothing for ARM64EC (it is for 32-bit code under
# WoW64); it is kept so that both modules are of one source.
#   WINE_NX_LLVM_MINGW=... sh horizon-wine/tools/build-fex-window.sh [--fork|--arm64ec] [--source-only]
# --source-only prepares the patched checkout and stops: the FEXCore tests are
# built from it, so they test the source the module is built from.
set -eu
fork=0
arm64ec=0
[ "${1:-}" != --fork ] || { fork=1; shift; }
[ "${1:-}" != --arm64ec ] || { fork=1; arm64ec=1; shift; }
source_only=0
[ "${1:-}" != --source-only ] || source_only=1
horizon_wine="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
# FEX-2611.1 (the tag's object is 37d37a76; this is the commit it names)
revision=4f9c1f1e36443d22d7655477e34f51b95b685bf1
fixes="$horizon_wine/fex/thread-state-in-virtual-memory.patch $horizon_wine/fex/locked-instructions-are-full-barriers.patch"
fixes="$fixes $horizon_wine/fex/invalidation-skips-memory-without-code.patch"
# Ours: the block map grows in pieces of 4 KB, not as one array that
# doubles -- 10 MB in one piece at 2^17 blocks, refused by a fragmented heap,
# hung Mewgenics after its first battle (fex/block-list-in-segments.patch).
fixes="$fixes $horizon_wine/fex/block-list-in-segments.patch"
# Ours: FEX's per-thread counters (FEX_PROFILESTATS) reach the runtime,
# which sums them for [FEXSTAT] every 10 s; upstream hands them out through a
# shared memory file Horizon has not (fex/thread-stats-to-the-runtime.patch).
fixes="$fixes $horizon_wine/fex/thread-stats-to-the-runtime.patch"
# Ours: FEX's errors and ERROR_AND_DIE's reach the runtime's log as
# [FEXLOG] lines, formatted on the stack; a Mewgenics run stopped on "Couldn't
# allocate ... code buffer" with nothing said (fex/errors-to-the-runtime-log.patch).
fixes="$fixes $horizon_wine/fex/errors-to-the-runtime-log.patch"
# Ours (after Carafe's FEX 0028): ThreadCreationMutex taken again by its
# holder -- a memory call's write faulting on SMC-guarded code -- goes on
# instead of waiting for itself (fex/thread-mutex-taken-again.patch).
fixes="$fixes $horizon_wine/fex/thread-mutex-taken-again.patch"
# Ours (after Carafe's FEX 0029): a code page written 16 times under
# MTrack stays open and its blocks check themselves, instead of a fault, an
# invalidation and a compile for every write (fex/hot-code-pages-check-themselves.patch).
fixes="$fixes $horizon_wine/fex/hot-code-pages-check-themselves.patch"
if [ "$fork" = 1 ]; then
    source_dir="${WINE_NX_FEX_FORK_DIR:-$horizon_wine/toolchains/fex-2611-fork}"
    build="${WINE_NX_FEX_FORK_BUILD_DIR:-$horizon_wine/toolchains/build-fex-2611-fork}"
    patches="$horizon_wine/fex/horizon-2611.patch $fixes"
    for patch in restarted-compile-drops-stale-rip-entries \
        smaller-call-return-stack compile-buffers-sized-by-block-limit bridge-leaves-as-a-return \
        l1-lookup-spreads-aligned-targets; do
        patches="$patches $horizon_wine/fex/$patch.patch"
    done
    patches="$patches $horizon_wine/fex/thread-state-never-compressed.patch"
    name=libwow64fex-fork.dll
    triple=aarch64-w64-mingw32 target=wow64fex built=libwow64fex.dll
    if [ "$arm64ec" = 1 ]; then
        build="${WINE_NX_FEX_ARM64EC_BUILD_DIR:-$horizon_wine/toolchains/build-fex-2611-arm64ec}"
        name=libarm64ecfex-fork.dll
        triple=arm64ec-w64-mingw32 target=arm64ecfex built=libarm64ecfex.dll
    fi
else
    source_dir="${WINE_NX_FEX_WINDOW_DIR:-$horizon_wine/toolchains/fex-2611-window}"
    build="${WINE_NX_FEX_WINDOW_BUILD_DIR:-$horizon_wine/toolchains/build-fex-2611-window}"
    patches="$horizon_wine/fex/horizon-2611.patch $horizon_wine/fex/alias-window.patch $fixes"
    name=libwow64fex-window.dll
    triple=aarch64-w64-mingw32 target=wow64fex built=libwow64fex.dll
fi

if [ -n "${WINE_NX_LLVM_MINGW:-}" ]; then
    export PATH="$WINE_NX_LLVM_MINGW/bin:$PATH"
fi
tools="git"
[ "$source_only" = 1 ] || tools="git cmake ninja python3 $triple-clang $triple-clang++"
for tool in $tools; do
    command -v "$tool" >/dev/null || { echo "Missing $tool; set WINE_NX_LLVM_MINGW." >&2; exit 1; }
done
if [ ! -d "$source_dir/.git" ]; then
    if [ -e "$source_dir" ]; then
        echo "Refusing to overwrite $source_dir" >&2
        exit 1
    fi
    mkdir -p "$source_dir"
    git -C "$source_dir" init -q
    git -C "$source_dir" remote add origin https://github.com/FEX-Emu/FEX.git
    git -C "$source_dir" fetch -q --depth=1 origin "$revision"
    git -C "$source_dir" checkout -q --detach FETCH_HEAD
    git -C "$source_dir" submodule update -q --init --depth=1 \
        External/fmt External/xxhash External/range-v3 External/unordered_dense \
        External/rpmalloc Source/Common/cpp-optparse
fi
if [ "$(git -C "$source_dir" rev-parse HEAD)" != "$revision" ]; then
    echo "FEX must be at $revision; no files were reset." >&2
    exit 1
fi
# The checkout is this script's alone: it is put back to the revision and the
# patches applied again, so a changed patch always takes effect.
git -C "$source_dir" checkout -q -- .
git -C "$source_dir" clean -q -fd -e '/External/' -e '/Source/Common/cpp-optparse/'
for patch in $patches; do
    git -C "$source_dir" apply "$patch"
done
source_dir="$(CDPATH= cd -- "$source_dir" && pwd)"
[ "$source_only" = 0 ] || { echo "$source_dir"; exit 0; }

# HAS_CLANG_PRESERVE_ALL=FALSE: FEX-2609 never used clang's preserve_all under
# MinGW ("Ignoring broken clang::preserve_all support"); FEX-2611 does from
# clang 22.1 on (ours is), and then builds without asynchronous unwind tables.
# With it the JIT would call its helpers keeping the guest's registers live in
# host registers instead of spilling them to the thread state, a scheme Horizon
# has not run. Set, the check is skipped: FEX-2609's calls and .pdata.
cmake -S "$source_dir" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$source_dir/Data/CMake/toolchain_mingw.cmake" \
    -DMINGW_TRIPLE="$triple" -DCMAKE_BUILD_TYPE=Release \
    -DOVERRIDE_VERSION=FEX-2611.1 -DOVERRIDE_HASH="$revision" \
    -DENABLE_LTO=OFF -DBUILD_TESTING=OFF -DBUILD_FEXCONFIG=OFF \
    -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF -DENABLE_OFFLINE_TELEMETRY=OFF -DTUNE_CPU=none \
    -DHAS_CLANG_PRESERVE_ALL=FALSE \
    -DFEX_HORIZON=ON -DFEX_HORIZON_ABI_DIR="$horizon_wine/fex" >/dev/null
cmake --build "$build" --target "$target" -j "${WINE_NX_JOBS:-4}"
cp "$build/Bin/$built" "$build/$name"
cp "$source_dir/LICENSE" "$build/FEX-MIT.txt"
echo "$build/$name"
