#!/usr/bin/env python3
"""Check an Autorun package with the DLLs it runs with: the runtime, Autorun's
setup programs and settings, and what they need from the DLL repository.

    verify-package.py STAGE [--dlls DIR]

Autorun ships no Windows modules; horizon-dlls does, laid out as on the card
(DIR, default horizon-dlls/switch/wine). A file is looked for in the stage
first and then there, which is how the two meet on a card."""
from pathlib import Path
import argparse
import json
import os
import re
import subprocess

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument("stage", type=Path)
parser.add_argument("--dlls", type=Path, default=root / "horizon-dlls/switch/wine")
args = parser.parse_args()
stage, dlls = args.stage.resolve(), args.dlls.resolve()
# The llvm-mingw build.sh fetched for this host, which it names in the
# environment; the macOS one when run on its own.
readobj = (Path(os.environ["WINE_NX_LLVM_MINGW"]) if os.environ.get("WINE_NX_LLVM_MINGW")
           else root / "horizon-wine/toolchains/llvm-mingw-20260505-ucrt-macos-universal") / "bin/llvm-readobj"

def inspect(path, option):
    return subprocess.check_output([str(readobj), option, str(path)], text=True)

def card(path):
    """Where a file the card needs comes from: the stage, else the DLL repository."""
    return stage / path if (stage / path).exists() else dlls / path

assert (dlls / "horizon-dlls/manifest.json").is_file(), f"{dlls} is not the DLL repository's card tree"
# The Windows modules in system32 and syswow64 are the DLL repository's; the
# package brings none of its own there but its FEX builds, under names of
# their own: for games in the alias window, for the other 32-bit games, and
# the ARM64EC one for 64-bit games.
fex_window = "libwow64fex-window.dll"
fex_fork = "libwow64fex-fork.dll"
fex_arm64ec = "libarm64ecfex-fork.dll"
for folder in ("drive_c/windows/system32", "drive_c/windows/syswow64", "drive_c/dxvk", "drive_c/dxvk64",
               "drive_c/vkd3d64"):
    if (stage / folder).is_dir():
        own = [p.name for p in (stage / folder).iterdir()
               if p.suffix.lower() in (".dll", ".drv", ".acm", ".ax", ".ocx", ".sys", ".cpl", ".tlb")
               and not (folder == "drive_c/windows/system32" and p.name in (fex_window, fex_fork, fex_arm64ec))]
        assert not own, f"{folder} in the package holds modules the DLL repository provides: {own[:8]}"
for name, window in ((fex_window, True), (fex_fork, False)):
    own_fex = stage / "drive_c/windows/system32" / name
    if not own_fex.exists():
        continue
    assert not (dlls / "drive_c/windows/system32" / name).exists(), f"the DLL repository has a {name} too"
    fex_exports = inspect(own_fex, "--coff-exports")
    for export in ("BTCpuProcessInit", "BTCpuSimulate", "BTCpuResetToConsistentState", "BTCpuSuspendLocalThread"):
        assert f"Name: {export}\n" in fex_exports, f"{name} lacks {export}"
    assert (b"WINE_NX_FEX_WINDOW_SHIFT" in own_fex.read_bytes()) == window, \
        f"{name} is {'not ' if window else ''}the alias window build"
    assert (stage / "licenses/FEX-MIT.txt").is_file(), "FEX's license is not beside its module"
# The ARM64EC one stands in for the DLL repository's libarm64ecfex.dll
# (runtime.c, runtime_prepare_arm64ec): it exports all that one does.
own_fex = stage / "drive_c/windows/system32" / fex_arm64ec
if own_fex.exists():
    assert not (dlls / "drive_c/windows/system32" / fex_arm64ec).exists(), f"the DLL repository has a {fex_arm64ec} too"
    names = lambda path: set(re.findall(r"^  Name: (.+)$", inspect(path, "--coff-exports"), re.M))
    missing = names(dlls / "drive_c/windows/system32/libarm64ecfex.dll") - names(own_fex)
    assert not missing, f"{fex_arm64ec} lacks {sorted(missing)[:8]}"
    assert b"WINE_NX_FEX_WINDOW_SHIFT" not in own_fex.read_bytes(), f"{fex_arm64ec} is the alias window build"
    assert (stage / "licenses/FEX-MIT.txt").is_file(), "FEX's license is not beside its module"
