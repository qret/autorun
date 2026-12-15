#!/usr/bin/env python3
"""Run the fork's own Windows modules and FEX choice as built for Horizon
(dlls/ntdll/unix/horizon_fork_dlls.h): the list fork-dlls/fork-dlls.txt is
read (a damaged one, one without the runtime's commit, a module of the wrong
size, or one needing the fork's FEX without it, gives nothing); an open of
C:\\windows\\system32\\<listed name> for reading gets the fork's file and says
so once in the log (file.c, horizon_fork_dll_redirect), an open that may
write keeps the DLL repository's; a 32-bit game outside the alias window runs
the fork's FEX when the file is there and the fork's modules are on for it
(runtime.c, runtime_choose_fex_fork), and a 64-bit one under FEX the fork's
ARM64EC FEX on the same terms (runtime_choose_fex_arm64ec_fork), named to
ntdll in the registry (runtime_prepare_arm64ec); 32-bit threads are suspended
through the fork's wow64.dll only when it really was opened from fork-dlls and
the FEX is the fork's (runtime_wow64_suspend_choose). system32's ntdll.dll is
the fork's for a 64-bit game with fork-ntdll.txt in its folder only, mapped by
its path in fork-dlls with the DLL repository's in its place when it does not
load (runtime_prepare_arm64ec); without the marker it is not even looked at,
and a 32-bit ntdll.dll is never taken. Now the package's list has no
ntdll.dll (build-fork-dlls.sh builds it only with WINE_NX_FORK_NTDLL=1), and
a game with fork-ntdll.txt gets one line that this build has none.

Then each of a few mutants of that code must fail the same test."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
header = (root / 'dlls/ntdll/unix/horizon_fork_dlls.h').read_text()
file_c = (root / 'dlls/ntdll/unix/file.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
loader = (root / 'dlls/ntdll/loader.c').read_text()
virtual = (root / 'dlls/ntdll/unix/virtual.c').read_text()
horizon = (root / 'dlls/ntdll/unix/horizon.c').read_text()
signal = (root / 'dlls/ntdll/unix/signal_arm64.c').read_text()
settings = (root / 'horizon-wine/source/launcher_settings.h').read_text()


def function(source, name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


# Where the code sits: each check comes before what it guards.
create = function(file_c, 'NTSTATUS WINAPI NtCreateFile')
assert create.index('get_nt_and_unix_names(') < create.index('horizon_cdrom_open_status(') < \
    create.index('horizon_fork_dll_redirect( &unix_name, access, disposition, options )') < \
    create.index('open_unix_file(')
assert 'if (!status && !created && horizon_fork_dlls.count)' in create
main = runtime[runtime.index('main_image_info.Machine = target_machine;'):]
assert main.index('runtime_fex_fork = runtime_choose_fex_fork( target_machine );') < \
    main.index('runtime_fex_fork ? WINE_SYSTEM_DIR "/" RUNTIME_FEX_FORK_DLL :') < \
    main.index('runtime_fork_dlls_prepare( runtime_fork_dlls && runtime_fork_game, '
               'runtime_fex_window || runtime_fex_fork,\n                               target_machine );') < \
    main.index('if (runtime_fork_ntdll && runtime_fork_dll_index( "system32/ntdll.dll" ) < 0)')
# The debugging ntdll.dll is built only when asked, and a game with
# fork-ntdll.txt gets one line that this build has none, before the other reasons.
build_fork = (root / 'horizon-wine/tools/build-fork-dlls.sh').read_text()
default_modules = build_fork[build_fork.index('modules="'):build_fork.index('"\n', build_fork.index('modules="') + 9)]
assert 'ntdll.dll' not in default_modules, 'build-fork-dlls.sh builds the debugging ntdll.dll by default'
assert 'if [ "${WINE_NX_FORK_NTDLL:-0}" = 1 ]; then' in build_fork
assert main.index('if (runtime_fork_ntdll && runtime_fork_ntdll_listed < 0)') < \
    main.index("but this build has no ntdll.dll of the fork's") < \
    main.index('else if (runtime_fork_ntdll && runtime_fork_dll_index( "system32/ntdll.dll" ) < 0)')
assert 'if (runtime_fork_ntdll && runtime_fork_ntdll_listed > 0)' in runtime, \
    'the [HEAPTRAP] line comes without the module'
# The marker is read before the list (main parses the game's folder first).
assert runtime.index('"%.*sfork-ntdll.txt"') < runtime.index('main_image_info.Machine = target_machine;')
assert 'runtime_fork_ntdll = length > 0 && (size_t)length < sizeof(marker) && !access( marker, F_OK );' in runtime
start = function(runtime, 'static NTSTATUS runtime_start_wow64')
assert start.index('runtime_fex_window ? 2 : runtime_fex_fork ? 3 : runtime_fex );') < \
    start.index('runtime_wow64_suspend_choose();') < start.index('map_pe_image( WINE_NX_RUNTIME_SYSWOW64')
assert 'runtime_fork_dlls = config_bool( "fork-dlls", 1, "no-fork-dlls.txt", 1 );' in runtime
assert 'runtime_fork_game = settings.fork_dlls;' in runtime and '"%.*sno-fork-dlls.txt"' in runtime
assert 'settings->fork_dlls = launcher_setting_state( kv, "fork-dlls" ) != 0;' in settings
assert 'launcher_kv_set( kv, "fork-dlls", settings->fork_dlls ? NULL : "0" )' in settings
prepare_wow64 = function(loader, 'NTSTATUS wine_nx_loader_prepare_wow64')
assert 'fex == 3 ? L"libwow64fex-fork.dll" : fex == 2 ? L"libwow64fex-window.dll" :' in prepare_wow64
assert '{ "libwow64fex-fork.dll", wine_nx_fex_unix_funcs },' in virtual
# The ARM64EC FEX: chosen before its path is checked and before ntdll is told
# its name, which it reads from the registry into a 64-character path
# (loader.c, load_arm64ec_module) after the runtime copied it into cpu_name.
assert '{ "libarm64ecfex-fork.dll", wine_nx_fex_unix_funcs },' in virtual
assert '#define RUNTIME_FEX_ARM64EC_FORK_DLL "libarm64ecfex-fork.dll"' in runtime
assert main.index('runtime_fex_arm64ec_fork = runtime_choose_fex_arm64ec_fork( target_machine );') < \
    main.index('(runtime_fex_arm64ec_fork ? WINE_SYSTEM_DIR "/" RUNTIME_FEX_ARM64EC_FORK_DLL :') < \
    main.index('runtime_fex_arm64ec_fork ? "FEX-2611.1, fork build (" RUNTIME_FEX_ARM64EC_FORK_DLL ")" :') < \
    main.index('status = runtime_prepare_arm64ec();')
arm64ec = function(runtime, 'static NTSTATUS runtime_prepare_arm64ec')
assert arm64ec.index('wine_nx_load_apiset_dll();') < arm64ec.index("/* The fork's build of ntdll.dll") < \
    arm64ec.index('log_line( "[AMD64] ARM64EC ntdll=%p status=%08x", ntdll, status );')
assert 'runtime_fex_arm64ec_fork ? RUNTIME_FEX_ARM64EC_FORK_DLL : "libarm64ecfex.dll";' in arm64ec
assert 'WCHAR cpu_name[32];' in arm64ec and len('libarm64ecfex-fork.dll') < 32
# An early build ran the DLL repository's ntdll.dll for the fork's:
# the loader keeps a fork module before it swaps a builtin, and the runtime
# says whether the image it got is the fork's file.
unix_loader = (root / 'dlls/ntdll/unix/loader.c').read_text()
builtin = function(unix_loader, 'NTSTATUS load_builtin( struct pe_mapping_info *pe_mapping')
assert builtin.index('horizon_fork_dlls_find_nt( &horizon_fork_dlls,') < builtin.index('return STATUS_IMAGE_ALREADY_LOADED;') < \
    builtin.index('if (pe_mapping->image.wine_builtin)')
# The log says once a module that the fork's module is the one kept and
# run, where the loader keeps it (the others have no runtime_image_is_file).
assert builtin.index('horizon_fork_dlls_find_nt( &horizon_fork_dlls,') < \
    builtin.index('"[FORKDLL] %s kept: the fork\'s module runs"') < \
    builtin.index('wine_nx_runtime_trace( line );') < builtin.index('return STATUS_IMAGE_ALREADY_LOADED;')
assert 'if (!(__atomic_fetch_or( &said, bit, __ATOMIC_RELAXED ) & bit) && &wine_nx_runtime_trace)' in builtin
# Both user32.dll builds are in the list the build writes.
build_script = (root / 'horizon-wine/tools/build-fork-dlls.sh').read_text()
assert 'system32:dlls/user32/aarch64-windows/user32.dll:\n' in build_script
assert 'syswow64:dlls/user32/i386-windows/user32.dll:\n' in build_script
# The 32-bit kernelbase.dll with GetOsSafeBootMode (autorunhq/autorun PR #116),
# and the 64-bit one too, for QueryPerformanceCounter without the
# system call (fast-qpc); the export is the function, not a stub.
assert 'syswow64:dlls/kernelbase/i386-windows/kernelbase.dll:\n' in build_script
# and its switch: on by default, the game's settings, then its folder's marker, before the list is read
main_rt = runtime[runtime.index('int main( int argc, char **argv )'):]
assert 'static int runtime_fork_kernelbase64 = 1;' in runtime
assert main_rt.count('runtime_fork_kernelbase64 = 1;') == 1
assert main_rt.index('runtime_fork_kernelbase64 = settings.fork_kernelbase64;') < \
    main_rt.index('"%.*sno-fork-kernelbase64.txt"') < main_rt.index('runtime_fork_dlls_prepare( runtime_fork_dlls')
assert 'system32:dlls/kernelbase/aarch64-windows/kernelbase.dll:\n' in build_script
kernelbase_spec = (root / 'dlls/kernelbase/kernelbase.spec').read_text()
assert '\n@ stdcall GetOsSafeBootMode(ptr)\n' in kernelbase_spec and '@ stub GetOsSafeBootMode' not in kernelbase_spec
safe_boot = function((root / 'dlls/kernelbase/memory.c').read_text(), 'BOOL WINAPI GetOsSafeBootMode( DWORD *flags )')
assert '*flags = 0;' in safe_boot and 'return TRUE;' in safe_boot
assert arm64ec.index('log_line( "[AMD64] ARM64EC ntdll=%p status=%08x", ntdll, status );') < \
    arm64ec.index('if (runtime_image_is_file( ntdll, WINE_NX_SHARED_ROOT "/" HORIZON_FORK_DLLS_FOLDER "/system32/ntdll.dll",')
load = function(loader, 'static void load_arm64ec_module')
assert r'WCHAR module[64] = L"C:\\windows\\system32\\xtajit64.dll";' in load
assert len('C:\\windows\\system32\\' + 'libarm64ecfex-fork.dll') < 64
# The server lets a 32-bit thread be held and paused only with the fork's
# halves, and still never ends one from outside.
assert 'return horizon_server_is_wow64( object ) && !horizon_wow64_suspend_enabled;' in \
    function(horizon, 'static int horizon_server_wow64_locked')
terminate = function(horizon, 'static int horizon_server_handle_terminate_thread')
assert 'if (horizon_server_is_wow64( object ))' in terminate and 'horizon_server_wow64_locked' not in \
    terminate.replace('(horizon_server_wow64_locked)', '')
other = function(signal, '\nNTSTATUS horizon_wow64_other_context( HANDLE handle, ACCESS_MASK access, '
                         'WOW64_CPURESERVED **cpu, void **area )\n')
assert other.index('if (!horizon_wow64_suspend_enabled) return STATUS_NOT_IMPLEMENTED;') < \
    other.index('get_thread_context( handle, &context, &self, IMAGE_FILE_MACHINE_ARM64 );') < \
    other.index('*area = get_cpu_area( data, IMAGE_FILE_MACHINE_I386 );')
for name in ('NTSTATUS get_thread_wow64_context', 'NTSTATUS set_thread_wow64_context'):
    body = function(signal, name)
    assert body.index('== STATUS_NOT_IMPLEMENTED)') < body.index('horizon_wow64_other_context( handle,') < \
        body.index('if (status) return status;')

redirect = function(file_c, 'static void horizon_fork_dll_redirect')
prepare = function(runtime, 'static void runtime_fork_dlls_prepare')
choose = function(runtime, 'static int runtime_choose_fex_fork')
choose64 = function(runtime, 'static int runtime_choose_fex_arm64ec_fork')
index = function(runtime, 'static int runtime_fork_dll_index')
opened = function(runtime, 'static int runtime_fork_dll_opened')
choice = arm64ec[arm64ec.index("    /* The fork's build of ntdll.dll"):
                 arm64ec.index('    log_line( "[AMD64] ARM64EC ntdll=%p')]
suspend = function(runtime, 'static void runtime_wow64_suspend_choose')
plain_header = header.split('#define __WINE_HORIZON_FORK_DLLS_H', 1)[1].rsplit('#endif', 1)[0]

fixture = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef unsigned int ACCESS_MASK;
typedef unsigned int ULONG;
typedef unsigned short USHORT;
typedef void *HMODULE, *HANDLE;
typedef size_t SIZE_T;
typedef unsigned int NTSTATUS;
#define IMAGE_FILE_MACHINE_I386  0x014c
#define IMAGE_FILE_MACHINE_AMD64 0x8664
#define WINE_NX_SHARED_ROOT CARD
#define WINE_NX_RUNTIME_WINDOWS CARD "/drive_c/windows"
#define WINE_SYSTEM_DIR WINE_NX_RUNTIME_WINDOWS "/system32"
#define RUNTIME_FEX_FORK_DLL "libwow64fex-fork.dll"
#define RUNTIME_FEX_ARM64EC_FORK_DLL "libarm64ecfex-fork.dll"
#define AUTORUN_COMMIT "1c8f943f7c"

HEADER

static char logged[8192];
static void log_line( const char *format, ... )
{
    va_list args;
    size_t used = strlen( logged );

    va_start( args, format );
    vsnprintf( logged + used, sizeof(logged) - used, format, args );
    va_end( args );
    strncat( logged, "\n", sizeof(logged) - strlen( logged ) - 1 );
}
extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
void wine_nx_runtime_trace( const char *msg ) { log_line( "%s", msg ); }

struct horizon_fork_dlls horizon_fork_dlls;
unsigned int horizon_fork_dlls_opened;
int horizon_wow64_suspend_enabled;
static int runtime_fex, runtime_fex_window, runtime_fex_fork, runtime_fork_dlls, runtime_fork_game;
static int runtime_fork_ntdll, runtime_fork_ntdll_listed;
static int runtime_fork_kernelbase64 = 1;

REDIRECT
PREPARE
CHOOSE
ECPICK
INDEX
OPENED
SUSPEND

/* runtime_prepare_arm64ec's choice of ntdll.dll, with the mapping counted. */
static char image[4096];
static const char *mapped;
static unsigned int maps, unmaps;
static NTSTATUS map_fork_status, prepare_status;
static unsigned int map_pe_image( const char *path, void **module, SIZE_T *view_size )
{
    NTSTATUS status = strstr( path, "/fork-dlls/" ) ? map_fork_status : 0;

    mapped = path;
    maps++;
    *module = status ? NULL : image;
    *view_size = status ? 0 : sizeof(image);
    return status;
}
static NTSTATUS virtual_relocate_module( void *module ) { return module != image; }
static NTSTATUS wine_nx_prepare_arm64ec_ntdll( HMODULE module )
{
    NTSTATUS status = prepare_status;

    prepare_status = 0;
    return module == image ? status : 1;
}
#define NtCurrentProcess() ((HANDLE)~(size_t)0)
static NTSTATUS NtUnmapViewOfSection( HANDLE process, void *module )
{
    assert( module == image );
    unmaps++;
    return 0;
}
static NTSTATUS choose_ntdll(void)
{
    HMODULE ntdll = NULL;
    SIZE_T size;
    NTSTATUS status;
    int fork, took_fork = 0;

    maps = unmaps = 0;
CHOICE
    assert( !status == (ntdll == image) );
    /* the fork's file mapped and prepared is the one taken */
    assert( took_fork == (!status && fork >= 0 && (horizon_fork_dlls_opened & (1u << fork))) );
    return status;
}

static void put( const char *relative, const char *data, size_t size )
{
    char path[512], *slash;
    FILE *file;

    snprintf( path, sizeof(path), "%s/%s", CARD, relative );
    for (slash = strchr( path + strlen( CARD ) + 1, '/' ); slash; slash = strchr( slash + 1, '/' ))
    {
        *slash = 0;
        mkdir( path, 0777 );
        *slash = '/';
    }
    assert( (file = fopen( path, "wb" )) );
    assert( fwrite( data, 1, size, file ) == size || !size );
    fclose( file );
}

static void card_list( const char *text ) { put( "fork-dlls/fork-dlls.txt", text, strlen( text ) ); }

static char *open_as( const char *name, ACCESS_MASK access, ULONG disposition, ULONG options )
{
    char *unix_name = strdup( name );

    horizon_fork_dll_redirect( &unix_name, access, disposition, options );
    return unix_name;
}

int main( void )
{
    static const char list[] = "# built\r\ncommit 1c8f943f7c\r\nsystem32/wow64.dll 4096 fex\r\n";
    struct horizon_fork_dlls set;
    char *name, block[4096];
    int count;

    /* The list's lines. */
    assert( !horizon_fork_dlls_parse( list, sizeof(list) - 1, &set ) && set.count == 1 );
    assert( !strcmp( set.commit, "1c8f943f7c" ) && !strcmp( set.dlls[0].path, "system32/wow64.dll" ) );
    assert( set.dlls[0].size == 4096 && set.dlls[0].needs == HORIZON_FORK_DLL_NEEDS_FEX );
    assert( !horizon_fork_dlls_parse( "commit ab\nsyswow64/Quartz.DLL 7\n", 32, &set ) &&
            !strcmp( set.dlls[0].path, "syswow64/quartz.dll" ) && !set.dlls[0].needs );
    {
        static const char *bad[] = {
            "system32/wow64.dll 4096\n",                        /* no commit */
            "commit ab\nsystem64/wow64.dll 4096\n",             /* another folder */
            "commit ab\nsystem32/../wow64.dll 4096\n",          /* out of the folder */
            "commit ab\nsystem32/.. 4096\n",
            "commit ab\nsystem32/wow64.dll 0\n",                /* no size */
            "commit ab\nsystem32/wow64.dll 4096 box64\n",       /* an unknown need */
            "commit ab\nsystem32/wow64.dll 4096\nsystem32/WOW64.dll 4096\n",  /* twice */
            "commit a b\nsystem32/wow64.dll 4096\n",
            "commit ab\nsystem32/wow64.dll 99999999999999999999\n",
        };
        for (unsigned int i = 0; i < sizeof(bad) / sizeof(*bad); i++)
            assert( horizon_fork_dlls_parse( bad[i], strlen( bad[i] ), &set ) == -1 && !set.count && !set.commit[0] );
    }

    /* The module a Unix name opens. */
    assert( !horizon_fork_dlls_parse( list, sizeof(list) - 1, &set ) );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/windows/system32/wow64.dll" ) == 0 );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/Windows/System32//WOW64.DLL" ) == 0 );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/windows/syswow64/wow64.dll" ) < 0 );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/windows/system32/wow64.dll.bak" ) < 0 );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/windows/system32/wow64.dl" ) < 0 );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/windows/system32/x/wow64.dll" ) < 0 );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/game/system32/wow64.dll" ) < 0 );
    assert( horizon_fork_dlls_find( &set, CARD "/drive_c/windows", CARD "/drive_c/windowsx/system32/wow64.dll" ) < 0 );

    /* The module an NT name names, for the loader's builtin swap. */
    {
        static const char list2[] = "commit ab\nsystem32/wow64.dll 4096 fex\nsyswow64/dinput8.dll 4096\n";
#define NT(s) (const unsigned short *)u##s, sizeof(u##s) / 2 - 1
        assert( !horizon_fork_dlls_parse( list2, sizeof(list2) - 1, &set ) );
        assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\windows\\syswow64\\dinput8.dll") ) == 1 );
        assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\Windows\\SysWOW64\\DINPUT8.DLL") ) == 1 );
        assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\windows\\system32\\wow64.dll") ) == 0 );
        assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\Z:\\switch\\wine\\fork-dlls\\syswow64\\dinput8.dll") ) == 1 );
        assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\windows\\system32\\dinput8.dll") ) < 0 );
        assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\windows\\syswow64\\dinput8.dll.bak") ) < 0 );
        assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\windows\\syswow64\\dinput.dll") ) < 0 );
        assert( horizon_fork_dlls_find_nt( &set, NT("dinput8.dll") ) < 0 );
        /* By its Unix path too: every module the
         * open redirects has its Unix path for the section's name, and from
         * In earlier builds all but ntdll.dll were swapped for the DLL repository's
         * builtin -- combase.dll, dinput8.dll, dinput.dll and wow64.dll never
         * ran. From fork-dlls itself only. */
        assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/syswow64/dinput8.dll") ) == 1 );
        assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/wow64.dll") ) == 0 );
        assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/dinput8.dll") ) < 0 );
        assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/drive_c/game/dinput8.dll") ) < 0 );
        {
            static const char list3[] = "commit ab\nsystem32/wow64.dll 4096 fex\nsystem32/ntdll.dll 4096\n";
            assert( !horizon_fork_dlls_parse( list3, sizeof(list3) - 1, &set ) );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/ntdll.dll") ) == 1 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/wow64.dll") ) == 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\windows\\system32\\ntdll.dll") ) == 1 );
        }
        {
            static const char list4[] = "commit ab\nsystem32/combase.dll 4096\nsystem32/user32.dll 4096\n"
                                        "syswow64/user32.dll 4096\nsyswow64/dinput8.dll 4096\n"
                                        "syswow64/dinput.dll 4096\n";
            assert( !horizon_fork_dlls_parse( list4, sizeof(list4) - 1, &set ) );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/combase.dll") ) == 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/user32.dll") ) == 1 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/syswow64/user32.dll") ) == 2 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/syswow64/dinput8.dll") ) == 3 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/syswow64/dinput.dll") ) == 4 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/Fork-DLLs/System32/USER32.DLL") ) == 1 );
            assert( horizon_fork_dlls_find_nt( &set, NT("fork-dlls/system32/user32.dll") ) == 1 );
            assert( horizon_fork_dlls_find_nt( &set, NT("\\??\\C:\\windows\\system32\\user32.dll") ) == 1 );
            /* The DLL repository's file, or one of a game's, is not the fork's. */
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/drive_c/windows/system32/user32.dll") ) < 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/drive_c/windows/system32/combase.dll") ) < 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/xfork-dlls/system32/user32.dll") ) < 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dllsx/system32/user32.dll") ) < 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/game/system32/user32.dll") ) < 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/user32.dll.bak") ) < 0 );
            assert( horizon_fork_dlls_find_nt( &set, NT("sdmc:/switch/wine/fork-dlls/system32/dinput.dll") ) < 0 );
        }
#undef NT
        assert( !horizon_fork_dlls_parse( list, sizeof(list) - 1, &set ) );
    }

    /* Opens that only read. */
    assert( horizon_fork_dlls_read_only( 0x80100000u /* GENERIC_READ | SYNCHRONIZE */, 1, 0x20 ) );
    assert( horizon_fork_dlls_read_only( 0x120089u, 3, 0 ) );
    assert( !horizon_fork_dlls_read_only( 0x40000000u, 1, 0 ) );
    assert( !horizon_fork_dlls_read_only( 0x00010000u, 1, 0 ) );  /* DELETE */
    assert( !horizon_fork_dlls_read_only( 0x00000002u, 1, 0 ) );
    assert( !horizon_fork_dlls_read_only( 0x02000000u, 1, 0 ) );
    assert( !horizon_fork_dlls_read_only( 0x80000000u, 5, 0 ) );  /* FILE_OVERWRITE_IF */
    assert( !horizon_fork_dlls_read_only( 0x80000000u, 1, 0x1000 ) );
    assert( !horizon_fork_dlls_read_only( 0x80000000u, 1, 0x1 ) );

    /* No list on the card: nothing said, nothing replaced. */
    runtime_fork_dlls = 1;
    runtime_fork_game = 1;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && !logged[0] );
    name = open_as( CARD "/drive_c/windows/system32/wow64.dll", 0x80100000u, 1, 0x20 );
    assert( !strcmp( name, CARD "/drive_c/windows/system32/wow64.dll" ) );
    free( name );

    /* The list and its module. */
    memset( block, 'M', sizeof(block) );
    put( "fork-dlls/system32/wow64.dll", block, sizeof(block) );
    card_list( list );
    runtime_fork_dlls_prepare( 0, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "[FORKDLL] off for this game (fork-dlls=0" ) );
    logged[0] = 0;
    runtime_fork_dlls = 0;
    runtime_fork_dlls_prepare( 0, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "fork-dlls: false in settings.json" ) );
    runtime_fork_dlls = 1;
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 0, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "system32/wow64.dll needs the fork's FEX" ) );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( horizon_fork_dlls.count == 1 && strstr( logged, "[FORKDLL] system32/wow64.dll ready (4096 bytes" ) );

    /* Opens with the list in place. */
    logged[0] = 0;
    name = open_as( CARD "/drive_c/windows/System32/wow64.dll", 0x80100000u, 1, 0x20 );
    assert( !strcmp( name, CARD "/fork-dlls/system32/wow64.dll" ) );
    free( name );
    assert( !strcmp( logged, "[FORKDLL] system32/wow64.dll from fork-dlls\n" ) );
    name = open_as( CARD "/drive_c/windows/system32/wow64.dll", 0x80100000u, 1, 0x20 );
    assert( !strcmp( name, CARD "/fork-dlls/system32/wow64.dll" ) );
    free( name );
    assert( !strcmp( logged, "[FORKDLL] system32/wow64.dll from fork-dlls\n" ) );  /* said once */
    name = open_as( CARD "/drive_c/windows/system32/wow64.dll", 0xc0000000u, 1, 0 );
    assert( !strcmp( name, CARD "/drive_c/windows/system32/wow64.dll" ) );
    free( name );
    name = open_as( CARD "/drive_c/windows/system32/kernel32.dll", 0x80100000u, 1, 0x20 );
    assert( !strcmp( name, CARD "/drive_c/windows/system32/kernel32.dll" ) );
    free( name );

    /* What leaves the list unused. */
    card_list( "commit 0123456789\nsystem32/wow64.dll 4096 fex\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "of build 0123456789 and this runtime is 1c8f943f7c" ) );
    card_list( "commit 1c8f943f7c\nsystem32/wow64.dll 4097 fex\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "not the size the list has, 4097 bytes" ) );
    card_list( "commit 1c8f943f7c\nsyswow64/dsound.dll 10\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "syswow64/dsound.dll: missing, the list has 10 bytes" ) );
    put( "fork-dlls/syswow64/ntdll.dll", block, 4096 );
    card_list( "commit 1c8f943f7c\nsyswow64/ntdll.dll 4096\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "does not take ntdll.dll" ) );
    runtime_fork_ntdll = 1;
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_AMD64 );
    assert( !horizon_fork_dlls.count && strstr( logged, "syswow64/ntdll.dll: the runtime does not take ntdll.dll" ) );
    runtime_fork_ntdll = 0;

    /* system32's ntdll.dll: the fork's for a 64-bit game with fork-ntdll.txt only. */
    card_list( "commit 1c8f943f7c\nsystem32/ntdll.dll 4096\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 0, IMAGE_FILE_MACHINE_AMD64 );  /* no marker, and no file yet */
    assert( !horizon_fork_dlls.count &&
            strstr( logged, "system32/ntdll.dll: only for a game with fork-ntdll.txt in its folder" ) );
    assert( !choose_ntdll() && maps == 1 && !strcmp( mapped, CARD "/drive_c/windows/system32/ntdll.dll" ) );
    put( "fork-dlls/system32/ntdll.dll", block, 4096 );
    runtime_fork_ntdll = 1;
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 0, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "system32/ntdll.dll is for 64-bit games" ) );
    assert( !choose_ntdll() && maps == 1 && !strcmp( mapped, CARD "/drive_c/windows/system32/ntdll.dll" ) );
    card_list( "commit 1c8f943f7c\nsystem32/ntdll.dll 4097\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 0, IMAGE_FILE_MACHINE_AMD64 );
    assert( !horizon_fork_dlls.count && strstr( logged, "system32/ntdll.dll: not the size the list has, 4097" ) );
    card_list( "commit 1c8f943f7c\nsystem32/ntdll.dll 4096\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 0, IMAGE_FILE_MACHINE_AMD64 );
    assert( horizon_fork_dlls.count == 1 && strstr( logged, "[FORKDLL] system32/ntdll.dll ready (4096 bytes" ) );
    horizon_fork_dlls_opened = 0;
    logged[0] = 0;
    assert( !choose_ntdll() && maps == 1 && !strcmp( mapped, CARD "/fork-dlls/system32/ntdll.dll" ) );
    assert( strstr( logged, "[FORKDLL] ntdll.dll from fork-dlls (fork-ntdll.txt; system32/ntdll.dll, 4096 bytes, "
                            "build 1c8f943f7c)" ) );
    assert( runtime_fork_dll_opened( "system32/ntdll.dll" ) );
    /* a read of it by name gets the same file */
    name = open_as( CARD "/drive_c/windows/system32/ntdll.dll", 0x80100000u, 1, 0x20 );
    assert( !strcmp( name, CARD "/fork-dlls/system32/ntdll.dll" ) );
    free( name );
    /* the fork's does not load: the DLL repository's */
    horizon_fork_dlls_opened = 0;
    prepare_status = 0xc000007b;
    logged[0] = 0;
    assert( !choose_ntdll() && maps == 2 && unmaps == 1 && !strcmp( mapped, CARD "/drive_c/windows/system32/ntdll.dll" ) );
    assert( strstr( logged, "system32/ntdll.dll from fork-dlls did not load, status=c000007b" ) );
    assert( !runtime_fork_dll_opened( "system32/ntdll.dll" ) );
    map_fork_status = 0xc0000034;
    assert( !choose_ntdll() && maps == 2 && !unmaps && !strcmp( mapped, CARD "/drive_c/windows/system32/ntdll.dll" ) );
    map_fork_status = 0;
    runtime_fork_ntdll = 0;
    /* with the other modules: only the marker's game loses ntdll.dll's line */
    put( "fork-dlls/system32/wow64.dll", block, 4096 );
    card_list( "commit 1c8f943f7c\nsystem32/wow64.dll 4096 fex\nsystem32/ntdll.dll 4096\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_AMD64 );
    assert( horizon_fork_dlls.count == 1 && runtime_fork_dll_index( "system32/wow64.dll" ) == 0 &&
            runtime_fork_dll_index( "system32/ntdll.dll" ) < 0 );
    assert( runtime_fork_ntdll_listed == 1 );
    /* The package's list has no ntdll.dll: fork-ntdll.txt gets one line that this build has none. */
    card_list( "commit 1c8f943f7c\nsystem32/wow64.dll 4096 fex\n" );
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_AMD64 );
    assert( horizon_fork_dlls.count == 1 && runtime_fork_ntdll_listed == -1 );
    card_list( "commit 1c8f943f7c\nsystem32/wow64.dll 4096 fex\nsystem32\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( !horizon_fork_dlls.count && strstr( logged, "cannot be read" ) );

    /* The 64-bit kernelbase.dll left out alone by fork-kernelbase64=0 or
     * no-fork-kernelbase64.txt, with a line saying so; the 32-bit one and the
     * other modules stay the fork's. */
    put( "fork-dlls/system32/kernelbase.dll", block, 4096 );
    put( "fork-dlls/syswow64/kernelbase.dll", block, 4096 );
    card_list( "commit 1c8f943f7c\nsystem32/wow64.dll 4096 fex\nsystem32/kernelbase.dll 4096\n"
               "syswow64/kernelbase.dll 4096\n" );
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_AMD64 );
    assert( horizon_fork_dlls.count == 3 && runtime_fork_dll_index( "system32/kernelbase.dll" ) >= 0 );
    assert( !strstr( logged, "skipped" ) );
    runtime_fork_kernelbase64 = 0;
    logged[0] = 0;
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_AMD64 );
    assert( horizon_fork_dlls.count == 2 && runtime_fork_dll_index( "system32/kernelbase.dll" ) < 0 );
    assert( runtime_fork_dll_index( "syswow64/kernelbase.dll" ) >= 0 && runtime_fork_dll_index( "system32/wow64.dll" ) >= 0 );
    assert( strstr( logged, "[FORKDLL] system32/kernelbase.dll skipped by fork-kernelbase64=0 in its settings or "
                            "no-fork-kernelbase64.txt in its folder; the DLL repository's is used" ) );
    name = open_as( CARD "/drive_c/windows/system32/kernelbase.dll", 0x80100000u, 1, 0x20 );
    assert( !strcmp( name, CARD "/drive_c/windows/system32/kernelbase.dll" ) );
    free( name );
    runtime_fork_kernelbase64 = 1;

    /* The fork's FEX for a 32-bit game outside the window. */
    runtime_fex = 1;
    runtime_fex_window = 0;
    runtime_fork_dlls = runtime_fork_game = 1;
    logged[0] = 0;
    assert( !runtime_choose_fex_fork( IMAGE_FILE_MACHINE_I386 ) && strstr( logged, "no libwow64fex-fork.dll" ) );
    put( "drive_c/windows/system32/libwow64fex-fork.dll", block, 16 );
    assert( runtime_choose_fex_fork( IMAGE_FILE_MACHINE_I386 ) );
    assert( !runtime_choose_fex_fork( IMAGE_FILE_MACHINE_AMD64 ) );
    runtime_fex_window = 1;
    assert( !runtime_choose_fex_fork( IMAGE_FILE_MACHINE_I386 ) );
    runtime_fex_window = 0;
    runtime_fork_game = 0;
    assert( !runtime_choose_fex_fork( IMAGE_FILE_MACHINE_I386 ) );
    runtime_fork_game = 1;
    runtime_fork_dlls = 0;
    assert( !runtime_choose_fex_fork( IMAGE_FILE_MACHINE_I386 ) );
    runtime_fork_dlls = 1;
    runtime_fex = 0;
    assert( !runtime_choose_fex_fork( IMAGE_FILE_MACHINE_I386 ) );
    runtime_fex = 1;

    /* The fork's ARM64EC FEX for a 64-bit game, on the same terms. */
    logged[0] = 0;
    assert( !runtime_choose_fex_arm64ec_fork( IMAGE_FILE_MACHINE_AMD64 ) &&
            strstr( logged, "no libarm64ecfex-fork.dll on the card; the DLL repository's FEX" ) );
    assert( !runtime_choose_fex_arm64ec_fork( IMAGE_FILE_MACHINE_I386 ) );  /* the WoW64 one is there */
    put( "drive_c/windows/system32/libarm64ecfex-fork.dll", block, 16 );
    assert( runtime_choose_fex_arm64ec_fork( IMAGE_FILE_MACHINE_AMD64 ) );
    assert( !runtime_choose_fex_arm64ec_fork( IMAGE_FILE_MACHINE_I386 ) );
    assert( runtime_choose_fex_fork( IMAGE_FILE_MACHINE_I386 ) && !runtime_choose_fex_fork( IMAGE_FILE_MACHINE_AMD64 ) );
    runtime_fork_game = 0;
    assert( !runtime_choose_fex_arm64ec_fork( IMAGE_FILE_MACHINE_AMD64 ) );
    runtime_fork_game = 1;
    runtime_fork_dlls = 0;
    assert( !runtime_choose_fex_arm64ec_fork( IMAGE_FILE_MACHINE_AMD64 ) );
    runtime_fork_dlls = 1;
    runtime_fex = 0;
    assert( !runtime_choose_fex_arm64ec_fork( IMAGE_FILE_MACHINE_AMD64 ) );
    runtime_fex = 1;

    /* 32-bit suspension: the fork's wow64.dll opened and the fork's FEX. */
    card_list( list );
    runtime_fork_dlls_prepare( 1, 1, IMAGE_FILE_MACHINE_I386 );
    assert( horizon_fork_dlls.count == 1 );
    horizon_fork_dlls_opened = 0;
    runtime_fex_fork = 1;
    runtime_wow64_suspend_choose();
    assert( !horizon_wow64_suspend_enabled );
    free( open_as( CARD "/drive_c/windows/system32/wow64.dll", 0x80100000u, 1, 0x20 ) );
    logged[0] = 0;
    runtime_wow64_suspend_choose();
    assert( horizon_wow64_suspend_enabled && strstr( logged, "suspended through the fork's wow64.dll and FEX" ) );
    runtime_fex_fork = 0;
    runtime_wow64_suspend_choose();
    assert( !horizon_wow64_suspend_enabled );
    runtime_fex_window = 1;
    runtime_wow64_suspend_choose();
    assert( horizon_wow64_suspend_enabled );
    count = 0;
    (void)count;
    puts( "fork-dlls: list, opens, FEX choice (32- and 64-bit) and 32-bit suspension passed" );
    return 0;
}
'''


def build_source(parts):
    text = fixture
    for key, value in parts.items():
        text = text.replace(key, value)
    return text


parts = {'HEADER': plain_header, 'REDIRECT': redirect, 'PREPARE': prepare, 'CHOOSE': choose,
         'ECPICK': choose64, 'INDEX': index, 'OPENED': opened, 'SUSPEND': suspend, 'CHOICE': choice}
mutants = [
    ('a name compared with its case', 'HEADER',
     'while (*want && horizon_fork_dlls_lower( *have ) == *want)', 'while (*want && *have == *want)'),
    ('an NT name compared with its case', 'HEADER',
     'horizon_fork_dlls_lower( (char)c ) != *want', '(char)c != *want'),
    ('an NT name taken by its name alone', 'HEADER', "++slashes == 2) break;\n    if (slashes != 2)",
     "++slashes == 1) break;\n    if (slashes != 1)"),
    # the fork's ntdll.dll, mapped by its Unix path, swapped for the builtin
    ('a Unix path is no fork module', 'HEADER', " || name[start - 1] == '/')", ')'),
    # by its Unix path only ntdll.dll was kept, and the others never ran (now all of them run)
    ('the old filter back: only ntdll.dll by its Unix path', 'HEADER',
     "        size_t at = start;\n",
     '        size_t at = start;\n\n        if (name[start - 1] == \'/\' && strcmp( want, "system32/ntdll.dll" )) continue;\n'),
    ('a Unix path kept from any folder', 'HEADER',
     "    if (name[start - 1] == '/' && !horizon_fork_dlls_in_folder( name, start )) return -1;\n", ''),
    ('fork-dlls as the end of a longer folder name', 'HEADER',
     "return start == len + 1 || name[start - 2 - len] == '/';", 'return 1;'),
    ('a folder compared with its case', 'HEADER',
     'horizon_fork_dlls_lower( (char)c ) != folder[i]', '(char)c != folder[i]'),
    ('an open that deletes counts as reading', 'HEADER', "0x00010000u /* DELETE */ | ", ''),
    ('a list without a commit is taken', 'HEADER', '    if (!set->commit[0]) goto bad;\n', ''),
    ('a module of another size is taken', 'PREPARE', ' || (unsigned long long)st.st_size != dll->size', ''),
    ("another build's list is taken", 'PREPARE', 'if (strcmp( listed.commit, AUTORUN_COMMIT ))', 'if (0)'),
    ("a module needing the fork's FEX is taken without it", 'PREPARE',
     '(dll->needs & HORIZON_FORK_DLL_NEEDS_FEX) && !fork_fex', '!fork_fex && 0'),
    ('an open that writes is redirected', 'REDIRECT',
     '!horizon_fork_dlls_read_only( access, disposition, options ) ||', ''),
    ('the window game takes the fork FEX', 'CHOOSE', 'runtime_fex_window || ', ''),
    ('a 32-bit game takes the ARM64EC fork FEX', 'ECPICK', 'machine != IMAGE_FILE_MACHINE_AMD64 || ', ''),
    ('the ARM64EC fork FEX with fork-dlls=0', 'ECPICK', ' || !runtime_fork_game', ''),
    ('the ARM64EC fork FEX without its file', 'ECPICK',
     'if (!access( WINE_SYSTEM_DIR "/" RUNTIME_FEX_ARM64EC_FORK_DLL, R_OK )) return 1;', 'return 1;'),
    ("suspension without the fork's wow64.dll", 'SUSPEND',
     '&&\n                                    runtime_fork_dll_opened( "system32/wow64.dll" )', ''),
    ("system32's ntdll.dll taken for a 32-bit game", 'PREPARE',
     '!strcmp( dll->path, "system32/ntdll.dll" ) && machine != IMAGE_FILE_MACHINE_AMD64', '0'),
    ('a list without ntdll.dll not noted', 'PREPARE', '    runtime_fork_ntdll_listed = -1;\n', ''),
    ("system32's ntdll.dll taken without fork-ntdll.txt", 'PREPARE',
     '!strcmp( dll->path, "system32/ntdll.dll" ) && !runtime_fork_ntdll', '0'),
    ("the 64-bit kernelbase.dll kept with fork-kernelbase64=0", 'PREPARE',
     '!strcmp( dll->path, "system32/kernelbase.dll" ) && !runtime_fork_kernelbase64', '0'),
    ('fork-kernelbase64=0 takes the 32-bit kernelbase.dll too', 'PREPARE',
     '!strcmp( dll->path, "system32/kernelbase.dll" ) && !runtime_fork_kernelbase64',
     '!strcmp( strrchr( dll->path, \'/\' ) + 1, "kernelbase.dll" ) && !runtime_fork_kernelbase64'),
    ('the 32-bit ntdll.dll taken', 'PREPARE',
     ' && strcmp( dll->path, "system32/ntdll.dll" ))', ' && 0)'),
    ("the DLL repository's ntdll.dll not mapped when the fork's does not load", 'CHOICE',
     '            ntdll = NULL;\n', ''),
    ("the fork's ntdll.dll not noted as opened", 'CHOICE',
     '            __atomic_fetch_or( &horizon_fork_dlls_opened, 1u << fork, __ATOMIC_RELAXED );\n', ''),
    ("the fork's ntdll.dll view kept when it does not load", 'CHOICE',
     '            if (ntdll) NtUnmapViewOfSection( NtCurrentProcess(), ntdll );\n', ''),
]

compiler = os.environ.get('CC', 'clang')
with tempfile.TemporaryDirectory() as temp:
    temp = Path(temp)

    def run(source, name):
        card = temp / f'card-{name}'
        card.mkdir()
        c = temp / f'{name}.c'
        c.write_text(source)
        exe = temp / name
        built = subprocess.run([compiler, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                                '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                                f'-DCARD="{card}"', str(c), '-o', str(exe)], capture_output=True, text=True)
        if built.returncode:
            return 'build', built.stderr
        ran = subprocess.run([str(exe)], capture_output=True, text=True)
        return ran.returncode, ran.stdout + ran.stderr

    rc, out = run(build_source(parts), 'fork_dlls')
    print(out.strip())
    if rc != 0:
        sys.exit(f'FAIL: the fork-dlls test does not pass ({rc})')
    caught = 0
    for i, (what, part, old, new) in enumerate(mutants):
        assert parts[part].count(old) == 1, f'mutant "{what}": {old!r} is not in {part} once'
        mutated = dict(parts)
        mutated[part] = parts[part].replace(old, new)
        rc, out = run(build_source(mutated), f'mutant{i}')
        if rc == 'build':
            sys.exit(f'FAIL: mutant "{what}" does not build:\n{out}')
        if rc == 0:
            print(f'MISSED: mutant "{what}" passes the test')
        else:
            caught += 1
            print(f'caught: {what}')
    print(f'mutants caught: {caught} of {len(mutants)}')
    if caught != len(mutants):
        sys.exit('FAIL: a mutant passed')
print('PASS fork-dlls')
