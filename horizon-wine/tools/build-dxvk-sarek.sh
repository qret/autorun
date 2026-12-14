#!/bin/sh
# DXVK Sarek built from source, beside the releases the launcher downloads
# (source/dxvk_releases.c). Each version is the authors' tagged commit built
# the way their release is (.github/workflows/release.yml: `make
# release-container`, the Steam Runtime sniper SDK with mingw-w64 GCC and their
# .github/crossfiles/steamrt-*.txt), in the SDK image pinned by digest, so the
# DLLs differ from the release's only by what a build cannot repeat.
# The package once shipped them as versions of their own,
# <version>-autorun, in drive_c/dxvk-sarek{,64}/versions; without a change of
# ours they were the releases' DLLs, so build.sh no longer builds them and
# tools/package-autorun.py no longer stages them (games that chose one get
# the release, dxvk_own_build_stand_in). This build is the base our own
# changes to Sarek would go on; run it by hand.
#   sh horizon-wine/tools/build-dxvk-sarek.sh [OUT]
# OUT (default horizon-wine/toolchains/build-dxvk-sarek) gets
# <version>-autorun/{x32,x64}/*.dll, the license and build-info.txt; a version
# whose build-info.txt names the same commit and image is not built again.
# Needs Docker and git; the checkouts are in WINE_NX_DXVK_SAREK_SOURCES
# (default horizon-wine/toolchains).
set -eu
horizon_wine="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
out="${1:-$horizon_wine/toolchains/build-dxvk-sarek}"
sources="${WINE_NX_DXVK_SAREK_SOURCES:-$horizon_wine/toolchains}"
repository=https://github.com/pythonlover02/dxvk-sarek.git
# registry.gitlab.steamos.cloud/proton/sniper/sdk:latest as of 2026-08-18
# (SteamRT 3.0.20250519, mingw-w64 GCC 14.2.0): the tag both releases were
# built from; their DLLs carry "GCC: (GNU) 14.2.0" too.
image=registry.gitlab.steamos.cloud/proton/sniper/sdk@sha256:dc2f8bea9277e7f81993e5cef545259536e158b045f4f9b9ad6befeb373f7874
# Version, then the commit its tag names.
versions='1.14.1 0c0e8f6f62c7cb37dbf5d38413517efa00c08fef
1.13.0 37f397e142b977a343e920dbc4c7bf7ed2c63a81'

for tool in docker git; do
    command -v "$tool" >/dev/null || { echo "Missing $tool." >&2; exit 1; }
done
mkdir -p "$out" "$sources"
out="$(CDPATH= cd -- "$out" && pwd)"
echo "$versions" | while read -r version commit; do
    label="$version-autorun"
    info="$out/$label/build-info.txt"
    if [ -f "$info" ] && grep -qx "commit $commit" "$info" && grep -qx "image $image" "$info"; then
        echo "DXVK Sarek $label is built"
        continue
    fi
    src="$sources/dxvk-sarek-$version"
    if [ ! -d "$src/.git" ]; then
        git clone --quiet --branch "v$version" --recurse-submodules "$repository" "$src"
    fi
    actual="$(git -C "$src" rev-parse HEAD)"
    [ "$actual" = "$commit" ] || { echo "$src is at $actual, not v$version ($commit)." >&2; exit 1; }
    git -C "$src" submodule update --init --quiet
    # The version string comes from git describe: a changed tracked file would
    # make it v$version+ and the DLLs something else than the tag.
    [ -z "$(git -C "$src" status --porcelain --untracked-files=no)" ] ||
        { echo "$src has changes; the build would not be v$version." >&2; exit 1; }
    # Their release-container target with this image: same mount point, user,
    # output folder and cross files, so even the paths in the DLLs agree.
    # The build folder is theirs to clear (Makefile, build.%/build.ninja).
    docker run --rm -v "$src:/src:z" -w /src --user "$(id -u):$(id -g)" -e HOME=/tmp "$image" \
        make OUT=build/container CROSSFILE_DIR=.github/crossfiles \
             CROSSFILE_64=steamrt-x86_64.txt CROSSFILE_32=steamrt-i386.txt
    rm -rf "$out/$label.new"
    mkdir -p "$out/$label.new/x32" "$out/$label.new/x64"
    cp "$src"/build/container/x32/*.dll "$out/$label.new/x32/"
    cp "$src"/build/container/x64/*.dll "$out/$label.new/x64/"
    cp "$src/LICENSE" "$out/$label.new/DXVK-Sarek-zlib.txt"
    {
        echo "version $label"
        echo "source $repository v$version"
        echo "commit $commit"
        echo "image $image"
        (cd "$out/$label.new" && sha256sum x32/*.dll x64/*.dll)
    } > "$out/$label.new/build-info.txt"
    # The finished version replaces the one before only when it is whole.
    rm -rf "$out/$label"
    mv "$out/$label.new" "$out/$label"
    echo "DXVK Sarek $label built in $out/$label"
done
