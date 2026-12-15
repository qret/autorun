/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Included by horizon.c with the server's wire and object definitions. */
#include <ctype.h>
#include <stdarg.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

/* The runtime's folder: system.reg and user.reg are in its registry/, the
 * classes the payload ships in config/. The host test uses a scratch folder. */
#ifndef HORIZON_REGISTRY_DIR
#include "horizon_runtime_paths.h"
#define HORIZON_REGISTRY_DIR WINE_NX_RUNTIME_ROOT "/"
#endif
#include "horizon_registry_paths.h"
#include "horizon_registry_fill.h"
#include "horizon_wic_registry.h"

static long long horizon_registry_now(void)
{
    return (long long)time(NULL) * 10000000 + HORIZON_REG_TICKS_1601_TO_1970;
}

/* The hive writer follows server/registry.c's save_all_subkeys, so its files
 * load in Wine and back through horizon_reg_load. This is server/unicode.c's
 * dump_strW: backslashes and the escape characters get a backslash, control
 * characters C or octal escapes, characters above ASCII \x escapes. */
static int horizon_registry_save_str( FILE *file, const unsigned short *str, unsigned int len,
                                      const char escape[2] )
{
    static const char escapes[] = ".......abtnvfr.............e....";
    int count = 0;

    for (len /= 2; len; str++, len--)
    {
        if (*str > 127)
        {
            if (len > 1 && str[1] < 128 && isxdigit( str[1] )) count += fprintf( file, "\\x%04x", *str );
            else count += fprintf( file, "\\x%x", *str );
        }
        else if (*str < 32)
        {
            if (escapes[*str] != '.') count += fprintf( file, "\\%c", escapes[*str] );
            else if (len > 1 && str[1] >= '0' && str[1] <= '7') count += fprintf( file, "\\%03o", *str );
            else count += fprintf( file, "\\%o", *str );
        }
        else
        {
            if (*str == '\\' || *str == escape[0] || *str == escape[1]) { fputc( '\\', file ); count++; }
            fputc( *str, file );
            count++;
        }
    }
    return count;
}

/* server/registry.c's dump_value. */
static void horizon_registry_save_value( FILE *file, const struct horizon_reg_value *value )
{
    const unsigned short *str = (const unsigned short *)value->data;
    unsigned int i, dword;
    int count;

    if (value->namelen)
    {
        fputc( '"', file );
        count = 1 + horizon_registry_save_str( file, value->name, value->namelen, "\"\"" );
        count += fprintf( file, "\"=" );
    }
    else count = fprintf( file, "@=" );

    switch (value->type)
    {
    case HORIZON_REG_SZ:
    case HORIZON_REG_EXPAND_SZ:
    case HORIZON_REG_MULTI_SZ:
        /* only properly terminated strings in string format */
        if (value->len < 2 || value->len % 2 || str[value->len / 2 - 1]) break;
        if (value->type != HORIZON_REG_SZ) fprintf( file, "str(%x):", value->type );
        fputc( '"', file );
        horizon_registry_save_str( file, str, value->len - 2, "\"\"" );
        fputs( "\"\n", file );
        return;
    case HORIZON_REG_DWORD:
        if (value->len != sizeof(dword)) break;
        memcpy( &dword, value->data, sizeof(dword) );
        fprintf( file, "dword:%08x\n", dword );
        return;
    }

    if (value->type == HORIZON_REG_BINARY) count += fprintf( file, "hex:" );
    else count += fprintf( file, "hex(%x):", value->type );
    for (i = 0; i < value->len; i++)
    {
        count += fprintf( file, "%02x", value->data[i] );
        if (i + 1 < value->len)
        {
            fputc( ',', file );
            if (++count > 76)
            {
                fputs( "\\\n  ", file );
                count = 2;
            }
        }
    }
    fputc( '\n', file );
}

/* A key's path below its hive, as a list from the key up. */
struct horizon_registry_path
{
    const struct horizon_reg_key *key;
    const struct horizon_registry_path *parent;  /* NULL for a child of the hive */
};

static struct horizon_reg_key *horizon_registry_session_key, *horizon_registry_session_saved;

/* server/registry.c's dump_path: elements are separated by an escaped backslash. */
static void horizon_registry_save_path( FILE *file, const struct horizon_registry_path *path )
{
    if (path->parent)
    {
        horizon_registry_save_path( file, path->parent );
        fputs( "\\\\", file );
    }
    horizon_registry_save_str( file, path->key->name, path->key->namelen, "[]" );
}

/* server/registry.c's save_subkeys; path is NULL for the hive itself. */
static void horizon_registry_save_subkeys( FILE *file, const struct horizon_reg_key *key,
                                           const struct horizon_registry_path *path )
{
    struct horizon_registry_path child = { NULL, path };
    unsigned int i;

    if (key->flags & HORIZON_REG_FLAG_VOLATILE) return;
    /* keys with values, no subkeys, a class or a link; the others are implied by their subkeys */
    if (key->value_count || !key->subkey_count || key->class || (key->flags & HORIZON_REG_FLAG_SYMLINK))
    {
        fputs( "\n[", file );
        if (path) horizon_registry_save_path( file, path );
        fprintf( file, "] %u\n", (unsigned int)((key->modif - HORIZON_REG_TICKS_1601_TO_1970) / 10000000) );
        fprintf( file, "#time=%x%08x\n", (unsigned int)((unsigned long long)key->modif >> 32), (unsigned int)key->modif );
        if (key->class)
        {
            fputs( "#class=\"", file );
            horizon_registry_save_str( file, key->class, key->classlen, "\"\"" );
            fputs( "\"\n", file );
        }
        if (key->flags & HORIZON_REG_FLAG_SYMLINK) fputs( "#link\n", file );
        for (i = 0; i < key->value_count; i++) horizon_registry_save_value( file, &key->values[i] );
    }
    for (i = 0; i < key->subkey_count; i++)
    {
        child.key = key->subkeys[i];
        horizon_registry_save_subkeys( file, child.key, &child );
    }
    if (horizon_registry_session_saved && key == horizon_registry_session_saved->parent)
    {
        child.key = horizon_registry_session_saved;
        horizon_registry_save_subkeys( file, child.key, &child );
    }
}

/* Mutations only advance the affected hive's generation. The runtime's
 * maintenance thread serializes a consistent snapshot under the object lock,
 * then does every SD operation after releasing it. A concurrent mutation or
 * failed write leaves that generation dirty for the next pass. */