# Our builds of DXVK with our patches (tools/build-dxvk.sh): only under
# versions of their own, <release>-autorun or <release>-<variant>-autorun
# (3.1.1-carafe-autorun: Carafe's patches, which its d3d9.dll and the
# options it reads show, then ours), never as a release the launcher
# downloads or in the folder's root; the same DLLs for both architectures,
# each of its own. DXVK's root is the DLL repository's bundled release, so
# there only our versions must not be its too. Our patched DXVK logs its
# version as v<release>-autorun (git describe of the patch commit) and reads
# the options the patches add. DXVK Sarek is not in the package:
# our builds of it were its releases' DLLs, which the launcher downloads.
# The fork's own Windows modules no DLL repository module stands behind
# (build-fork-dlls.sh).
FORK_ONLY_DLLS = {"syswow64/binkw32.dll", "system32/binkw64.dll"}
SAREK_FOLDERS = ("drive_c/dxvk-sarek", "drive_c/dxvk-sarek64")
OWN_DXVK = {
    "dxvk": dict(folders=(("drive_c/dxvk", 0x14c), ("drive_c/dxvk64", 0x8664)),
                 license="DXVK-zlib.txt", shared=True, patched=True,
                 options=(b"d3d11.downscaleTextures\0", b"d3d11.downscaleLevels\0", b"dxvk.maxChunkSize\0"),
                 variants={"carafe": (b"d3d9.frontEndThread\0", b"d3d9.effectThread\0", b"d3d9.effectPassMerge\0",
                                      b"d3d9.managedBufferCopies\0", b"dxvk.shaderCompilationMethod\0")}),
}


def check_own_dxvk(stage, dlls, kind="dxvk"):
    own = OWN_DXVK[kind]
    staged = False
    for folder, machine in own["folders"]:
        if not (stage / folder).is_dir():
            continue
        staged = True
        assert own["shared"] or not (dlls / folder).exists(), f"the DLL repository has {folder} too"
        assert not [p for p in (stage / folder).iterdir() if p.name != "versions"], f"{folder} holds more than versions/"
        for version in (stage / folder / "versions").iterdir():
            match = re.fullmatch(r"\d+\.\d+(?:\.\d+)?(?:-([a-z]+))?-autorun", version.name)
            assert match, f"{folder}/versions/{version.name} is not one of our builds (<release>-autorun)"
            variant = match.group(1)
            assert variant is None or variant in own.get("variants", {}), \
                f"{folder}/versions/{version.name}: no variant {variant} of our builds"
            assert not (dlls / folder / "versions" / version.name).exists(), \
                f"the DLL repository has {folder}/versions/{version.name} too"
            modules = sorted(p.name for p in version.glob("*.dll"))
            assert "d3d9.dll" in modules and "dxgi.dll" in modules, f"{version} lacks d3d9.dll or dxgi.dll"
            assert not own["patched"] or "d3d11.dll" in modules, f"{version} lacks d3d11.dll"
            for name in modules:
                data = (version / name).read_bytes()
                header = int.from_bytes(data[0x3c:0x40], "little")
                assert data[:2] == b"MZ" and data[header:header + 4] == b"PE\0\0" and \
                    int.from_bytes(data[header + 4:header + 6], "little") == machine, \
                    f"{version / name} is not for machine {machine:#x}"
                # The version string is in the DLLs that log it (d3d9, d3d11, dxgi):
                # a release's number, or all of our patched build's.
                logged = f"v{version.name}\0" if own["patched"] else f"v{version.name.removesuffix('-autorun')}"
                assert name not in ("d3d9.dll", "dxgi.dll") or logged.encode() in data, \
                    f"{version / name} is not of release {version.name}"
                for option in own["options"] if name == "d3d11.dll" else ():
                    assert option in data, f"{version / name} does not read {option[:-1].decode()}"
                for option in own["variants"][variant] if variant and name == "d3d9.dll" else ():
                    assert option in data, f"{version / name} does not read {option[:-1].decode()}"
            assert (version / "release.ini").is_file(), f"{version} has no release.ini"
    if staged:
        assert (stage / "licenses" / own["license"]).is_file(), f"{own['license']}: the license is not in licenses/"
def check_no_sarek(stage):
    for folder in SAREK_FOLDERS:
        assert not (stage / folder).exists(), \
            f"{folder}: DXVK Sarek is not in the package; the launcher downloads its releases"
    assert not (stage / "licenses/DXVK-Sarek-zlib.txt").exists(), "Sarek's license without Sarek"
