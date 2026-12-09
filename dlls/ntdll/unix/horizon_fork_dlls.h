/*
 * Fork DLLs: Windows modules of this fork's own build, beside the DLL
 * repository's.
 *
 * The DLL repository's updater (horizon-wine/source/horizon_dlls.c) owns
 * drive_c/windows/system32 and syswow64: a changed module there is put back
 * on the next update or Verify, and a changed ntdll.dll or wow64.dll stops
 * every game until then (horizon_dlls_ready compares sizes). So the fork's
 * builds live in a folder of their own, sdmc:/switch/wine/fork-dlls/system32
 * and syswow64, which that updater never looks at, and an open of
 * C:\windows\system32\<name> for reading gets the fork's file in its place.
 * fork-dlls/fork-dlls.txt, written by tools/package-autorun.py, lists them:
 *
 *     commit 1c8f943f7c
 *     system32/wow64.dll 1048576 fex
 *
 * The commit is the runtime's (AUTORUN_COMMIT): a module and the runtime it
 * was built with go together, and a list from another build is left alone.
 * A module is used only when its file has the size the list gives (a copy
 * cut short is not), and "fex" says it needs the fork's FEX as the CPU
 * module (BTCpuSuspendLocalThread with its thread state in pages the
 * runtime can protect). Without the folder nothing changes.
 *
 * Nothing here needs libnx or Wine's headers, so the host tests run it.
 */

#ifndef __WINE_HORIZON_FORK_DLLS_H
#define __WINE_HORIZON_FORK_DLLS_H

#include <stddef.h>
#include <string.h>

#define HORIZON_FORK_DLLS_FOLDER "fork-dlls"
#define HORIZON_FORK_DLLS_LIST   "fork-dlls.txt"
#define HORIZON_FORK_DLLS_MAX    16

/* What a module needs besides itself. */
#define HORIZON_FORK_DLL_NEEDS_FEX 1u

struct horizon_fork_dll
{
    char path[72];            /* "system32/wow64.dll", lower case */
    unsigned long long size;
    unsigned int needs;       /* HORIZON_FORK_DLL_NEEDS_* */
};

struct horizon_fork_dlls
{
    char commit[48];
    unsigned int count;
    struct horizon_fork_dll dlls[HORIZON_FORK_DLLS_MAX];
};

static inline char horizon_fork_dlls_lower( char c )
{
    return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

static inline int horizon_fork_dlls_name_char( char c )
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-';
}

/* The list's lines, from fork-dlls.txt's bytes. A line it cannot read makes
 * the whole list unusable (returns -1, count 0): a damaged list replaces
 * nothing. Blank lines and lines starting with # are skipped. */
static inline int horizon_fork_dlls_parse( const char *data, size_t size, struct horizon_fork_dlls *set )
{
    size_t pos = 0;

    set->commit[0] = 0;
    set->count = 0;
    while (pos < size)
    {
        size_t end = pos, i, len;
        const char *line = data + pos;

        while (end < size && data[end] != '\n') end++;
        len = end - pos;
        pos = end + 1;
        if (len && line[len - 1] == '\r') len--;
        if (!len || line[0] == '#') continue;
        if (len > 7 && !memcmp( line, "commit ", 7 ))
        {
            if (len - 7 >= sizeof(set->commit)) goto bad;
            for (i = 7; i < len; i++) if (!horizon_fork_dlls_name_char( line[i] )) goto bad;
            memcpy( set->commit, line + 7, len - 7 );
            set->commit[len - 7] = 0;
            continue;
        }
        {
            struct horizon_fork_dll *dll;
            unsigned long long value = 0;
            size_t folder, name = 0, j;

            if (set->count == HORIZON_FORK_DLLS_MAX) goto bad;
            dll = &set->dlls[set->count];
            if (len > 9 && !memcmp( line, "system32/", 9 )) folder = 9;
            else if (len > 9 && !memcmp( line, "syswow64/", 9 )) folder = 9;
            else goto bad;
            for (i = folder; i < len && horizon_fork_dlls_name_char( line[i] ); i++) name++;
            if (!name || i == len || line[i] != ' ' || i >= sizeof(dll->path)) goto bad;
            /* A name of dots only would leave the folder. */
            for (j = folder; j < i && line[j] == '.'; j++) ;
            if (j == i) goto bad;
            for (j = 0; j < i; j++) dll->path[j] = horizon_fork_dlls_lower( line[j] );
            dll->path[i] = 0;
            for (j = 0; j < set->count; j++) if (!strcmp( set->dlls[j].path, dll->path )) goto bad;
            if (++i == len || line[i] < '0' || line[i] > '9') goto bad;
            while (i < len && line[i] >= '0' && line[i] <= '9')
            {
                if (value > (1ull << 40)) goto bad;
                value = value * 10 + (line[i++] - '0');
            }
            if (!value) goto bad;
            dll->size = value;
            dll->needs = 0;
            while (i < len)
            {
                size_t word;

                if (line[i++] != ' ') goto bad;
                for (word = i; i < len && line[i] != ' '; i++) ;
                if (i - word == 3 && !memcmp( line + word, "fex", 3 )) dll->needs |= HORIZON_FORK_DLL_NEEDS_FEX;
                else goto bad;
            }
            set->count++;
        }
    }
    if (!set->commit[0]) goto bad;
    return 0;
bad:
    set->commit[0] = 0;
    set->count = 0;
    return -1;
}

/* The fork module a Unix name opens, or -1: windows is the folder that is
 * C:\windows (sdmc:/switch/wine/drive_c/windows), and the name is a module
 * of the list right in its system32 or syswow64 folder. The card does not
 * tell case apart, and a name may carry a doubled slash, so neither counts. */