static struct horizon_reg_key *horizon_registry_hives[2];
static unsigned long long horizon_registry_generation[2], horizon_registry_saved[2];
static pthread_mutex_t horizon_registry_flush_mutex = PTHREAD_MUTEX_INITIALIZER;

static void horizon_registry_changed( const struct horizon_reg_key *key )
{
    for (; key; key = key->parent)
    {
        if (key == horizon_registry_hives[0]) { horizon_registry_generation[0]++; return; }
        if (key == horizon_registry_hives[1]) { horizon_registry_generation[1]++; return; }
    }
}

static int horizon_registry_write_snapshot( const char *name, const char *data, size_t size )
{
    char path[256], tmp[sizeof(path) + 4];
    FILE *file;
    int error;

    snprintf( path, sizeof(path), "%s%s", HORIZON_REGISTRY_DIR, name );
    snprintf( tmp, sizeof(tmp), "%s.tmp", path );
    if (!access( tmp, F_OK ) && access( path, F_OK ))
    {
        if (errno != ENOENT || rename( tmp, path )) return 0;
    }
    if (!(file = fopen( tmp, "wb" ))) return 0;
    error = fwrite( data, 1, size, file ) != size;
    if (fclose( file )) error = 1;
    if (error) { unlink( tmp ); return 0; }
    /* Horizon cannot rename over an existing file. The loader recovers the
     * complete .tmp if shutdown happens between unlink and the second rename. */
    if (!rename( tmp, path )) return 1;
    if (errno != EEXIST) return 0;
    if (unlink( path )) return 0;
    return !rename( tmp, path );
}

