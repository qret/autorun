#!/usr/bin/env python3
"""Opens of a file for its security or attributes only, and SetFileSecurity on
the handle they give (dlls/ntdll/unix/horizon_file_access.h,
horizon_file_metadata_only and horizon_security_set_access; their use in
horizon.c's horizon_server_handle_create_file and
horizon_server_handle_set_security_object). Splinter Cell: Chaos Theory saved
no game: each open with READ_CONTROL|WRITE_DAC of a saved game the card
refused (c000000d, errno 5). Runs tests/horizon_file_access.c as it is and
makes sure each of a few mutants of the header fails it, then that horizon.c
falls back to a handle without a descriptor only after open() failed on a
regular file, counts no sharing for it and answers set_security_object.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
header = (unix / 'horizon_file_access.h').read_text()
test = (root / 'horizon-wine/tests/horizon_file_access.c').read_text()
horizon = (unix / 'horizon.c').read_text()
work = Path(tempfile.mkdtemp(prefix='metadata-open-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', f'-I{root / "include"}']

create = horizon[horizon.index('static int horizon_server_handle_create_file('):]
create = create[:create.index('\n}\n')]
fallback = create.index('horizon_file_metadata_only( request->access, flags )')
# After open() failed, not for a missing file, a regular file only, before
# the card's refusal becomes a sharing violation or an errno's status.
assert create.index('fd = open( filename, flags, 0666 );') < fallback
assert 'open_errno != ENOENT && horizon_file_metadata_only( request->access, flags ) &&' in create
assert '!stat( filename, &st ) && S_ISREG( st.st_mode )' in create
assert fallback < create.index('else if (open_errno == EIO && fsdevGetLastResult() == 0xe02)')
assert fallback > create.index('if (open_errno != EEXIST && (dir = opendir( filename )))')
assert 'entry->object->file_shared = !is_dir && fd != -1 && !horizon_is_null_fd( fd );' in create
security = horizon[horizon.index('static int horizon_server_handle_set_security_object('):]
security = security[:security.index('\n}\n')]
assert 'horizon_security_set_access( request->security_info )' in security
assert '(entry->object->file_access & needed) != needed' in security
assert 'HORIZON_STATUS_INVALID_HANDLE' in security
assert '#define HORIZON_REQ_SET_SECURITY_OBJECT 233' in horizon
assert 'HORIZON_REQ_SET_SECURITY_OBJECT == REQ_set_security_object' in horizon
assert ('        case HORIZON_REQ_SET_SECURITY_OBJECT:\n'
        '            status = horizon_server_handle_set_security_object( connection, message );\n') in horizon


def run(name, text):
    tree = work / name
    (tree / 'dlls/ntdll/unix').mkdir(parents=True)
    (tree / 'horizon-wine/tests').mkdir(parents=True)
    (tree / 'dlls/ntdll/unix/horizon_file_access.h').write_text(text)
    (tree / 'horizon-wine/tests/horizon_file_access.c').write_text(test)
    built = subprocess.run([cc, *flags, str(tree / 'horizon-wine/tests/horizon_file_access.c'), '-o', str(tree / 'test')],
                           capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', header)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr

mutants = {
    'reading taken for metadata': ('(0x0001u | 0x0002u | 0x0004u | 0x0020u | 0x00010000u)',
                                   '(0x0002u | 0x0004u | 0x0020u | 0x00010000u)'),
    'appending taken for metadata': ('(0x0001u | 0x0002u | 0x0004u | 0x0020u | 0x00010000u)',
                                     '(0x0001u | 0x0002u | 0x0020u | 0x00010000u)'),
    'deleting taken for metadata': ('(0x0001u | 0x0002u | 0x0004u | 0x0020u | 0x00010000u)',
                                    '(0x0001u | 0x0002u | 0x0004u | 0x0020u)'),
    'generic rights not mapped': ('    unsigned int mapped = horizon_file_map_access( access );\n\n    /* FILE_READ_DATA',
                                  '    unsigned int mapped = access;\n\n    /* FILE_READ_DATA'),
    'truncation taken': ('    return !(flags & (O_TRUNC | O_EXCL));', '    return !(flags & O_EXCL);'),
    'DACL without WRITE_DAC': ('if (security_info & 0x4u) access |= 0x00040000u;', 'if (security_info & 0x4u) access |= 0;'),
    'owner without WRITE_OWNER': ('(0x1u | 0x2u | 0x10u)', '(0x2u | 0x10u)'),
    'SACL with WRITE_DAC': ('access |= 0x01000000u;', 'access |= 0x00040000u;'),
}
for name, (old, new) in mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Metadata-only opens check passed; scratch in {work}')
