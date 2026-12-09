#!/bin/sh
# Build Autorun: the runtime, in the switch-dev image, and the SD card archive,
# horizon-wine/build-autorun/autorun-NNN.zip.
#
#   sh build.sh [--x86] [--dlls] [--clean] [--jobs N]
#
#   --x86    ship the x86-only runtime (Box64, no FEX) instead of the AMD64 one
#   --dlls   also build the DLL repository's DLLs (horizon-dlls) that changed
#   --clean  remove the runtime's build folders first
#   --jobs   parallel jobs (default: the machine's cores)
#
# Needs Docker, git, Python 3, make and bison (Homebrew's, on a Mac). It fetches
# the llvm-mingw toolchain Wine's Windows side is built with when it is missing.
# The Windows DLLs are not in the archive: Autorun downloads them. Autorun
# carries no boot patches: nothing in the firmware is replaced.
set -eu
root="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
hw="$root/horizon-wine"
x86=0 dlls=0 clean=0
jobs="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 8)"
while [ $# -gt 0 ]; do
    case "$1" in
        --x86) x86=1 ;;
        --dlls) dlls=1 ;;
        --clean) clean=1 ;;
        --jobs) jobs="$2"; shift ;;
        -h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option $1; see --help." >&2; exit 1 ;;
    esac
    shift
done
step() { printf '\n==> %s\n' "$*"; }

for tool in docker git python3 make curl; do
    command -v "$tool" >/dev/null || { echo "Missing $tool." >&2; exit 1; }
done
docker info >/dev/null 2>&1 || { echo "Docker is not running." >&2; exit 1; }
image="$(cat "$hw/switch-dev.txt")"

# The DLL repository: the package is checked against it.
if [ ! -f "$root/horizon-dlls/switch/wine/horizon-dlls/manifest.json" ]; then
    step "Fetching the DLL repository (horizon-dlls)"
    git -C "$root" submodule update --init horizon-dlls
fi

# llvm-mingw, for Wine's headers and Windows modules.
llvm_version=20260505
case "$(uname -s)-$(uname -m)" in
    Darwin-*) llvm_name="llvm-mingw-$llvm_version-ucrt-macos-universal" ;;
    Linux-aarch64|Linux-arm64) llvm_name="llvm-mingw-$llvm_version-ucrt-ubuntu-22.04-aarch64" ;;
    Linux-x86_64) llvm_name="llvm-mingw-$llvm_version-ucrt-ubuntu-22.04-x86_64" ;;
    *) echo "No llvm-mingw build for $(uname -s) $(uname -m)." >&2; exit 1 ;;
esac
llvm="$hw/toolchains/$llvm_name"
if [ ! -x "$llvm/bin/aarch64-w64-mingw32-clang" ]; then
    step "Fetching $llvm_name"
    mkdir -p "$hw/toolchains"
    curl -fL --retry 3 -o "$hw/toolchains/$llvm_name.tar.xz" \
        "https://github.com/mstorsjo/llvm-mingw/releases/download/$llvm_version/$llvm_name.tar.xz"
    tar -xJf "$hw/toolchains/$llvm_name.tar.xz" -C "$hw/toolchains"
    rm "$hw/toolchains/$llvm_name.tar.xz"
fi
export WINE_NX_LLVM_MINGW="$llvm" WINE_NX_JOBS="$jobs"

step "Pulling $image"
docker pull -q "$image" >/dev/null

if [ "$clean" = 1 ]; then
    step "Removing the runtime's build folders"
    rm -rf "$hw/build-switch-amd64" "$hw/build-switch-wow64-mesa-switch" "$hw/build-autorun"
fi

# The AMD64 runtime; its build also configures the Wine tree both runtimes
# compile against, which the x86 one needs first.
if [ "$x86" = 0 ] || [ ! -f "$hw/build-wine-amd64-pe/Makefile" ]; then
    step "Building the AMD64 runtime (FEX, DXVK, VKD3D-Proton)"
    WINE_NX_FEX=1 WINE_NX_DXVK=1 WINE_NX_VKD3D=1 sh "$hw/build-amd64-components.sh"
fi
if [ "$x86" = 0 ]; then
    # Our WoW64 FEX for fixed-low games in the alias window, under its own name.
    step "Building FEX for the alias window"
    sh "$hw/tools/build-fex-window.sh"
    # The same FEX for the other 32-bit games, and the fork's own Windows
    # modules (dlls/ntdll/unix/horizon_fork_dlls.h) from the PE tree the
    # AMD64 runtime's build configured.
    step "Building the fork's FEX and Windows modules"
    sh "$hw/tools/build-fex-window.sh" --fork
    # Its ARM64EC build for 64-bit games, from the same checkout.
    sh "$hw/tools/build-fex-window.sh" --arm64ec
    sh "$hw/tools/build-fork-dlls.sh"
fi
if [ "$x86" = 1 ]; then
    step "Building the x86 runtime"
    sh "$hw/build-x86.sh"
fi

# Our builds of the DXVK Sarek releases, versions of their own beside the ones
# the launcher downloads (tools/build-dxvk-sarek.sh); a built one is kept.
step "Building DXVK Sarek"
sh "$hw/tools/build-dxvk-sarek.sh"
# DXVK with our patches, a version of its own a game's profile can pick
# (tools/build-dxvk.sh); built again only when a patch changes.
step "Building DXVK with our patches"
sh "$hw/tools/build-dxvk.sh"

if [ "$dlls" = 1 ]; then
    step "Building the DLL repository's changed DLLs"
    python3 "$root/horizon-dlls/tools/build-dlls.py" --jobs "$jobs"
fi

step "Packaging"
if [ "$x86" = 1 ]; then
    python3 "$hw/tools/package-autorun.py" --x86
else
    python3 "$hw/tools/package-autorun.py"
fi