int horizon_registry_flush(void)
{
    static const char *const names[] = { HORIZON_REGISTRY_SUBDIR "system.reg", HORIZON_REGISTRY_SUBDIR "user.reg" };
    static const char *const roots[] = { "\\\\Machine", "\\\\User\\\\S-1-5-21-0-0-0-1000" };
    unsigned int i;
    int success = 1;

    /* Only one writer may use the .tmp files or advance saved generations. */
    pthread_mutex_lock( &horizon_registry_flush_mutex );
    for (i = 0; i < 2; i++)
    {
        char *data = NULL;
        size_t size = 0;
        unsigned long long generation;
        FILE *file;
        int error = 1, dirty;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        generation = horizon_registry_generation[i];
        dirty = horizon_registry_hives[i] && generation != horizon_registry_saved[i];
        if (dirty)
        {
            if ((file = open_memstream( &data, &size )))
            {
                fprintf( file, "WINE REGISTRY Version 2\n;; All keys relative to %s\n", roots[i] );
                horizon_registry_save_subkeys( file, horizon_registry_hives[i], NULL );
                error = ferror( file );
                if (fclose( file )) error = 1;
            }
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        if (!error && horizon_registry_write_snapshot( names[i], data, size ))
        {
            pthread_mutex_lock( &horizon_server_objects_mutex );
            horizon_registry_saved[i] = generation;
            pthread_mutex_unlock( &horizon_server_objects_mutex );
        }
        else if (dirty) success = 0;
        free( data );
    }
    pthread_mutex_unlock( &horizon_registry_flush_mutex );
    return success;
}

/* Returns whether path held a registry file. */
static int horizon_registry_load_file( struct horizon_reg_key *base, const char *path )
{
    FILE *file;
    long length;
    char *buffer;
    unsigned int errors = 0;
    int loaded = 0;

    if (!(file = fopen( path, "rb" ))) return 0;
    if (fseek( file, 0, SEEK_END ) || (length = ftell( file )) < 0 || length > 16 * 1024 * 1024 ||
        fseek( file, 0, SEEK_SET ) || !(buffer = malloc( (size_t)length + 1 ))) { fclose( file ); return 0; }
    if (fread( buffer, 1, (size_t)length, file ) == (size_t)length)
        loaded = horizon_reg_load( &horizon_registry, base, buffer, (size_t)length, &errors ) != HORIZON_REG_NOT_REGISTRY_FILE;
    free( buffer );
    fclose( file );
    return loaded;
}

static void horizon_registry_load_hive( struct horizon_reg_key *base, const char *name )
{
    char path[256];

    snprintf( path, sizeof(path), "%s%s", HORIZON_REGISTRY_DIR, name );
    if (horizon_registry_load_file( base, path )) return;
    snprintf( path, sizeof(path), "%s%s.tmp", HORIZON_REGISTRY_DIR, name );
    horizon_registry_load_file( base, path );
}

/* Notifications retain event objects, not handles which can be closed/reused.
 * The caller holds horizon_server_objects_mutex. The event's state is read and
 * changed by fast waits too (horizon_sync_fast.h) under their own lock, so it
 * changes under that lock here as well, and its waiters are woken as a
 * SetEvent wakes them: only they, not every fast waiter kicked to the server. */
static void horizon_registry_signal( void *event )
{
    struct horizon_server_object *object = event;

    horizon_fast_lock_take();
    if (!object->signaled)
    {
        object->signaled = 1;
        horizon_sync_notify_object_locked( object, 1 );
    }
    horizon_fast_lock_drop();
    if (!--object->refs) horizon_server_free_object( object );
}

/* A pending notification keeps its event and starts it reset; the reset is
 * under the fast waits' lock for the reason above. */
static void horizon_registry_arm( struct horizon_server_object *object )
{
    object->refs++;
    horizon_fast_lock_take();
    object->signaled = 0;
    horizon_fast_lock_drop();
}

/* The runtime's HID gamepad writes its Plug and Play keys once the hives are
 * read (horizon-wine/source/hid_gamepad.c), with the calls below. */
extern void wine_nx_hid_gamepad_announce( void ) __attribute__((weak));

static unsigned int horizon_registry_init(void)
{
    struct horizon_reg_key *machine, *user;
    if (horizon_registry.root) return 0;
    if (!horizon_reg_init( &horizon_registry, horizon_registry_now, horizon_registry_signal ))
        return HORIZON_REG_NO_MEMORY;
    machine = horizon_reg_create_ascii( &horizon_registry, horizon_registry.root, "Machine" );
    user = horizon_reg_create_ascii( &horizon_registry, horizon_registry.root, "User\\S-1-5-21-0-0-0-1000" );
    if (!machine || !user ||
        !horizon_reg_create_ascii( &horizon_registry, machine, "Software\\Classes" ) ||
        !horizon_reg_create_ascii( &horizon_registry, machine, "System\\CurrentControlSet" ) ||
        !horizon_reg_create_ascii( &horizon_registry, user, "Software" ) ||
        !horizon_reg_create_ascii( &horizon_registry, horizon_registry.root, "User\\.Default" ))
    {
        horizon_reg_release( &horizon_registry, horizon_registry.root );
        horizon_registry.root = NULL;
        return HORIZON_REG_NO_MEMORY;
    }
    {
        static const char machine_seed[] =
            "WINE REGISTRY Version 2\n"
            "[System\\\\CurrentControlSet\\\\Control\\\\ComputerName\\\\ComputerName]\n"
            "\"ComputerName\"=\"WINE-NX\"\n"
            "[System\\\\CurrentControlSet\\\\Control\\\\ComputerName\\\\ActiveComputerName]\n"
            "\"ComputerName\"=\"WINE-NX\"\n"
            "[System\\\\CurrentControlSet\\\\Services\\\\Tcpip\\\\Parameters]\n"
            "\"Hostname\"=\"wine-nx\"\n"
            "\"Domain\"=\"\"\n"
            /* What shell32's set_folder_attributes writes when it registers,
             * which never happens here. Without it My Documents parses as
             * ::{450d8fba-...}, a path no file opens: White Album 2 cannot
             * save. A value already in a saved hive still wins. */
            "[Software\\\\Classes\\\\CLSID\\\\{450d8fba-ad25-11d0-98a8-0800361b1103}\\\\ShellFolder]\n"
            "\"WantsForParsing\"=\"\"\n"
            "[Software\\\\Classes\\\\CLSID\\\\{BCDE0395-E52F-467C-8E3D-C4579291692E}\\\\InprocServer32]\n"
            "@=\"mmdevapi.dll\"\n"
            "\"ThreadingModel\"=\"Both\"\n"
            "[Software\\\\NVIDIA Corporation\\\\PhysX\\\\Runtimes]\n"
            "\"PhysXCore Path\"=\"C:\\\\physx\\\\Engine\"\n"
            /* What AGEIA's PhysX installer wrote. Mafia II looks for PhysX
             * there before it starts it (its 0x1596e80: this path plus
             * \v2.8.3\PhysXCore.dll, version 2.8.3.37 or later; ours is .43)
             * and, finding no key, called into a PhysX it never made. */
            "[Software\\\\AGEIA Technologies]\n"
            "\"PhysXCore Path\"=\"C:\\\\physx\\\\Engine\"\n"
            /* What wine.inf writes at wineboot, which never runs here. Aspyr's
             * AWL.dll looks for a drive in it and, finding none, has Guitar Hero
             * III say "Windows Virtual Memory must be enabled". */
            "[System\\\\CurrentControlSet\\\\Control\\\\Session Manager\\\\Memory Management]\n"
            "\"PagingFiles\"=\"C:\\\\pagefile.sys 27 77\"\n"
            /* The Visual C++ runtime, as wine.inf's VCRuntime.ntamd64 and
             * VCRuntime.ntx86 write it at wineboot: the same version, as the
             * DLLs that answer for it are Wine's own (msvcp140, msvcp140_2,
             * vcruntime140, and vcruntime140_1 for 64-bit, in the DLL
             * repository). Unreal Engine's BootstrapPackagedGame reads Major,
             * Minor, Bld and Rbld of the x64 key before it starts the game,
             * and, finding none, said "Microsoft Visual C++ Runtime" was
             * required (Queen's Domain). The registry has one view, so x86 is
             * both where a 32-bit program asks for it and under Wow6432Node,
             * where a 64-bit one does. */
#define WINE_NX_VC_RUNTIME(key) \
            "[" key "]\n" \
            "\"Bld\"=dword:00008681\n" \
            "\"Installed\"=dword:00000001\n" \
            "\"Major\"=dword:0000000e\n" \
            "\"Minor\"=dword:0000002a\n" \
            "\"Rbld\"=dword:00000000\n" \
            "\"Version\"=\"14.42.34433.0\"\n"
            WINE_NX_VC_RUNTIME("Software\\\\Microsoft\\\\VisualStudio\\\\14.0\\\\VC\\\\Runtimes\\\\x64")
            WINE_NX_VC_RUNTIME("Software\\\\Microsoft\\\\VisualStudio\\\\14.0\\\\VC\\\\Runtimes\\\\x86")
            WINE_NX_VC_RUNTIME("Software\\\\Wow6432Node\\\\Microsoft\\\\VisualStudio\\\\14.0\\\\VC\\\\Runtimes\\\\x86")
#undef WINE_NX_VC_RUNTIME
            /* A Windows Runtime class, which wintypes' DllRegisterServer
             * writes at wineboot (the registry script widl makes of its
             * classes.idl) and the DLL repository's classes.reg, COM only,
             * does not: combase's RoGetActivationFactory finds a class only
             * here. Megabonk's Rewired_WindowsGamingInput.dll asks for it
             * first and quits when it is not there. ActivationType 0 (in
             * process) and Threading 0 (both) are what Windows has; combase
             * reads DllPath only. */
            "[Software\\\\Microsoft\\\\WindowsRuntime\\\\ActivatableClassId\\\\Windows.Foundation.Metadata.ApiInformation]\n"
            "\"DllPath\"=\"C:\\\\windows\\\\system32\\\\wintypes.dll\"\n"
            "\"ActivationType\"=dword:00000000\n"
            "\"Threading\"=dword:00000000\n"
            /* The classes windows.gaming.input.dll serves (its
             * DllGetActivationFactory and classes.idl). Rewired asks for them
             * next. Wine's finds pads among the HID devices, which the
             * runtime's HID gamepad now announces (hid_gamepad.c), through
             * DirectInput's HID path (virtual.c, wine_nx_unix_lib_withheld). */
#define WINE_NX_GAMING_INPUT_CLASS(name) \
            "[Software\\\\Microsoft\\\\WindowsRuntime\\\\ActivatableClassId\\\\Windows.Gaming.Input." name "]\n" \
            "\"DllPath\"=\"C:\\\\windows\\\\system32\\\\windows.gaming.input.dll\"\n" \
            "\"ActivationType\"=dword:00000000\n" \
            "\"Threading\"=dword:00000000\n"
            WINE_NX_GAMING_INPUT_CLASS("RawGameController")
            WINE_NX_GAMING_INPUT_CLASS("Gamepad")
            WINE_NX_GAMING_INPUT_CLASS("RacingWheel")
            WINE_NX_GAMING_INPUT_CLASS("Custom.GameControllerFactoryManager")
            WINE_NX_GAMING_INPUT_CLASS("ForceFeedback.ConstantForceEffect")
            WINE_NX_GAMING_INPUT_CLASS("ForceFeedback.RampForceEffect")
            WINE_NX_GAMING_INPUT_CLASS("ForceFeedback.PeriodicForceEffect")
            WINE_NX_GAMING_INPUT_CLASS("ForceFeedback.ConditionForceEffect");
#undef WINE_NX_GAMING_INPUT_CLASS
        static const char user_seed[] =
            "WINE REGISTRY Version 2\n[Software\\\\Wine\\\\Drivers]\n\"Audio\"=\"nxaudio\"\n"
            "[Software\\\\Wine\\\\MediaFoundation]\n\"DisableGstByteStreamHandler\"=dword:00000001\n";
        unsigned int errors = 0;
        if (horizon_reg_load( &horizon_registry, machine, machine_seed, sizeof(machine_seed) - 1, &errors ) ||
            horizon_reg_load( &horizon_registry, user, user_seed, sizeof(user_seed) - 1, &errors ) || errors)
        {
            horizon_reg_release( &horizon_registry, horizon_registry.root );
            horizon_registry.root = NULL;
            return HORIZON_REG_NO_MEMORY;
        }
    }
    /* What windowscodecs.dll writes for itself, in code, when it is registered:
     * the lists Windows' imaging component finds its decoders, encoders, format
     * converters and pixel formats by (CLSID\{category}\Instance, and each
     * decoder's Patterns). No registration script has them, so classes.reg
     * does not either, and without them no picture format was recognised:
     * D3DX loaded no PNG or JPEG texture. Written from regsvr.c's tables by
     * horizon-wine/tools/make-wic-registry.py. Loaded before classes.reg and
     * system.reg, so what either says still wins; a fault in it costs only
     * these keys. */
    {
        unsigned int errors = 0;

        horizon_reg_load( &horizon_registry, machine, horizon_wic_registry, sizeof(horizon_wic_registry) - 1,
                          &errors );
    }
    /* The classes the DLLs serve, which on Windows are written by each DLL's
     * own DllRegisterServer when it is installed. Nothing here installs
     * anything, so the DLL repository writes them out beside its manifest and
     * they are read before a program asks: a game that creates a filter graph
     * or a text service gets one rather than a null pointer it does not check.
     * Loaded before system.reg, so anything a program has written for itself
     * since still wins. */
    horizon_registry_load_hive( machine, "horizon-dlls/classes.reg" );
    horizon_registry_move_hives( HORIZON_REGISTRY_DIR );
    horizon_registry_load_hive( machine, HORIZON_REGISTRY_SUBDIR "system.reg" );
    horizon_registry_load_hive( user, HORIZON_REGISTRY_SUBDIR "user.reg" );
    horizon_registry_hives[0] = machine;
    horizon_registry_hives[1] = user;
    memset( horizon_registry_generation, 0, sizeof(horizon_registry_generation) );
    memset( horizon_registry_saved, 0, sizeof(horizon_registry_saved) );
    horizon_registry.changed = horizon_registry_changed;
    if (wine_nx_hid_gamepad_announce) wine_nx_hid_gamepad_announce();
    return 0;
}

/* For the runtime's devices, which announce themselves at every start as the
 * Plug and Play manager does on Windows; called with
 * horizon_server_objects_mutex held, from wine_nx_hid_gamepad_announce.
 * hive is 0 for HKLM, 1 for HKCU. From carafe-nx/carafe
 * runtime/patches/autorun/0049 and 0132 (Deskri).
 *
 * The key at path, the keys it lacks on the way created: ordinary keys, or
 * volatile ones under a volatile key; the last one volatile too when asked. */
static struct horizon_reg_key *horizon_registry_walk( int hive, const unsigned short *path, unsigned int path_len,
                                                      int last_volatile, unsigned int *status )
{
    struct horizon_reg_key *key;
    unsigned int at = 0, len = path_len / 2;

    *status = HORIZON_REG_INVALID_PARAMETER;
    if (hive < 0 || hive > 1 || !(key = horizon_registry_hives[hive])) return NULL;
    *status = HORIZON_REG_NO_MEMORY;
    while (at < len)
    {
        struct horizon_reg_key *sub;
        unsigned int end = at, index;

        while (end < len && path[end] != '\\') end++;
        if (end > at)
        {
            if (!(sub = horizon_reg_find_subkey( key, path + at, (end - at) * 2, &index )))
            {
                if (!(sub = horizon_reg_alloc_key( path + at, (end - at) * 2, horizon_registry.now() ))) return NULL;
                if ((last_volatile && end >= len) || (key->flags & HORIZON_REG_FLAG_VOLATILE))
                    sub->flags |= HORIZON_REG_FLAG_VOLATILE;
                if (horizon_reg_link( key, sub, index ))
                {
                    horizon_reg_release( &horizon_registry, sub );
                    return NULL;
                }
            }
            key = sub;
        }
        at = end + 1;
    }
    *status = HORIZON_REG_SUCCESS;
    return key;
}

/* A key that is never saved. Only the key itself is volatile; parents it
 * lacks are ordinary keys, so the programs that write their own keys beside
 * it, such as win32u its monitors under DeviceClasses, still can. */
unsigned int wine_nx_registry_create_volatile( int hive, const unsigned short *path, unsigned int path_len )
{
    unsigned int status;

    horizon_registry_walk( hive, path, path_len, 1, &status );
    return status;
}

unsigned int wine_nx_registry_set( int hive, const unsigned short *path, unsigned int path_len,
                                   const unsigned short *name, unsigned int name_len,
                                   unsigned int type, const void *data, unsigned int size )
{
    struct horizon_reg_key *key;
    unsigned int status;

    if (!(key = horizon_registry_walk( hive, path, path_len, 0, &status ))) return status;
    return horizon_reg_set_value( &horizon_registry, key, name, name_len, type, data, size );
}

static int horizon_registry_ascii( const char *text, unsigned short *wide, size_t capacity )
{
    size_t length = strlen( text );

    if (length >= capacity) return 0;
    for (size_t i = 0; i <= length; i++)
    {
        if ((unsigned char)text[i] > 127) return 0;
        wide[i] = (unsigned char)text[i];
    }
    return 1;
}

/* Session overrides must not replace persisted launcher settings. */
unsigned int horizon_registry_make_session_key( const char *path )
{
    unsigned short name[512];
    struct horizon_reg_key *key = NULL, *session;
    unsigned int status, index;

    if (!path || !*path || *path == '\\' ||
        !horizon_registry_ascii( path, name, sizeof(name) / sizeof(name[0]) ))
        return HORIZON_REG_INVALID_PARAMETER;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((status = horizon_registry_init())) goto done;
    status = horizon_reg_open( &horizon_registry, horizon_registry_hives[1], name, strlen(path) * 2, 0, &key );
    if (status == HORIZON_REG_NAME_NOT_FOUND)
    {
        session = horizon_reg_create_ascii( &horizon_registry, horizon_registry_hives[1], path );
        status = session ? HORIZON_REG_SUCCESS : HORIZON_REG_NO_MEMORY;
        if (session) session->flags |= HORIZON_REG_FLAG_VOLATILE;
        goto done;
    }
    if (status || (key->flags & HORIZON_REG_FLAG_VOLATILE)) goto done;
    if (horizon_registry_session_key || key->subkey_count || (key->flags & HORIZON_REG_FLAG_SYMLINK))
    {
        status = HORIZON_REG_INVALID_PARAMETER;
        goto done;
    }
    if (!(session = horizon_reg_alloc_key( key->name, key->namelen, horizon_registry_now() )))
    {
        status = HORIZON_REG_NO_MEMORY;
        goto done;
    }
    session->flags |= HORIZON_REG_FLAG_VOLATILE;
    for (unsigned int i = 0; i < key->value_count; i++)
    {
        const struct horizon_reg_value *value = &key->values[i];
        status = horizon_reg_set_value( &horizon_registry, session, value->name, value->namelen,
                                        value->type, value->data, value->len );
        if (status)
        {
            horizon_reg_release( &horizon_registry, session );
            goto done;
        }
    }
    horizon_reg_find_subkey( key->parent, key->name, key->namelen, &index );
    session->parent = key->parent;
    key->parent->subkeys[index] = session;
    horizon_registry_session_key = session;
    horizon_registry_session_saved = key;
    session->refs++;
    key->parent->refs++;
done:
    if (key) horizon_reg_release( &horizon_registry, key );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

/* The in-process server has a single local user and no impersonation tokens.
 * This identity also names HKCU; do not accept arbitrary token handles. */
static int horizon_server_handle_registry_user( struct horizon_server_connection *connection,
                                                const unsigned char *message )
{
    const struct { struct horizon_server_request_header header; unsigned int handle, which_sid; } *req = (const void *)message;
    struct { struct horizon_server_reply_header header; unsigned int sid_len, pad; } reply = {0};
    static const struct { unsigned char revision, count, authority[6]; unsigned int sub[5]; } sid =
        {1, 5, {0,0,0,0,0,5}, {21,0,0,0,1000}};
    if (req->handle != 0xfffffffau && req->handle != 0xfffffffcu)
        reply.header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (req->which_sid != 1) reply.header.error = HORIZON_STATUS_NOT_IMPLEMENTED;
    else
    {
        reply.sid_len = sizeof(sid);
        if (req->header.reply_size < sizeof(sid)) reply.header.error = HORIZON_STATUS_BUFFER_TOO_SMALL;
        else reply.header.reply_size = sizeof(sid);
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                        &sid, reply.header.reply_size );
}

static unsigned int horizon_registry_key( unsigned int handle, struct horizon_reg_key **key )
{
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked( handle );
    *key = NULL;
    if (!entry || !entry->object || entry->object->type != HORIZON_SERVER_OBJECT_REG_KEY)
        return HORIZON_STATUS_INVALID_HANDLE;
    *key = entry->object->reg_key;
    if ((*key)->flags & HORIZON_REG_FLAG_DELETED) return HORIZON_REG_KEY_DELETED;
    return 0;
}

/* RegFlushKey is synchronous even though ordinary mutations are batched. */
unsigned int horizon_registry_flush_key( unsigned int handle )
{
    struct horizon_reg_key *key;
    unsigned int status;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_registry_key( handle, &key );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (status) return status;
    return horizon_registry_flush() ? 0 : 0xc0000001u; /* STATUS_UNSUCCESSFUL */
}

/* Verbose runs name every key opened and value read, with what came of it:
 * the [SYSCALL] lines give a status and nothing else, which leaves a program
 * that gives up on a missing key saying only that something was missing. A
 * name that is not ASCII is written as \u escapes so it can be compared with
 * the one on the card. */
extern int wine_nx_runtime_verbose __attribute__((weak));
extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));

