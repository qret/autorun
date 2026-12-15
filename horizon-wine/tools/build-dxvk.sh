#!/bin/sh
# DXVK built from source with Autorun's patches, beside the releases the
# launcher downloads (source/dxvk_releases.c). Each build is the authors'
# tagged commit with the patch folders of its line in builds below applied
# in that order, each folder's patches in name order, built the way their
# release is (package-release.sh: meson release build, stripped, mingw-w64
# GCC) in the Steam Runtime sniper SDK pinned by digest, the image our DXVK
# Sarek builds use (tools/build-dxvk-sarek.sh) and the one the authors' own
# CI builds in. The patches go on as a commit tagged v<label>, so the
# version the DLLs log (git describe) is that and never the release's.
# The package ships them as versions of their own, <release>-autorun or
# <release>-<variant>-autorun, in drive_c/dxvk{,64}/versions
# (tools/package-autorun.py): the launcher lists them beside the downloaded
# releases, which they never replace, and a game's profile can pick one
# (games/profiles.h).
#   sh horizon-wine/tools/build-dxvk.sh [OUT]
# OUT (default horizon-wine/toolchains/build-dxvk) gets
# <label>/{x32,x64}/*.dll, the license and build-info.txt; a build whose
# build-info.txt names the same commit, image, patches and this script
# (its SHA-256: a change to how it builds is a new build) is not built
# again. Needs Docker and git; the checkouts are in WINE_NX_DXVK_SOURCES
# (default horizon-wine/toolchains), one for each release, each one this
# script's own: it resets it to the tag before every build.
set -eu
horizon_wine="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
out="${1:-$horizon_wine/toolchains/build-dxvk}"
sources="${WINE_NX_DXVK_SOURCES:-$horizon_wine/toolchains}"
repository=https://github.com/doitsujin/dxvk.git
# registry.gitlab.steamos.cloud/proton/sniper/sdk:latest as of 2026-08-18
# (SteamRT 3.0.20250519, mingw-w64 GCC 14.2.0, meson 1.0.1, glslang).
image=registry.gitlab.steamos.cloud/proton/sniper/sdk@sha256:dc2f8bea9277e7f81993e5cef545259536e158b045f4f9b9ad6befeb373f7874
# Each build: its label, the commit the release's tag names, then the patch
# folders under horizon-wine/patches in the order they go on. The release is
# the label up to its first '-'.
# 3.1.1-carafe-autorun: Carafe's patches of the
# same release (github.com/carafe-nx/carafe at 7678805, runtime/patches/dxvk;
# each one "Zlib, as the file it changes", not the GPL-3 of their scripts,
# which are not taken) -- Direct3D 9's front end and a game's effects on
# threads of their own, pipelines built in the background, a thread DXVK
# cannot create tried again, ProcessVertices without an output format
# refused -- with our 0023 for i686 GCC, then ours of 3.1.1-autorun on top.
# A game's profile or carafe-dxvk=1 takes it (source/carafe_dxvk.h).
builds='3.1.1-autorun b1a1c99ab52b687cf950d62c88bc2fa316b41663 dxvk-3.1.1
3.1.1-carafe-autorun b1a1c99ab52b687cf950d62c88bc2fa316b41663 dxvk-3.1.1-carafe dxvk-3.1.1'
# The patch commit's author and dates are fixed: the same patches make the
# same commit.
stamp='2026-12-09T00:00:00Z'

for tool in docker git sha256sum; do
    command -v "$tool" >/dev/null || { echo "Missing $tool." >&2; exit 1; }
