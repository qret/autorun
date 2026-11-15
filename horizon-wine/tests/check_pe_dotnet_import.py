#!/usr/bin/env python3
"""Whether a game uses .NET before it starts (launcher_pe_imports, source/launcher_pe.h):
its .exe imports mscoree.dll, in the import table or the delay-load one (both
kinds of delay-load descriptor), in PE32 and PE32+, by any case of the name, a
name at the very end of its section too; and not for an exe without it, a name
that only looks like it, or tables pointing outside the file. Then each mutant of
the code must fail the same run."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

source = Path(__file__).resolve().parents[1] / 'source'
header = (source / 'launcher_pe.h').read_text()
compiler = os.environ.get('CC', 'cc')
BASE, VA, RAW, SIZE = 0x400000, 0x1000, 0x200, 0x200


def image(imports=(), delay=(), old_delay=False, pe64=False, name_at_end=None, import_rva=None):
    """One section at VA holding the descriptors at +0, the delay ones at +0x80, names from +0x100."""
    section = bytearray(SIZE)
    names, cursor = {}, 0x100
    for name in (*imports, *delay):
        names[name] = cursor
        section[cursor:cursor + len(name) + 1] = name.encode() + b'\0'
        cursor += 0x20
    if name_at_end:
        offset = SIZE - len(name_at_end) - 1
        names[name_at_end] = offset
        section[offset:SIZE] = name_at_end.encode() + b'\0'
        imports = (*imports, name_at_end)
    for i, name in enumerate(imports):
        struct.pack_into('<5I', section, i * 20, 0, 0, 0, VA + names[name], 0)
    for i, name in enumerate(delay):
        rva = VA + names[name]
        struct.pack_into('<8I', section, 0x80 + i * 32, 0 if old_delay else 1, BASE + rva if old_delay else rva,
                         0, 0, 0, 0, 0, 0)
    optional = bytearray(240 if pe64 else 224)
    struct.pack_into('<H', optional, 0, 0x20b if pe64 else 0x10b)
    if pe64:
        struct.pack_into('<Q', optional, 24, BASE)
    else:
        struct.pack_into('<I', optional, 28, BASE)
    directories = 112 if pe64 else 96
    struct.pack_into('<I', optional, directories - 4, 16)
    if imports or import_rva:
        struct.pack_into('<II', optional, directories + 8, import_rva or VA, 20 * (len(imports) + 1))
    if delay:
        struct.pack_into('<II', optional, directories + 13 * 8, VA + 0x80, 32 * (len(delay) + 1))
    nt = b'PE\0\0' + struct.pack('<HHIIIHH', 0x8664 if pe64 else 0x14c, 1, 0, 0, 0, len(optional), 0x102)
    section_header = b'.rdata\0\0' + struct.pack('<IIIIIIHHI', SIZE, VA, SIZE, RAW, 0, 0, 0, 0, 0x40000040)
    dos = bytearray(64)
    dos[0:2] = b'MZ'
    struct.pack_into('<I', dos, 0x3c, 64)
    headers = bytes(dos) + nt + bytes(optional) + section_header
    return headers + bytes(RAW - len(headers)) + bytes(section)


CASES = [
    ('mscoree', image(imports=('KERNEL32.dll', 'mscoree.dll')), 1),
    ('upper-case', image(imports=('MSCOREE.DLL',)), 1),
    ('none', image(imports=('KERNEL32.dll', 'USER32.dll')), 0),
    ('delay', image(imports=('KERNEL32.dll',), delay=('d3d9.dll', 'mscoree.dll')), 1),
    ('old-delay', image(imports=('KERNEL32.dll',), delay=('mscoree.dll',), old_delay=True), 1),
    ('pe64', image(imports=('KERNEL32.dll', 'mscoree.dll'), pe64=True), 1),
    ('pe64-delay', image(delay=('mscoree.dll',), pe64=True), 1),
    ('end-of-section', image(imports=('KERNEL32.dll',), name_at_end='mscoree.dll'), 1),
    ('look-alike', image(imports=('xmscoree.dll', 'mscoree.dll.bak', 'mscoree')), 0),
    ('outside', image(import_rva=0x9000), 0),
    ('not-pe', b'MZ' + bytes(200), 0),
]

HARNESS = r'''
#include "launcher_pe.h"
int main( int argc, char **argv )
{
    int i;
    for (i = 1; i < argc; i++)
    {
        struct launcher_pe pe;
        int uses = 0;
        if (launcher_pe_open( &pe, argv[i] )) { uses = launcher_pe_imports( &pe, "mscoree.dll" ); launcher_pe_close( &pe ); }
        printf( "%d\n", uses );
    }
    return 0;
}
'''


def run(text, tmp):
    (tmp / 'launcher_pe.h').write_text(text)
    (tmp / 'harness.c').write_text(HARNESS)
    subprocess.run([compiler, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(tmp), str(tmp / 'harness.c'), '-o', str(tmp / 'harness')], check=True)
    paths = []
    for name, data, _ in CASES:
        (tmp / f'{name}.exe').write_bytes(data)
        paths.append(str(tmp / f'{name}.exe'))
    out = subprocess.run([str(tmp / 'harness'), *paths], capture_output=True, text=True, check=True).stdout.split()
    return [name for (name, _, expected), got in zip(CASES, out) if int(got) != expected]


with tempfile.TemporaryDirectory(prefix='pe-dotnet-') as temporary:
    tmp = Path(temporary)
    (tmp / 'real').mkdir()
    if wrong := run(header, tmp / 'real'):
        sys.exit(f'FAIL: {wrong}')
    print('mscoree.dll import found in import and delay-load tables, PE32 and PE32+, and nowhere else')
    mutants = [
        ('for (t = 0; t < 2; t++)', 'for (t = 0; t < 1; t++)', 'no delay-load table'),
        ('if (!strcasecmp( name, dll )) return 1;', 'if (!strcmp( name, dll )) return 1;', 'the name in one case only'),
        ('name_rva -= pe->image_base;', '', 'old delay-load descriptors'),
        ('if (section->raw_size - (name_rva - section->va) < length)', 'if (0)', 'a name at the end of its section'),
        ('pe->delay_import_rva = launcher_u32( nt + 24 + directories_offset + 13 * 8 );', '', 'the delay-load directory'),
    ]
    for i, (old, new, what) in enumerate(mutants):
        assert header.count(old) == 1, old
        folder = tmp / f'mutant{i}'
        folder.mkdir()
        if not run(header.replace(old, new), folder):
            sys.exit(f'FAIL: mutant "{what}" passed the test')
        print(f'mutant caught: {what}')
print('PASS: .NET import check')
