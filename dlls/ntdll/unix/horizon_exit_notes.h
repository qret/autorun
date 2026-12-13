/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Why a program that ended by itself ended, in words the launcher can show.
 * Read from Wine's debug output as it passes to the log (debug.c,
 * wine_nx_dbg_write), so it works the same for 64-bit programs, whose loader
 * is ours, and for 32-bit ones, whose loader is the DLL repository's i386
 * ntdll.dll; the note itself is written by the runtime when the program ends
 * (runtime.c, wine_nx_leave_process). Nothing here performs I/O, so the host
 * tests include this header directly (tests/check_exit_notes.py).
 */
#ifndef __WINE_HORIZON_EXIT_NOTES_H
#define __WINE_HORIZON_EXIT_NOTES_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define HORIZON_EXIT_DLL_NOT_FOUND 0xc0000135u

/* The loader's own words when an import is missing (loader.c, import_dll):
 *   0004:err:module:import_dll Library steam_api.dll (which is needed by
 *   L"C:\\DMC\\Binaries\\Win32\\DMC-DevilMayCry.exe") not found
 * Gives the library and the file name of the module that needed it (the path
 * is debugstr_w's, its backslashes doubled, and may be cut short with "...").
 * Not "Loading library ... failed": a library that was found but did not
 * load is another story, which the log tells. */
static inline int horizon_exit_import_missing( const char *line, char *dll, size_t dll_size,
                                               char *by, size_t by_size )
{
    static const char tag[] = ":err:module:import_dll Library ", needed[] = " (which is needed by ";
    static const char tail[] = ") not found";
    const char *name = strstr( line, tag ), *end, *path, *path_end, *base, *p;
    size_t len;

    if (!name || !dll_size || !by_size) return 0;
    name += sizeof(tag) - 1;
    if (!(end = strstr( name, needed )) || end == name) return 0;
    path = end + sizeof(needed) - 1;
    if (!(path_end = strstr( path, tail ))) return 0;
    len = (size_t)(end - name);
    if (len >= dll_size) len = dll_size - 1;
    memcpy( dll, name, len );
    dll[len] = 0;
    if (path[0] == 'L' && path[1] == '"') path += 2;
    if (path_end > path && path_end[-1] == '"') path_end--;
    for (base = p = path; p < path_end; p++) if (*p == '\\' || *p == '/') base = p + 1;
    len = (size_t)(path_end - base);
    if (len >= by_size) len = by_size - 1;
    memcpy( by, base, len );
    by[len] = 0;
    return 1;
}

/* The note for the launcher, or 0 for none: a missing library when the
 * program ended with STATUS_DLL_NOT_FOUND. */
static inline int horizon_exit_note( char *note, size_t size, const char *program, unsigned int exit_code,
                                     const char *dll, const char *by )
{
    if (exit_code == HORIZON_EXIT_DLL_NOT_FOUND && dll && dll[0])
        return snprintf( note, size, "%.60s could not start: %.64s, which %.60s needs, was not found. Check that "
                         "the game's copy is complete (an antivirus may have removed the file). The log in "
                         "switch/wine/logs says where it was looked for.", program, dll,
                         by && by[0] ? by : program );
    if (exit_code == HORIZON_EXIT_DLL_NOT_FOUND)
        return snprintf( note, size, "%.60s could not start: a library it needs was not found. Check that the "
                         "game's copy is complete. The log in switch/wine/logs says which.", program );
    return 0;
}

#endif
