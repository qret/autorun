#!/bin/sh
# Host tests of the actual audout backend and registry wire adapter.
set -eu
root="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
build="$(mktemp -d "${TMPDIR:-/tmp}/wine-nx-audio.XXXXXX")"
trap 'rm -rf "$build"' EXIT HUP INT TERM
flags="-std=gnu11 -Wall -Wextra -Werror -D__WINESRC__ -DWINE_UNIX_LIB -D_WIN64 -fsanitize=address,undefined -fno-omit-frame-pointer"
"${CC:-clang}" $flags -I"$root/include" "$root/horizon-wine/tests/registry_server.c" -o "$build/registry_server"
"$build/registry_server"
TMPDIR="$build" python3 "$root/horizon-wine/tests/check_registry_misses.py"
"${CC:-clang}" $flags -I"$root/horizon-wine/tests/audio-shims" -I"$root/include" \
    -I"${WINE_NX_PE_BUILD_DIR:-$root/horizon-wine/build-wine-amd64-pe}/include" \
    "$root/horizon-wine/tests/audio_backend.c" -o "$build/audio"
"$build/audio"
# Mutants of the pump: each must fail the model or the gap blame test. The first
# is the old pump (a look every 5 ms, nothing handed over at a write,
# no event for a played buffer) and shows the gaps it had.
src="$root/horizon-wine/source/audio_unix.c"
audio_mutant() {
    name=$1; shift
    sed "$@" "$src" > "$build/audio_mutant.c"
    if cmp -s "$build/audio_mutant.c" "$src"; then echo "mutant not applied: $name"; exit 1; fi
    "${CC:-clang}" $flags -I"$root/horizon-wine/source" -I"$root/horizon-wine/tests/audio-shims" -I"$root/include" \
        -I"${WINE_NX_PE_BUILD_DIR:-$root/horizon-wine/build-wine-amd64-pe}/include" \
        -DNX_AUDIO_SOURCE="\"$build/audio_mutant.c\"" "$root/horizon-wine/tests/audio_backend.c" -o "$build/audio_mutant"
    if "$build/audio_mutant" > "$build/audio_mutant.out" 2>&1; then echo "mutant passes: $name"; exit 1; fi
    grep "^Audio model" "$build/audio_mutant.out" | sed "s/^/  $name: /" || true
    echo "mutant fails as it should: $name"
}
audio_mutant "the pump before this change" -e 's/^#define NX_TICK_NS 2000000$/#define NX_TICK_NS 5000000/' \
    -e '/hand over at once/d' -e 's/if (round || release_unsignalled)$/if (round)/'
audio_mutant "a look every 5 ms" -e 's/^#define NX_TICK_NS 2000000$/#define NX_TICK_NS 5000000/'
audio_mutant "nothing handed over at a write" -e '/hand over at once/d'
audio_mutant "no event for a played buffer" -e 's/if (round || release_unsignalled)$/if (round)/'
audio_mutant "part chunks between rounds" -e 's/if (!round \&\& short_stream) break;/(void)round; (void)short_stream;/'
audio_mutant "gaps blamed the other way" -e 's/stats\.pump_late++/stats.SWAP++/' \
    -e 's/stats\.app_late++/stats.pump_late++/' -e 's/stats\.SWAP++/stats.app_late++/'
audio_mutant "a dry queue not refilled" -e '/^        output_dry = FALSE;$/d'
echo "Audio pump mutants: all fail"