done
mkdir -p "$out" "$sources"
script="$(sha256sum < "$horizon_wine/tools/build-dxvk.sh" | cut -d' ' -f1)"
out="$(CDPATH= cd -- "$out" && pwd)"
echo "$builds" | while read -r label commit folders; do
    version="${label%%-*}"
    info="$out/$label/build-info.txt"
    # One line for each patch, its folder, name and SHA-256, in the order applied.
    patch_lines="$(for folder in $folders; do
        [ -d "$horizon_wine/patches/$folder" ] || { echo "patches/$folder is missing." >&2; exit 1; }
        (cd "$horizon_wine/patches/$folder" && for p in *.patch; do
            if [ -f "$p" ]; then echo "patch $folder/$p $(sha256sum < "$p" | cut -d' ' -f1)"; fi
        done)
    done)"
    [ -n "$patch_lines" ] || { echo "$label has no patches." >&2; exit 1; }
    if [ -f "$info" ] && grep -qx "commit $commit" "$info" && grep -qx "image $image" "$info" &&
       grep -qx "script $script" "$info" &&
       [ "$(grep '^patch ' "$info")" = "$patch_lines" ]; then
        echo "DXVK $label is built"
        continue
    fi
    src="$sources/dxvk-$version"
    if [ ! -d "$src/.git" ]; then
        git clone --quiet --branch "v$version" --recurse-submodules "$repository" "$src"
    fi
    actual="$(git -C "$src" rev-parse "v$version^{commit}")"
    [ "$actual" = "$commit" ] || { echo "$src has v$version at $actual, not $commit." >&2; exit 1; }
    # Back to the tag, whatever an earlier build left: this checkout is ours.
    git -C "$src" checkout --quiet --force --detach "$commit"
    git -C "$src" clean --quiet -fdx
    git -C "$src" submodule update --init --quiet
    [ -z "$(git -C "$src" status --porcelain)" ] || { echo "$src has changes the tag does not." >&2; exit 1; }
    for folder in $folders; do
        for p in "$horizon_wine/patches/$folder"/*.patch; do
            git -C "$src" apply --index --whitespace=nowarn "$p"
        done
    done
    GIT_AUTHOR_NAME=Autorun GIT_AUTHOR_EMAIL=autorun@invalid GIT_AUTHOR_DATE="$stamp" \
    GIT_COMMITTER_NAME=Autorun GIT_COMMITTER_EMAIL=autorun@invalid GIT_COMMITTER_DATE="$stamp" \
        git -C "$src" commit --quiet --no-verify -m "Autorun patches for v$version: $label"
    # Annotated, as git describe without --tags reads only those.
    GIT_COMMITTER_NAME=Autorun GIT_COMMITTER_EMAIL=autorun@invalid GIT_COMMITTER_DATE="$stamp" \
        git -C "$src" tag --force --annotate --message "v$label" "v$label" >/dev/null
    described="$(git -C "$src" describe --dirty=+)"
    [ "$described" = "v$label" ] || { echo "$src describes itself as $described, not v$label." >&2; exit 1; }
    # Their package-release.sh in the image: release build, stripped, both
    # architectures, into a folder of the build output.
    rm -rf "$out/$label.build"
    mkdir -p "$out/$label.build"
    docker run --rm -v "$src:/src:z" -v "$out/$label.build:/out:z" -w /src --user "$(id -u):$(id -g)" \
        -e HOME=/tmp "$image" ./package-release.sh "$label" /out --no-package
    built="$out/$label.build/dxvk-$label"
    rm -rf "$out/$label.new"
    mkdir -p "$out/$label.new/x32" "$out/$label.new/x64"
    cp "$built"/x32/*.dll "$out/$label.new/x32/"
    cp "$built"/x64/*.dll "$out/$label.new/x64/"
    cp "$src/LICENSE" "$out/$label.new/DXVK-zlib.txt"
    {
        echo "version $label"
        echo "source $repository v$version"
        echo "commit $commit"
        echo "image $image"
        echo "script $script"
        echo "$patch_lines"
        (cd "$out/$label.new" && sha256sum x32/*.dll x64/*.dll)
    } > "$out/$label.new/build-info.txt"
    rm -rf "$out/$label.build"
    # The finished version replaces the one before only when it is whole.
    rm -rf "$out/$label"
    mv "$out/$label.new" "$out/$label"
    echo "DXVK $label built in $out/$label"
done