static unsigned int horizon_registry_trace_name( char *out, unsigned int at, unsigned int max,
                                                 const unsigned short *name, unsigned int len )
{
    unsigned int i;

    for (i = 0; i < len / 2 && at + 7 < max; i++)
    {
        if (name[i] >= 0x20 && name[i] < 0x7f) out[at++] = (char)name[i];
        else at += snprintf( out + at, max - at, "\\u%04x", name[i] );
    }
    out[at < max ? at : max - 1] = 0;
    return at;
}

/* The key's own path from the root, for a value read under it. */
static unsigned int horizon_registry_trace_path( char *out, unsigned int at, unsigned int max,
                                                 const struct horizon_reg_key *key )
{
    if (!key) return at;
    if (key->parent)
    {
        at = horizon_registry_trace_path( out, at, max, key->parent );
        if (at + 1 < max) out[at++] = '\\';
    }
    return horizon_registry_trace_name( out, at, max, key->name, key->namelen );
}

/* Every run names, once each, the keys and values under Software that a
 * program asked for and was told are not there: a game that quits over a
 * key its installer would have written then says which ([REGMISS]), without
 * a verbose run. Windows' and Wine's own branches, which every program asks
 * for and many lack, are left out. After HORIZON_REGISTRY_MISS_LIMIT lines a
 * miss costs one comparison; the count and the names seen are kept under
 * the server lock the request already holds. */