check_no_sarek(stage)
check_own_dxvk(stage, dlls, "dxvk")
# The fork's own modules (dlls/ntdll/unix/horizon_fork_dlls.h): in fork-dlls/,
# each listed with its size in fork-dlls.txt, and nothing there unlisted.
fork_dlls = stage / "fork-dlls"
if fork_dlls.is_dir():
    listing = (fork_dlls / "fork-dlls.txt").read_text()
    assert re.search(r"^commit [0-9a-f]{10,}$", listing, re.M), "fork-dlls.txt names no commit"
    listed = set()
    for line in listing.splitlines():
        if not line or line.startswith(("#", "commit ")):
            continue
        path, size, *needs = line.split()
        folder, name = path.split("/")
        assert folder in ("system32", "syswow64") and name == name.lower() and set(needs) <= {"fex"}, line
        # The runtime maps ntdll.dll by its path: system32's from fork-dlls for
        # a 64-bit game with fork-ntdll.txt (runtime_prepare_arm64ec), the
        # 32-bit one never.
        assert name != "ntdll.dll" or path == "system32/ntdll.dll", \
            "the runtime maps the 32-bit ntdll.dll by its path; fork-dlls cannot replace it"
        assert (fork_dlls / path).stat().st_size == int(size), f"fork-dlls/{path} is not {size} bytes"
        # The fork's own modules the DLL repository has none of (the Bink
        # player, dlls/binkw32): the loader takes them from fork-dlls only
        # when the repository has no module of that name (loader.c,
        # find_builtin_dll), so it must have none.
        if path in FORK_ONLY_DLLS:
            assert not (dlls / "drive_c/windows" / path).exists(), \
                f"fork-dlls/{path} is the fork's own, and the DLL repository has one of that name"
        else:
            assert (dlls / "drive_c/windows" / path).is_file(), f"fork-dlls/{path} replaces no module of the DLL repository"
        listed.add(path)
    present = {p.relative_to(fork_dlls).as_posix() for p in fork_dlls.rglob("*") if p.is_file()} - {"fork-dlls.txt"}
    assert present == listed, f"fork-dlls holds {sorted(present - listed)} unlisted, lacks {sorted(listed - present)}"
    if "system32/wow64.dll" in listed:
        own_wow64 = inspect(fork_dlls / "system32/wow64.dll", "--coff-exports")
        assert "Name: __wine_switch_cpu_dll" in own_wow64, "the fork's wow64.dll lacks the Switch CPU selection"
        assert b"BTCpuSuspendLocalThread" in (fork_dlls / "system32/wow64.dll").read_bytes(), \
            "the fork's wow64.dll does not suspend through the CPU module"
    if "system32/ntdll.dll" in listed:
        own_ntdll = fork_dlls / "system32/ntdll.dll"
        own_bytes = own_ntdll.read_bytes()
        # ARM64X as the DLL repository's: the header says ARM64.
        header = int.from_bytes(own_bytes[0x3c:0x40], "little")
        assert own_bytes[:2] == b"MZ" and own_bytes[header:header + 4] == b"PE\0\0" and \
            int.from_bytes(own_bytes[header + 4:header + 6], "little") == 0xAA64, "the fork's ntdll.dll is not ARM64X"
        own_exports = inspect(own_ntdll, "--coff-exports")
        assert "Name: pWow64PrepareForException\n" in own_exports, "the fork's ntdll.dll lacks the WoW64 bootstrap hook"
        # What the runtime looks up in it before it runs (unix/loader.c,
        # wine_nx_prepare_arm64ec_ntdll): a name missing there fails the game's
        # start instead of falling back.
        for export in ("DbgUiRemoteBreakin", "KiRaiseUserExceptionDispatcher", "KiUserExceptionDispatcher",
                       "KiUserApcDispatcher", "KiUserCallbackDispatcher", "KiUserEmulationDispatcher",
                       "LdrInitializeThunk", "LdrSystemDllInitBlock", "RtlUserThreadStart", "__wine_ctrl_routine",
                       "__wine_syscall_dispatcher", "__wine_unix_call_dispatcher",
                       "__wine_unix_call_dispatcher_arm64ec", "__wine_unixlib_handle"):
            assert f"Name: {export}\n" in own_exports, f"the fork's ntdll.dll lacks {export}"
        assert b"wine_nx_user_shared_data\0" in own_bytes, "the fork's ntdll.dll lacks wine_nx_user_shared_data"
        # What it is shipped for (dlls/ntdll/heap.c).
        assert b"HEAPTRAP armed" in own_bytes and b"HEAPTRAP double-free" in own_bytes, \
            "the fork's ntdll.dll has no heap traps"

