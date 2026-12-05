#!/usr/bin/env python3
"""A second open of a file the card refuses because it is open for writing
(FS result 0xe02) takes a dup() of a descriptor one of our handles holds on
it (dlls/ntdll/unix/horizon_file_access.h, horizon_file_fd_serves; its use in
horizon.c's horizon_server_handle_create_file). Mewgenics keeps its save open
read-write in SQLite and opens it again read-only to copy it: c0000043, and
the copy crashed.

Runs tests/horizon_file_access.c as it is and makes sure each of a few mutants
of the header fails it; then that horizon.c lends a descriptor only after
Windows' sharing check passed and open() failed with 0xe02, only one of a
handle on the same path that can serve the open, and answers a sharing
violation without one. Each mutant of that code must fail those checks.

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
work = Path(tempfile.mkdtemp(prefix='file-share-writer-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', f'-I{root / "include"}']

LOOP = ('                    if (object->type != HORIZON_SERVER_OBJECT_FILE || !object->file_shared ||\n'
        '                        object->file_fd == -1 || !object->file_name ||\n'
        '                        !horizon_unix_path_equal( object->file_name, filename ) ||\n'
        '                        !horizon_file_fd_serves( object->file_access, access, flags ))\n'
        '                        continue;\n'
        '                    fd = dup( object->file_fd );\n')


def create_checks(text):
    """What horizon_server_handle_create_file must do; a list of what it does not."""
    failures = []
    create = text[text.index('static int horizon_server_handle_create_file('):]
    create = create[:create.index('\n}\n')]

    def need(ok, what):
        if not ok:
            failures.append(what)

    branch = create.find('else if (open_errno == EIO && open_result == 0xe02)')
    need(branch != -1, 'no branch for the card refusing 0xe02')
    need(create.count('dup( object->file_fd )') == 1, 'a descriptor lent in more places than one')
    lend = create.find('dup( object->file_fd )')
    need(branch != -1 and lend > branch, 'a descriptor lent outside the 0xe02 branch')
    need(create.find('horizon_file_sharing_violation(') < create.find('fd = open( filename, flags, 0666 );') < lend,
         'a descriptor lent before Windows\' sharing check and the open')
    need(LOOP in create, 'a descriptor lent from a handle on another path, without one, or one that cannot serve')
    need('unsigned int access = horizon_file_map_access( request->access );' in create[branch:lend],
         'the access asked for not mapped as the handle\'s is')
    need('for (other = horizon_server_handles; other && fd == -1; other = other->next)' in create,
         'more than one descriptor taken')
    tail = create[lend:]
    need('pthread_mutex_unlock( &horizon_server_objects_mutex );\n'
         '                if (fd == -1) reply.header.error = HORIZON_STATUS_SHARING_VIOLATION;' in tail,
         'no sharing violation when no descriptor serves')
    need('horizon_report_shared_descriptor( filename, request );' in tail and
         'if (!(stored_name = strdup( filename ))) reply.header.error = HORIZON_STATUS_NO_MEMORY;' in tail,
         'a lent descriptor neither reported nor named')
    # The handle made from it is shared like any opened one, so the next open
    # sees it and Windows' sharing counts it.
    need('entry->object->file_shared = !is_dir && fd != -1 && !horizon_is_null_fd( fd );' in create,
         'a handle on a lent descriptor not counted for sharing')
    need('pthread_mutex_lock( &horizon_server_objects_mutex );\n'
         '                for (other = horizon_server_handles;' in create, 'the handles walked without their lock')
    return failures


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
assert 'descriptors shared past the card\'s refusal passed' in result.stdout
failures = create_checks(horizon)
assert not failures, failures
print('horizon.c: a descriptor is lent only past the sharing check, for 0xe02, by a handle that serves passed')

header_mutants = {
    'read-only served for writing': ('    if (need == O_WRONLY) return have != O_RDONLY;\n',
                                     '    if (need == O_WRONLY) return 1;\n'),
    'write-only served for reading': ('    if (need == O_RDONLY) return have != O_WRONLY;\n',
                                      '    if (need == O_RDONLY) return 1;\n'),
    'read-write from half a descriptor': ('    return have == O_RDWR;\n}', '    return 1;\n}'),
    'truncation shared': ('    if (flags & (O_TRUNC | O_EXCL)) return 0;\n    if ((have & O_APPEND)',
                          '    if (flags & O_EXCL) return 0;\n    if ((have & O_APPEND)'),
    'exclusive create shared': ('    if (flags & (O_TRUNC | O_EXCL)) return 0;\n    if ((have & O_APPEND)',
                                '    if (flags & O_TRUNC) return 0;\n    if ((have & O_APPEND)'),
    'append-only mixed': ('    if ((have & O_APPEND) != (need & O_APPEND)) return 0;\n', ''),
}
for name, (old, new) in header_mutants.items():
    assert header.count(old) == 1, name
    result = run(name.replace(' ', '-'), header.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')

horizon_mutants = {
    'any descriptor lent': ('                        !horizon_unix_path_equal( object->file_name, filename ) ||\n'
                            '                        !horizon_file_fd_serves( object->file_access, access, flags ))\n',
                            '                        !horizon_unix_path_equal( object->file_name, filename ))\n'),
    'another path lent': ('                        !horizon_unix_path_equal( object->file_name, filename ) ||\n'
                          '                        !horizon_file_fd_serves(',
                          '                        !horizon_file_fd_serves('),
    'refusal kept': ('                if (fd == -1) reply.header.error = HORIZON_STATUS_SHARING_VIOLATION;\n'
                     '                else\n',
                     '                reply.header.error = HORIZON_STATUS_SHARING_VIOLATION;\n'
                     '                if (0)\n'),
    'no answer without one': ('                if (fd == -1) reply.header.error = HORIZON_STATUS_SHARING_VIOLATION;\n'
                              '                else\n',
                              '                if (fd == -1) {}\n                else\n'),
    'not reported': ('                    horizon_report_shared_descriptor( filename, request );\n', ''),
    'lock not taken': ('                pthread_mutex_lock( &horizon_server_objects_mutex );\n'
                       '                for (other = horizon_server_handles; other && fd == -1;',
                       '                for (other = horizon_server_handles; other && fd == -1;'),
    'every match taken': ('other && fd == -1; other = other->next)', 'other; other = other->next)'),
}
for name, (old, new) in horizon_mutants.items():
    assert horizon.count(old) == 1, name
    assert create_checks(horizon.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Descriptors shared past the card\'s refusal check passed; scratch in {work}')