#define HORIZON_REGISTRY_MISS_LIMIT 40
static unsigned int horizon_registry_misses;
static unsigned int horizon_registry_miss_seen[HORIZON_REGISTRY_MISS_LIMIT];

/* path is a key's path from the root, as horizon_registry_trace_path gives
 * it, with " : value" after it for a value. */
static int horizon_registry_miss_line( char *line, unsigned int size, const char *path )
{
    static const struct { const char *prefix, *hive; } hives[] =
    {
        { "Registry\\Machine\\Software\\", "HKLM\\SOFTWARE\\" },
        { "Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\", "HKCU\\Software\\" },
    };
    static const char *const noise[] =
    {
        "Microsoft", "Wine", "Classes", "Policies", "Clients", "RegisteredApplications",
    };
    const char *rest = NULL, *hive = NULL, *branch;
    unsigned int i, hash = 2166136261u;
    size_t len;

    while (*path == '\\') path++;
    for (i = 0; i < sizeof(hives) / sizeof(hives[0]) && !rest; i++)
    {
        len = strlen( hives[i].prefix );
        if (strncasecmp( path, hives[i].prefix, len )) continue;
        rest = path + len;
        hive = hives[i].hive;
    }
    if (!rest || !*rest) return 0;
    branch = rest;
    if (!strncasecmp( branch, "Wow6432Node\\", 12 )) branch += 12;
    for (i = 0; i < sizeof(noise) / sizeof(noise[0]); i++)
    {
        len = strlen( noise[i] );
        if (!strncasecmp( branch, noise[i], len ) &&
            (!branch[len] || branch[len] == '\\' || branch[len] == ' ')) return 0;
    }
    for (i = 0; rest[i]; i++) hash = (hash ^ (unsigned char)tolower( (unsigned char)rest[i] )) * 16777619u;
    hash ^= hive[3];  /* HKLM and HKCU apart */
    for (i = 0; i < horizon_registry_misses; i++) if (horizon_registry_miss_seen[i] == hash) return 0;
    horizon_registry_miss_seen[horizon_registry_misses++] = hash;
    snprintf( line, size, "[REGMISS] %s%s%s", hive, rest,
              horizon_registry_misses == HORIZON_REGISTRY_MISS_LIMIT ? " (and no more of these this run)" : "" );
    return 1;
}

/* The game's names, folder and the rest, given by the runtime before the game
 * starts (runtime_registry_fill_prepare) and read under the server lock:
 * what horizon_registry_fill.h fills a copied game's missing keys with. */
struct horizon_registry_fill horizon_registry_fill;
#define HORIZON_REGISTRY_FILL_LIMIT 40
static unsigned int horizon_registry_fill_lines;
static unsigned int horizon_registry_fill_refused[16], horizon_registry_fill_refusals;
/* Whether this run's [UNITY] line of the quality level was said. */
static int horizon_registry_unity_said;

/* A [REGFILL] line, or [UNITY] for a Unity player's quality level, at most
 * HORIZON_REGISTRY_FILL_LIMIT a run. */
static void horizon_registry_fill_line_tagged( char *line, unsigned int size, const char *tag, const char *format, ... )
    __attribute__((format(printf, 4, 5)));
#define horizon_registry_fill_line( line, size, ... ) \
    horizon_registry_fill_line_tagged( line, size, "[REGFILL]", __VA_ARGS__ )
static void horizon_registry_fill_line_tagged( char *line, unsigned int size, const char *tag, const char *format, ... )
{
    va_list args;
    int at;

    if (horizon_registry_fill_lines >= HORIZON_REGISTRY_FILL_LIMIT) return;
    horizon_registry_fill_lines++;
    at = snprintf( line, size, "%s ", tag );
    va_start( args, format );
    if (at > 0 && (unsigned int)at < size) vsnprintf( line + at, size - at, format, args );
    va_end( args );
}

/* The key name names below base, each missing part made as NtCreateKey makes
 * it, persistent, as the installer would have; *ret holds a reference. */
static unsigned int horizon_registry_fill_create( struct horizon_reg_key *base, const unsigned short *name,
                                                  unsigned int len, unsigned int attributes,
                                                  struct horizon_reg_key **ret )
{
    struct horizon_reg_key *key;
    unsigned int at, status = HORIZON_REG_NAME_NOT_FOUND;

    *ret = NULL;
    len &= ~1u;
    for (at = 2; at <= len; at += 2)
    {
        if (at < len && (name[at / 2] != '\\' || name[at / 2 - 1] == '\\')) continue;
        status = horizon_reg_create( &horizon_registry, base, name, at, attributes, 0, NULL, 0, &key );
        if (status == HORIZON_REG_NAME_EXISTS) status = HORIZON_REG_SUCCESS;
        if (status) return status;
        if (at < len) horizon_reg_release( &horizon_registry, key );
        else *ret = key;
    }
    return *ret ? HORIZON_REG_SUCCESS : status;
}

/* A key the game opened and does not have: made when it is the game's.
 * Returns whether it was; the line says which and why. */
static int horizon_registry_fill_key( struct horizon_reg_key *base, const unsigned short *name, unsigned int len,
                                      unsigned int attributes, struct horizon_reg_key **ret,
                                      char *line, unsigned int size )
{
    char path[480], shown[480], normal[480], why[128];
    unsigned int at = 0, status;

    if (base)
    {
        at = horizon_registry_trace_path( path, 0, sizeof(path), base );
        if (at + 1 < sizeof(path)) path[at++] = '\\';
    }
    path[at < sizeof(path) ? at : sizeof(path) - 1] = 0;
    horizon_registry_trace_name( path, at, sizeof(path), name, len );
    if (!horizon_fill_owner( &horizon_registry_fill, path, shown, sizeof(shown), normal, sizeof(normal),
                             why, sizeof(why) )) return 0;
    if ((status = horizon_registry_fill_create( base, name, len, attributes, ret )))
    {
        horizon_registry_fill_line( line, size, "%s not made: status %08x (the game's: %s)", shown, status, why );
        return 0;
    }
    horizon_registry_fill_line( line, size, "%s = key made (the game's: %s)", shown, why );
    return 1;
}

/* A value the game asked for in a key of its own and does not have: written
 * when its name, or its key, says what it holds. Returns whether it was. */
static int horizon_registry_fill_value( struct horizon_reg_key *key, const unsigned short *value,
                                        unsigned int value_size, char *line, unsigned int size )
{
    unsigned char data[1100];
    char path[480], shown[480], normal[480], why[128], name[96], what[640];
    unsigned int at, type = 0, bytes = 0, hash = 2166136261u, i, status;
    int fill;

    value_size &= ~1u;
    if (!value_size) return 0;  /* the key's default value */
    at = horizon_registry_trace_path( path, 0, sizeof(path), key );
    path[at < sizeof(path) ? at : sizeof(path) - 1] = 0;
    if (!horizon_fill_owner( &horizon_registry_fill, path, shown, sizeof(shown), normal, sizeof(normal),
                             why, sizeof(why) )) return 0;
    horizon_registry_trace_name( name, 0, sizeof(name), value, value_size );
    fill = horizon_fill_value( &horizon_registry_fill, normal, name, &type, data, sizeof(data), &bytes,
                               what, sizeof(what) );
    if (fill < 0)
    {
        /* Named once a run, however often the game asks. */
        for (i = 0; shown[i]; i++) hash = (hash ^ (unsigned char)tolower( (unsigned char)shown[i] )) * 16777619u;
        for (i = 0; name[i]; i++) hash = (hash ^ (unsigned char)tolower( (unsigned char)name[i] )) * 16777619u;
        for (i = 0; i < horizon_registry_fill_refusals; i++) if (horizon_registry_fill_refused[i] == hash) return 0;
        if (horizon_registry_fill_refusals < sizeof(horizon_registry_fill_refused) / sizeof(horizon_registry_fill_refused[0]))
            horizon_registry_fill_refused[horizon_registry_fill_refusals++] = hash;
        horizon_registry_fill_line( line, size, "%s\\%s not filled: a serial or key, which cannot be guessed",
                                    shown, name );
        return 0;
    }
    if (!fill) return 0;
    if ((status = horizon_reg_set_value( &horizon_registry, key, value, value_size, type, data, bytes )))
    {
        horizon_registry_fill_line( line, size, "%s\\%s not written: status %08x", shown, name, status );
        return 0;
    }
    if (fill == 2) horizon_registry_unity_said = 1;
    horizon_registry_fill_line_tagged( line, size,
                                       fill == 3 ? "[FIRSTRUN] Unity:" : fill > 1 ? "[UNITY]" : "[REGFILL]",
                                       "%s\\%s = %s (the game's key: %s)", shown, name, what, why );
    return 1;
}

/* A Unity player's quality level found where the game saved it: said once a
 * run, as the level filled in is (horizon_fill_unity_saved). Only a value of
 * the quality level's length is looked at further. */
static void horizon_registry_unity_saved( struct horizon_reg_key *key, const unsigned short *value,
                                          unsigned int value_size, unsigned int type, const unsigned char *data,
                                          unsigned int data_size, char *line, unsigned int size )
{
    char path[480], shown[480], normal[480], why[128], name[96], what[160], quality[48];
    unsigned int at;

    if (horizon_registry_unity_said || !horizon_registry_fill.enabled || !horizon_registry_fill.unity[0]) return;
    at = snprintf( quality, sizeof(quality), "%s_h%u", HORIZON_FILL_UNITY_QUALITY,
                   horizon_fill_unity_hash( HORIZON_FILL_UNITY_QUALITY ) );
    if ((value_size & ~1u) != 2 * at) return;
    horizon_registry_trace_name( name, 0, sizeof(name), value, value_size & ~1u );
    if (strcasecmp( name, quality )) return;
    at = horizon_registry_trace_path( path, 0, sizeof(path), key );
    path[at < sizeof(path) ? at : sizeof(path) - 1] = 0;
    if (!horizon_fill_owner( &horizon_registry_fill, path, shown, sizeof(shown), normal, sizeof(normal),
                             why, sizeof(why) ) ||
        !horizon_fill_unity_quality( &horizon_registry_fill, normal, name )) return;
    horizon_registry_unity_said = 1;
    horizon_fill_unity_saved( type, data, data_size, what, sizeof(what) );
    horizon_registry_fill_line_tagged( line, size, "[UNITY]", "%s\\%s = %s", shown, name, what );
}

static int horizon_server_handle_registry( struct horizon_server_connection *connection,
                                           const unsigned char *message,
                                           const unsigned char *data, unsigned int data_size )
{
    const struct horizon_server_request_header *header = (const void *)message;
    union
    {
        struct horizon_server_reply_header header;
        struct horizon_create_key_reply create;
        struct horizon_enum_key_reply key;
        struct horizon_get_key_value_reply value;
        struct horizon_enum_key_value_reply enum_value;
    } reply;
    struct horizon_reg_key *key = NULL;
    struct horizon_server_handle_entry *entry;
    unsigned char *out = NULL;
    unsigned int status, size = 0, max = header->reply_size;
    int tracing = &wine_nx_runtime_verbose && wine_nx_runtime_verbose && &wine_nx_runtime_trace;
    char trace[512], miss[512], miss_path[480], fill[1024];
    unsigned int trace_at = 0, miss_at;
    trace[0] = miss[0] = fill[0] = 0;
    memset( &reply, 0, sizeof(reply) );
    /* Bound peer-controlled allocations; regular values can be fetched in
     * smaller buffers with the full required length returned in the reply. */
    if (max > 16 * 1024 * 1024) max = 16 * 1024 * 1024;
    if (max && !(out = malloc(max)))
        return horizon_server_write_status( connection->reply_fd, HORIZON_REG_NO_MEMORY );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((status = horizon_registry_init())) goto done;
    if (header->req == HORIZON_REQ_CREATE_KEY || header->req == HORIZON_REQ_OPEN_KEY)
    {
        struct horizon_reg_key *base = NULL;
        unsigned int parent, attributes, options = 0, classlen = 0;
        const unsigned short *name, *class = NULL;
        unsigned int len;
        if (header->req == HORIZON_REQ_CREATE_KEY)
        {
            const struct horizon_create_key_request *req = (const void *)message;
            const struct horizon_object_attributes *attr = (const void *)data;
            struct horizon_object_name parsed;
            unsigned int offset;
            if (data_size < sizeof(*attr)) { status = HORIZON_REG_INVALID_PARAMETER; goto done; }
            if ((status = horizon_server_parse_object_attributes( data, data_size, &parsed )) ||
                (status = horizon_server_object_attributes_size( data, data_size, &offset ))) goto done;
            parent = attr->rootdir;
            attributes = attr->attributes;
            name = (const void *)parsed.name;
            len = parsed.name_len;
            options = req->options;
            class = (const void *)(data + offset);
            classlen = data_size - offset;
        }
        else
        {
            const struct horizon_open_key_request *req = (const void *)message;
            parent = req->parent;
            attributes = req->attributes;
            name = (const void *)data;
            len = data_size;
        }
        if ((len | classlen) & 1) { status = HORIZON_REG_INVALID_PARAMETER; goto done; }
        if (parent && (status = horizon_registry_key( parent, &base ))) goto done;
        if (header->req == HORIZON_REQ_CREATE_KEY)
            status = horizon_reg_create( &horizon_registry, base, name, len, attributes,
                                         options, class, classlen, &key );
        else status = horizon_reg_open( &horizon_registry, base, name, len, attributes, &key );
        if (tracing)
        {
            trace_at = snprintf( trace, sizeof(trace), "[REG] %s ",
                                 header->req == HORIZON_REQ_CREATE_KEY ? "create" : "open" );
            if (base)
            {
                trace_at = horizon_registry_trace_path( trace, trace_at, sizeof(trace), base );
                if (trace_at + 1 < sizeof(trace)) trace[trace_at++] = '\\';
            }
            trace_at = horizon_registry_trace_name( trace, trace_at, sizeof(trace), name, len );
        }
        /* Before the game is told it is not there. */
        if (status == HORIZON_REG_NAME_NOT_FOUND && header->req == HORIZON_REQ_OPEN_KEY &&
            horizon_registry_fill.enabled &&
            horizon_registry_fill_key( base, name, len, attributes, &key, fill, sizeof(fill) ))
            status = HORIZON_REG_SUCCESS;
        if (status == HORIZON_REG_NAME_NOT_FOUND && header->req == HORIZON_REQ_OPEN_KEY &&
            horizon_registry_misses < HORIZON_REGISTRY_MISS_LIMIT)
        {
            miss_at = 0;
            if (base)
            {
                miss_at = horizon_registry_trace_path( miss_path, 0, sizeof(miss_path), base );
                if (miss_at + 1 < sizeof(miss_path)) miss_path[miss_at++] = '\\';
            }
            miss_path[miss_at < sizeof(miss_path) ? miss_at : sizeof(miss_path) - 1] = 0;
            horizon_registry_trace_name( miss_path, miss_at, sizeof(miss_path), name, len );
            horizon_registry_miss_line( miss, sizeof(miss), miss_path );
        }
        if (!key) goto done;
        if (!(entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_REG_KEY )))
        {
            horizon_reg_release( &horizon_registry, key );
            status = HORIZON_REG_NO_MEMORY;
            goto done;
        }
        entry->object->reg_key = key;
        reply.create.hkey = entry->handle;
        goto done;
    }
    /* All remaining registry requests begin with hkey at offset 12. */
    if ((status = horizon_registry_key( ((const struct horizon_delete_key_request *)message)->hkey, &key )))
        goto done;
    switch (header->req)
    {
    case HORIZON_REQ_DELETE_KEY:
        status = horizon_reg_delete( &horizon_registry, key );
        break;
    case HORIZON_REQ_RENAME_KEY:
        status = horizon_reg_rename( &horizon_registry, key, (const void *)data, data_size );
        break;
    case HORIZON_REQ_ENUM_KEY:
    {
        const struct horizon_enum_key_request *req = (const void *)message;
        struct horizon_reg_key_info info;
        status = horizon_reg_enum_key( key, req->index, req->info_class, &info, out, max, &size );
        reply.key.subkeys = info.subkeys;
        reply.key.max_subkey = info.max_subkey;
        reply.key.max_class = info.max_class;
        reply.key.values = info.values;
        reply.key.max_value = info.max_value;
        reply.key.max_data = info.max_data;
        reply.key.modif = info.modif;
        reply.key.total = info.total;
        reply.key.namelen = info.namelen;
        break;
    }
    case HORIZON_REQ_SET_KEY_VALUE:
    {
        const struct horizon_set_key_value_request *req = (const void *)message;
        if (req->namelen > data_size || (req->namelen & 1)) status = HORIZON_REG_INVALID_PARAMETER;
        else status = horizon_reg_set_value( &horizon_registry, key, (const void *)data, req->namelen,
                                             req->type, data + req->namelen, data_size - req->namelen );
        break;
    }
    case HORIZON_REQ_GET_KEY_VALUE:
        status = horizon_reg_get_value( key, (const void *)data, data_size, &reply.value.type,
                                        &reply.value.total, out, max, &size );
        if (tracing)
        {
            trace_at = snprintf( trace, sizeof(trace), "[REG] query " );
            trace_at = horizon_registry_trace_path( trace, trace_at, sizeof(trace), key );
            if (trace_at + 3 < sizeof(trace)) { trace[trace_at++] = ' '; trace[trace_at++] = ':'; trace[trace_at++] = ' '; }
            trace_at = horizon_registry_trace_name( trace, trace_at, sizeof(trace), (const void *)data, data_size );
        }
        if (status == HORIZON_REG_SUCCESS)
            horizon_registry_unity_saved( key, (const void *)data, data_size, reply.value.type, out, size,
                                          fill, sizeof(fill) );
        else if (status == HORIZON_REG_NAME_NOT_FOUND && horizon_registry_fill.enabled &&
                 horizon_registry_fill_value( key, (const void *)data, data_size, fill, sizeof(fill) ))
            status = horizon_reg_get_value( key, (const void *)data, data_size, &reply.value.type,
                                            &reply.value.total, out, max, &size );
        if (status == HORIZON_REG_NAME_NOT_FOUND && horizon_registry_misses < HORIZON_REGISTRY_MISS_LIMIT)
        {
            miss_at = horizon_registry_trace_path( miss_path, 0, sizeof(miss_path), key );
            miss_at += snprintf( miss_path + miss_at, sizeof(miss_path) - miss_at, " : %s",
                                 data_size >= 2 ? "" : "(default)" );
            if (miss_at < sizeof(miss_path))
                horizon_registry_trace_name( miss_path, miss_at, sizeof(miss_path), (const void *)data, data_size & ~1u );
            horizon_registry_miss_line( miss, sizeof(miss), miss_path );
        }
        break;
    case HORIZON_REQ_ENUM_KEY_VALUE:
    {
        const struct horizon_enum_key_value_request *req = (const void *)message;
        status = horizon_reg_enum_value( key, req->index, req->info_class, &reply.enum_value.type,
                                         &reply.enum_value.total, &reply.enum_value.namelen, out, max, &size );
        break;
    }
    case HORIZON_REQ_DELETE_KEY_VALUE:
        status = horizon_reg_delete_value( &horizon_registry, key, (const void *)data, data_size );
        break;
    case HORIZON_REQ_SET_REGISTRY_NOTIFICATION:
    {
        const struct horizon_set_registry_notification_request *req = (const void *)message;
        entry = horizon_server_find_handle_locked( req->event );
        if (!entry || entry->object->type != HORIZON_SERVER_OBJECT_EVENT)
            status = HORIZON_STATUS_INVALID_HANDLE;
        else
        {
            status = horizon_reg_notify( key, req->hkey, entry->object, req->subtree, req->filter );
            if (status == HORIZON_REG_PENDING) horizon_registry_arm( entry->object );
        }
        break;
    }
    default: status = HORIZON_REG_INVALID_PARAMETER; break;
    }
done:
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (trace[0])
    {
        if (trace_at + 16 < sizeof(trace)) snprintf( trace + trace_at, sizeof(trace) - trace_at, " -> %08x", status );
        wine_nx_runtime_trace( trace );
    }
    if (miss[0] && &wine_nx_runtime_trace) wine_nx_runtime_trace( miss );
    if (fill[0] && &wine_nx_runtime_trace) wine_nx_runtime_trace( fill );
    reply.header.error = status;
    reply.header.reply_size = size;
    status = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), out, size );
    free(out);
    return status;
}
