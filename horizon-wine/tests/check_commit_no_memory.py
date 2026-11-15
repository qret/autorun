#!/usr/bin/env python3
"""A commit the host has no memory for is answered no memory
(STATUS_NO_MEMORY), as Windows answers it, not access denied: Gloomwood's
loading thread was refused 17.6 MB with c0000022 ([HMAP] commit reservation
failed ... errno=12, [VAFAIL] ... status=0xc0000022) and then wrote through
the NULL. set_protection and set_vprot_failure_status are cut out of
dlls/ntdll/unix/virtual.c and run on the host against a set_vprot that fails
with each errno; horizon.c's failure of a reservation's commit must keep its
errno past its log line. Each of a few mutants must fail.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
virtual = (unix / 'virtual.c').read_text()
horizon = (unix / 'horizon.c').read_text()
work = Path(tempfile.mkdtemp(prefix='commit-no-memory-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'


def cut(text, start):
    body = text[text.index(start):]
    return body[:body.index('\n}\n') + 3]


def horizon_keeps_errno(text):
    branch = text[text.index('[HMAP] commit reservation failed'):]
    branch = branch[:branch.index('return -1;')]
    before = text[:text.index('[HMAP] commit reservation failed')]
    before = before[before.rindex('{'):]
    return 'int error = errno;' in before and 'errno = error;' in branch and 'prot, error );' in branch


harness = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
typedef unsigned int NTSTATUS, ULONG;
typedef unsigned long SIZE_T;
typedef unsigned char BYTE;
typedef int BOOL;
#define FALSE 0
#define STATUS_SUCCESS 0x00000000u
#define STATUS_ACCESS_DENIED 0xc0000022u
#define STATUS_NO_MEMORY 0xc0000017u
#define STATUS_INVALID_PAGE_PROTECTION 0xc0000045u
#define VPROT_READ 0x01
#define VPROT_WRITE 0x02
#define VPROT_EXEC 0x04
#define VPROT_WRITECOPY 0x08
#define VPROT_COMMITTED 0x20
#define SEC_IMAGE 0x1000000
struct file_view { unsigned int protect; };
static int host_error, host_fails;
static NTSTATUS get_vprot_flags( ULONG protect, unsigned int *vprot, int image )
{ (void)image; *vprot = protect; return 0; }
static int is_view_valloc( const struct file_view *view ) { (void)view; return 1; }
static BOOL set_vprot( struct file_view *view, void *base, SIZE_T size, BYTE vprot )
{
    (void)view; (void)base; (void)size; (void)vprot;
    if (!host_fails) return 1;
    errno = host_error;
    return FALSE;
}
CUT
int main(void)
{
    struct file_view view = { 0 };
    host_fails = 0;
    assert( set_protection( &view, (void *)0x10000, 0x1000, VPROT_READ | VPROT_WRITE ) == STATUS_SUCCESS );
    host_fails = 1;
    host_error = ENOMEM;
    assert( set_protection( &view, (void *)0x10000, 0x1000, VPROT_READ | VPROT_WRITE ) == STATUS_NO_MEMORY );
    host_error = EACCES;
    assert( set_protection( &view, (void *)0x10000, 0x1000, VPROT_READ | VPROT_WRITE ) == STATUS_ACCESS_DENIED );
    host_error = EINVAL;
    assert( set_protection( &view, (void *)0x10000, 0x1000, VPROT_READ | VPROT_WRITE ) == STATUS_ACCESS_DENIED );
    host_error = EPERM;
    assert( set_protection( &view, (void *)0x10000, 0x1000, VPROT_READ | VPROT_WRITE ) == STATUS_ACCESS_DENIED );
    puts( "Commit refusals: no memory for ENOMEM, access denied for the rest passed" );
    return 0;
}
'''


def run(name, text):
    tree = work / name
    tree.mkdir()
    source = harness.replace('CUT', cut(text, 'static NTSTATUS set_vprot_failure_status(') +
                             cut(text, 'static NTSTATUS set_protection('))
    (tree / 'test.c').write_text(source)
    built = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            str(tree / 'test.c'), '-o', str(tree / 'test')], capture_output=True, text=True)
    assert not built.returncode, f'{name} does not build:\n{built.stderr}'
    return subprocess.run([str(tree / 'test')], capture_output=True, text=True)


result = run('original', virtual)
print(result.stdout, end='')
assert result.returncode == 0, result.stderr
assert horizon_keeps_errno(horizon)

mutants = {
    'ENOMEM still access denied': ('return error == ENOMEM ? STATUS_NO_MEMORY : STATUS_ACCESS_DENIED;',
                                   'return error == ENOMEM ? STATUS_ACCESS_DENIED : STATUS_ACCESS_DENIED;'),
    'every refusal no memory': ('return error == ENOMEM ? STATUS_NO_MEMORY : STATUS_ACCESS_DENIED;',
                                'return error ? STATUS_NO_MEMORY : STATUS_ACCESS_DENIED;'),
    'errno not asked': ('return set_vprot_failure_status( errno );', 'return set_vprot_failure_status( 0 );'),
}
for name, (old, new) in mutants.items():
    assert virtual.count(old) == 1, name
    result = run(name.replace(' ', '-'), virtual.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
for name, (old, new) in {
    'errno lost to the log line': ('                    errno = error;\n                    return -1;', '                    return -1;'),
}.items():
    assert horizon.count(old) == 1, name
    assert not horizon_keeps_errno(horizon.replace(old, new)), f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'Commit no-memory check passed; scratch in {work}')
