from pathlib import Path
import os
import struct
import subprocess
import tempfile
from zipfile import ZipFile, ZIP_DEFLATED

horizon_wine = Path(__file__).resolve().parents[1]
deps = Path(os.environ.get('AUTORUN_HOST_DEPS', '/tmp/autorun-host-deps/root/usr'))
managed = ['wine-nx-runtime.nro', 'drive_c/windows/system32/ntdll.dll',
           'drive_c/windows/system32/kernel32.dll', 'drive_c/windows/system32/kernelbase.dll',
           'drive_c/windows/system32/winebox64ec.dll', 'drive_c/windows/syswow64/ntdll.dll',
           'drive_c/windows/syswow64/kernel32.dll', 'drive_c/windows/syswow64/kernelbase.dll',
           'drive_c/dxvk64/dxgi.dll']
preserved = ['config/launcher.txt', 'registry/user.reg', 'config/system.reg',
             'drive_c/users/Switch/save.dat', 'drive_c/windows/custom.ini']


def data(name, marker):
    if name.endswith('.nro'):
        result = bytearray(4096)
        result[16:20] = b'NRO0'
        struct.pack_into('<I', result, 24, len(result))
        result[128:128 + len(marker)] = marker
        return bytes(result)
    return marker + name.encode()


with tempfile.TemporaryDirectory(prefix='autorun-runtime-update-') as temporary:
    temporary = Path(temporary)
    executable = temporary / 'test'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror',
               '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    if deps.is_dir():
        command += ['-I' + str(deps / 'include'), '-L' + str(deps / 'lib/aarch64-linux-gnu'),
                    '-Wl,-rpath,' + str(deps / 'lib/aarch64-linux-gnu')]
    command += [str(horizon_wine / 'tests/autorun_install.c'), '-lminizip', '-lz', '-Wl,--wrap=rename', '-o', str(executable)]
    subprocess.run(command, check=True)
    environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=1:halt_on_error=1', UBSAN_OPTIONS='halt_on_error=1')
    archive_path = temporary / 'full-update.zip'
    with ZipFile(archive_path, 'w', ZIP_DEFLATED) as archive:
        for name in managed + preserved:
            archive.writestr('switch/wine/' + name, data(name, b'new'))
        archive.writestr('switch/wine/autorun-fork-qret.txt', b'qret/autorun')
    # The fork's runtime-only archive (no Windows modules: the DLL repository
    # brings them) and the authors' archive, which has no fork marker.
    runtime_only = temporary / 'runtime-only.zip'
    with ZipFile(runtime_only, 'w', ZIP_DEFLATED) as archive:
        archive.writestr('switch/wine/wine-nx-runtime.nro', data('wine-nx-runtime.nro', b'new'))
        archive.writestr('switch/wine/autorun-fork-qret.txt', b'qret/autorun')
    foreign = temporary / 'authors.zip'
    with ZipFile(foreign, 'w', ZIP_DEFLATED) as archive:
        for name in managed:
            archive.writestr('switch/wine/' + name, data(name, b'new'))
    for archive, mode, expect in ((runtime_only, 0, b'new'), (foreign, 2, b'old')):
        root = temporary / ('runtime-only' if mode == 0 else 'authors')
        for name in managed + preserved:
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data(name, b'old'))
        subprocess.run([str(executable), str(root), str(archive), str(mode)], check=True, env=environment)
        nro = 'wine-nx-runtime.nro'
        assert (root / nro).read_bytes() == data(nro, expect), archive.name
        for name in managed[1:] + preserved:
            assert (root / name).read_bytes() == data(name, b'old'), (archive.name, name)
        assert not (root / 'updates/transaction/journal').exists()
    for failure in (0, 1):
        root = temporary / ('rollback' if failure else 'install')
        for name in managed + preserved:
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data(name, b'old'))
        subprocess.run([str(executable), str(root), str(archive_path), str(failure)], check=True, env=environment)
        for name in managed:
            assert (root / name).read_bytes() == data(name, b'old' if failure else b'new'), name
        for name in preserved:
            assert (root / name).read_bytes() == data(name, b'old'), name
        assert not (root / 'updates/transaction/journal').exists()
    print('app update: NRO and DLLs refreshed; settings, registry and saves preserved; rollback restored originals; '
          'a runtime-only fork archive installs; an archive without the fork marker is refused')