static inline int horizon_fork_dlls_find( const struct horizon_fork_dlls *set, const char *windows,
                                          const char *unix_name )
{
    const char *rest = unix_name;
    unsigned int i;

    if (!set || !set->count || !windows || !unix_name) return -1;
    while (*windows)
    {
        char a = horizon_fork_dlls_lower( *windows++ ), b = horizon_fork_dlls_lower( *rest++ );

        if (a != b) return -1;
        if (a == '/') while (*rest == '/') rest++;
    }
    if (*rest != '/') return -1;
    while (*rest == '/') rest++;
    for (i = 0; i < set->count; i++)
    {
        const char *want = set->dlls[i].path, *have = rest;

        while (*want && horizon_fork_dlls_lower( *have ) == *want)
        {
            if (*want == '/') while (have[1] == '/') have++;
            want++;
            have++;
        }
        if (!*want && !*have) return i;
    }
    return -1;
}

/* The fork module an NT name such as \??\C:\windows\syswow64\dinput8.dll
 * names, or -1: only its last folder and its name count. The module loader
 * (loader.c, load_builtin) asks it of a Wine builtin found in a system
 * folder: such a file is swapped for the DLL repository's builtin of the same
 * name, and a fork module, which the open has already put in its place, must
 * be kept. The 32-bit dinput8.dll of an early build never ran for that: The Wolf Among Us
 * died at the same dinput8.dll+0xbff8 as before its fix.
 *
 * The runtime maps system32's ntdll.dll from fork-dlls by its Unix path
 * (runtime.c, map_pe_image), and the section has that path for a name:
 * sdmc:/switch/wine/fork-dlls/system32/ntdll.dll. With backslashes alone
 * ending a folder, the ntdll.dll with the heap traps never ran either: Wine
 * mapped the DLL repository's in its place, which its crash at that one's
 * ntdll+0x9B88C and the traps' silence showed. A
 * slash ends a folder as well.
 *
 * Every module the open redirects has such a name on the Switch: a module
 * opened by its Windows name gets its Unix path for the section's name (the
 * [REG] DllOverrides lines say sdmc:/switch/wine/drive_c/windows/system32/
 * user32). Once only system32/ntdll.dll was kept so, and
 * combase.dll, dinput8.dll, dinput.dll and wow64.dll, opened from fork-dlls,
 * never ran: the DLL repository's builtin took their place
 * From now on every module of the list is kept by its Unix path too
 * from fork-dlls itself only: a file of the same name
 * elsewhere, such as the DLL repository's opened for writing, is not the
 * fork's, and the line load_builtin writes names the file that runs. */

/* Whether the folder before name[start - 1], the slash that opens system32 or
 * syswow64, is fork-dlls itself: where horizon_fork_dll_redirect (file.c)
 * puts the module it opens. */
static inline int horizon_fork_dlls_in_folder( const unsigned short *name, size_t start )
{
    static const char folder[] = HORIZON_FORK_DLLS_FOLDER;
    size_t len = sizeof(folder) - 1, i;

    if (start < len + 1) return 0;
    for (i = 0; i < len; i++)
    {
        unsigned short c = name[start - 1 - len + i];

        if (c >= 0x80 || horizon_fork_dlls_lower( (char)c ) != folder[i]) return 0;
    }
    return start == len + 1 || name[start - 2 - len] == '/';
}

static inline int horizon_fork_dlls_find_nt( const struct horizon_fork_dlls *set, const unsigned short *name,
                                             size_t len )
{
    size_t start, slashes = 0;
    unsigned int i;

    if (!set || !set->count || !name) return -1;
    for (start = len; start; start--)
        if ((name[start - 1] == '\\' || name[start - 1] == '/') && ++slashes == 2) break;
    if (slashes != 2) return -1;
    if (name[start - 1] == '/' && !horizon_fork_dlls_in_folder( name, start )) return -1;
    for (i = 0; i < set->count; i++)
    {
        const char *want = set->dlls[i].path;
        size_t at = start;

        while (*want && at < len)
        {
            unsigned short c = name[at] == '\\' ? '/' : name[at];

            if (c >= 0x80 || horizon_fork_dlls_lower( (char)c ) != *want) break;
            want++;
            at++;
        }
        if (!*want && at == len) return i;
    }
    return -1;
}

/* Whether an open only reads an existing file: a module is loaded so
 * (GENERIC_READ, FILE_OPEN). One that may write, delete or create keeps the
 * DLL repository's file, so an installer copying over a system module still
 * reaches the real one. */
#define HORIZON_FORK_DLLS_WRITE_ACCESS (0x00000002u /* FILE_WRITE_DATA */ | 0x00000004u /* FILE_APPEND_DATA */ | \
                                        0x00000010u /* FILE_WRITE_EA */ | 0x00000040u /* FILE_DELETE_CHILD */ | \
                                        0x00000100u /* FILE_WRITE_ATTRIBUTES */ | 0x00010000u /* DELETE */ | \
                                        0x00040000u /* WRITE_DAC */ | 0x00080000u /* WRITE_OWNER */ | \
                                        0x02000000u /* MAXIMUM_ALLOWED */ | 0x10000000u /* GENERIC_ALL */ | \
                                        0x40000000u /* GENERIC_WRITE */)

static inline int horizon_fork_dlls_read_only( unsigned int access, unsigned int disposition, unsigned int options )
{
    /* FILE_OPEN, FILE_OPEN_IF of a file that is there */
    if (disposition != 1 && disposition != 3) return 0;
    /* FILE_DIRECTORY_FILE, FILE_DELETE_ON_CLOSE */
    if (options & (0x00000001u | 0x00001000u)) return 0;
    return !(access & HORIZON_FORK_DLLS_WRITE_ACCESS);
}

#endif