wow64 = card("drive_c/windows/system32/wow64.dll")
assert "Name: __wine_switch_cpu_dll" in inspect(wow64, "--coff-exports"), "Missing Switch CPU selection export"
ntdll_exports = inspect(card("drive_c/windows/system32/ntdll.dll"), "--coff-exports")
for hook in ("pWow64PrepareForException",):
    # The bootstrap bypasses init_wow64() and fills this in the PE ntdll.
    assert f"Name: {hook}\n" in ntdll_exports, f"ntdll.dll lacks the WoW64 bootstrap hook {hook}"
schema = card("drive_c/windows/system32/apisetschema.dll")
# The runtime maps it at startup; without it no api-ms-win-* import resolves.
assert schema.exists() and "Name: .apiset " in inspect(schema, "--sections"), f"Missing API set schema: {schema}"
cpu = card("drive_c/windows/system32/winebox64.dll")
exports = set(re.findall(r"^  Name: (.+)$", inspect(cpu, "--coff-exports"), re.M))
required = {"BTCpuProcessInit", "BTCpuThreadInit", "BTCpuGetBopCode", "BTCpuSimulate",
            "BTCpuGetContext", "BTCpuSetContext", "BTCpuResetToConsistentState",
            "BTCpuSuspendLocalThread", "BTCpuIsProcessorFeaturePresent", "BTCpuUpdateProcessorInformation",
            "__wine_get_unix_opcode"}
assert required <= exports, f"Missing CPU exports: {required - exports}"
syswow64 = {p.name.lower() for p in (dlls / "drive_c/windows/syswow64").iterdir()}

# Autorun's own programs: relocatable i386, importing only what the DLL
# repository has, with the calls each is there to make.
setups = {
    # What the runtime runs before the first program on a card.
    "drive_c/windows/autorun-setup.exe": ("OleInitialize", "LoadLibraryExW", "RegSetValueExW", "NtDisplayString"),
    "drive_c/WarCraft III Setup/war3-setup.exe": ("RegSetValueExW", "RegDeleteValueW", "NtDisplayString"),
    "drive_c/The Sims 2 Setup/sims2-setup.exe": ("RegSetValueExW", "NtDisplayString"),
    "drive_c/Guitar Hero III/gh3-setup.exe": ("RegSetValueExW", "NtDisplayString"),
}
for path, symbols in setups.items():
    info = inspect(stage / path, "--coff-imports")
    assert "Arch: i386\n" in info and "Type: HIGHLOW" in inspect(stage / path, "--coff-basereloc"), path
    for symbol in symbols:
        assert f"Symbol: {symbol} " in info, f"{path} does not import {symbol}"
    deps = re.findall(r"^Import \{\n  Name: (.+)$", info, re.M)
    assert deps and all(dep.lower() in syswow64 for dep in deps), f"{path} imports {deps}"
# What the components setup registers, and what WarCraft III's movies load through it.
assert {"quartz.dll", "devenum.dll", "msacm32.dll", "ddraw.dll", "dsound.dll", "d3d9.dll"} <= syswow64
for name in ("l3codeca.acm", "msacm32.drv"):
    assert card(f"drive_c/windows/syswow64/{name}").is_file(), f"{name} is not in the DLL repository"
for folder in ("drive_c/WarCraft III", "drive_c/The Sims 2"):
    assert (stage / folder).is_dir(), f"{folder} is where the player copies the game"

assert (stage / "wine-nx-runtime.nro").read_bytes()[16:20] == b"NRO0"
target = (stage / "target.txt").read_text().strip()
assert target.startswith("sdmc:/switch/wine/drive_c/") and (stage / target[len("sdmc:/switch/wine/"):]).is_file(), \
    f"target.txt names {target}, which the package does not hold"
assert not (stage / "args.txt").exists(), "args.txt would apply to whatever program it names"
# One settings file, where a dozen loose toggles were, and the keys beside it.
settings = json.loads((stage / "config/settings.json").read_text())
assert settings["run-the-chosen-program"] is True
assert settings["windows-through-opengl"] is True and settings["core-balancing"] is True
assert (stage / "config/keys.txt").exists()
for gone in ("run-entry.txt", "verbose.txt", "profile.txt", "framebuffer.txt", "no-balance.txt", "keys.txt"):
    assert not (stage / gone).exists(), f"{gone} is a setting now, not a file"
assert (stage / "share/wine/nls/locale.nls").exists()
for folder in ("drive_c/windows/fonts", "share/wine/fonts"):
    assert list((stage / folder).glob("*.ttf")), folder
print("Autorun package: no modules of its own in system32/syswow64 but its FEX builds, fork-dlls as listed, "
      "setups and CPU exports against the DLL repository, NRO and settings passed")
