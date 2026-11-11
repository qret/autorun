#!/usr/bin/env python3
"""Which processes DirectInput finds the pad among the HID devices in
(dlls/ntdll/unix/virtual.c, wine_nx_unix_lib_withheld): dinput and dinput8
are left without the Switch pad's unix table once the runtime has announced the
HID gamepad and windows.gaming.input.dll is loaded, in the 64-bit loader's list
or, in a WoW64 process, the 32-bit one; every other DLL and process keeps its
table. The functions are taken out of virtual.c as they are and run against
loader lists built here; then each of a few mutants must fail.

The scratch folders are left in a new temporary directory, named at the end."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
virtual = (root / 'dlls/ntdll/unix/virtual.c').read_text()
work = Path(tempfile.mkdtemp(prefix='dinput-hid-path-'))
cc = os.environ.get('CC') or shutil.which('clang') or 'cc'
flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-D__WINESRC__', '-DWINE_UNIX_LIB',
         '-D_WIN64', '-DWINBASEAPI=', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
         f'-I{root / "include"}']

# Every lookup of a static table asks first: the native one, and the WoW64 one
# by its two ways in.
assert virtual.count('wine_nx_unix_lib_withheld(') == 4, 'a table lookup does not ask'

harness = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include "windef.h"
#include "winternl.h"

/* In low memory with the 32-bit TEB, which WowTebOffset reaches. */
static TEB *test_teb;
#define NtCurrentTeb() (test_teb)
static int test_announced;

@CODE@

int wine_nx_hid_gamepad_announced( void ) { return test_announced; }

static PEB test_peb;
static PEB_LDR_DATA test_ldr;
static LDR_DATA_TABLE_ENTRY test_mods[3];

static void add64( int i, const WCHAR *name )
{
    LIST_ENTRY *head = &test_ldr.InLoadOrderModuleList, *entry = &test_mods[i].InLoadOrderLinks;
    RtlInitUnicodeString( &test_mods[i].BaseDllName, name );
    entry->Flink = head; entry->Blink = head->Blink;
    head->Blink->Flink = entry; head->Blink = entry;
}

/* RtlInitUnicodeString is ntdll's; the test has its own. */
void WINAPI RtlInitUnicodeString( UNICODE_STRING *str, const WCHAR *source )
{
    size_t n = 0;
    while (source[n]) n++;
    str->Length = n * 2; str->MaximumLength = n * 2 + 2; str->Buffer = (WCHAR *)source;
}

static void check( int dinput, int dinput8, int xinput )
{
    assert( wine_nx_unix_lib_withheld( "dinput.dll" ) == dinput );
    assert( wine_nx_unix_lib_withheld( "DINPUT8.DLL" ) == dinput8 );
    assert( wine_nx_unix_lib_withheld( "xinput1_3.dll" ) == xinput );
}

int main( void )
{
    struct low
    {
        TEB teb64;
        TEB32 teb;
        PEB32 peb;
        PEB_LDR_DATA32 ldr;
        struct wine_nx_ldr_entry32 mods[2];
        WCHAR names[2][32];
    } *low = mmap( NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0 );
    LIST_ENTRY32 *head32;
    int i;

    assert( low != MAP_FAILED && (ULONG_PTR)low < 0x80000000u );
    test_teb = &low->teb64;
    test_teb->Peb = &test_peb;
    test_peb.LdrData = &test_ldr;
    test_ldr.InLoadOrderModuleList.Flink = test_ldr.InLoadOrderModuleList.Blink = &test_ldr.InLoadOrderModuleList;
    add64( 0, u"ntdll.dll" );
    add64( 1, u"dinput8.dll" );

    /* No Windows.Gaming.Input: every process keeps the Switch pad. */
    test_announced = 1;
    check( 0, 0, 0 );
    /* Loaded, but the pad is not announced (keyboard and mouse): kept. */
    add64( 2, u"Windows.Gaming.Input.dll" );
    test_announced = 0;
    check( 0, 0, 0 );
    /* Loaded and announced: DirectInput finds the HID gamepad. */
    test_announced = 1;
    check( 1, 1, 0 );
    puts( "64-bit: only with windows.gaming.input.dll loaded and the pad announced passed" );

    /* A name that only begins the same is another DLL. */
    RtlInitUnicodeString( &test_mods[2].BaseDllName, u"windows.gaming.input.dll.mui" );
    check( 0, 0, 0 );

    /* WoW64: the 32-bit loader's list. */
    test_teb->WowTebOffset = (LONG)((char *)&low->teb - (char *)test_teb);
    low->teb.Peb = PtrToUlong( &low->peb );
    low->peb.LdrData = PtrToUlong( &low->ldr );
    head32 = &low->ldr.InLoadOrderModuleList;
    head32->Flink = head32->Blink = PtrToUlong( head32 );
    memcpy( low->names[0], u"kernel32.dll", sizeof(u"kernel32.dll") );
    memcpy( low->names[1], u"WINDOWS.GAMING.INPUT.DLL", sizeof(u"WINDOWS.GAMING.INPUT.DLL") );
    for (i = 0; i < 2; i++)
    {
        LIST_ENTRY32 *entry = &low->mods[i].InLoadOrderLinks;
        size_t n = 0;
        while (low->names[i][n]) n++;
        low->mods[i].BaseDllName.Length = n * 2;
        low->mods[i].BaseDllName.MaximumLength = n * 2 + 2;
        low->mods[i].BaseDllName.Buffer = PtrToUlong( low->names[i] );
        if (i == 1) continue;  /* added below */
        entry->Flink = PtrToUlong( head32 ); entry->Blink = head32->Blink;
        ((LIST_ENTRY32 *)ULongToPtr( head32->Blink ))->Flink = PtrToUlong( entry ); head32->Blink = PtrToUlong( entry );
    }
    check( 0, 0, 0 );
    {
        LIST_ENTRY32 *entry = &low->mods[1].InLoadOrderLinks;
        entry->Flink = PtrToUlong( head32 ); entry->Blink = head32->Blink;
        ((LIST_ENTRY32 *)ULongToPtr( head32->Blink ))->Flink = PtrToUlong( entry ); head32->Blink = PtrToUlong( entry );
    }
    check( 1, 1, 0 );
    test_announced = 0;
    check( 0, 0, 0 );
    puts( "WoW64: the 32-bit loader's list passed" );
    puts( "DirectInput HID path: withheld only where Windows.Gaming.Input needs it passed" );
    return 0;
}
'''


def extract(text):
    start = text.index('static BOOL wine_nx_unix_name_equal(')
    end = text.index('static NTSTATUS wine_nx_load_static_unix_lib(')
    return text[start:end]


def run(name, text):
    tree = work / name
    tree.mkdir()
    (tree / 'test.c').write_text(harness.replace('@CODE@', extract(text)))
    subprocess.run([cc, *flags, str(tree / 'test.c'), '-o', str(tree / 'test')], check=True)
    env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
    return subprocess.run([str(tree / 'test')], env=env, capture_output=True, text=True)


result = run('original', virtual)
print(result.stdout, end='')
assert result.returncode == 0, result.stdout + result.stderr

mutants = {
    'every process': ('    return wine_nx_module_loaded( "windows.gaming.input.dll" );\n}',
                      '    return TRUE;\n}'),
    'not announced too': ('    if (!wine_nx_hid_gamepad_announced || !wine_nx_hid_gamepad_announced()) return FALSE;\n', ''),
    'dinput8 kept': ('if (strcasecmp( name, "dinput.dll" ) && strcasecmp( name, "dinput8.dll" )) return FALSE;',
                     'if (strcasecmp( name, "dinput.dll" )) return FALSE;'),
    'no WoW64 list': ('    if (teb && teb->WowTebOffset)\n', '    if (0)\n'),
    'prefix matches': ('    if (!name || !name->Buffer || name->Length != count * sizeof(WCHAR)) return FALSE;',
                       '    if (!name || !name->Buffer || name->Length < count * sizeof(WCHAR)) return FALSE;'),
}
for name, (old, new) in mutants.items():
    assert virtual.count(old) == 1, name
    result = run(name.replace(' ', '-'), virtual.replace(old, new))
    assert result.returncode != 0, f'mutant survived: {name}'
    print(f'mutant fails as it should: {name}')
print(f'DirectInput HID path check passed; scratch in {work}')
