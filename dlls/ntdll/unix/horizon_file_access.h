/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
#ifndef WINE_HORIZON_FILE_ACCESS_H
#define WINE_HORIZON_FILE_ACCESS_H

#include <stdlib.h>
#include <string.h>

/* File generic mapping from server/file.c. Keep this usable by the standalone
 * Horizon build too; tests compare these masks with Wine's winnt.h constants. */
static inline unsigned int horizon_file_map_access( unsigned int access )
{
    unsigned int mapped = access & ~0xf0000000u;
    if (access & 0x80000000u) mapped |= 0x00120089u; /* FILE_GENERIC_READ */
    if (access & 0x40000000u) mapped |= 0x00120116u; /* FILE_GENERIC_WRITE */
    if (access & 0x20000000u) mapped |= 0x001200a0u; /* FILE_GENERIC_EXECUTE */
    if (access & 0x10000000u) mapped |= 0x001f01ffu; /* FILE_ALL_ACCESS */
    return mapped;
}

/* wineserver's check_sharing for a regular file: the handles the path already
 * has open allow what all their sharing modes allow and use what any of them
 * uses (access mapped, sharing as FILE_SHARE_*). A new handle may not use what
 * they do not share, nor refuse to share what they use -- unless it asks for
 * no data access at all, as an attributes query does. The Sims 2 opens each
 * of its packages to read, sharing reads only, then to write while that handle
 * is open: Windows answers that with a sharing violation. */
static inline int horizon_file_sharing_violation( unsigned int existing_access, unsigned int existing_sharing,
                                                  unsigned int access, unsigned int sharing )
{
    const unsigned int read = 0x0021, write = 0x0006, del = 0x00010000; /* READ_DATA|EXECUTE, WRITE|APPEND_DATA */

    if (((access & read) && !(existing_sharing & 1)) ||   /* FILE_SHARE_READ */
        ((access & write) && !(existing_sharing & 2)) ||  /* FILE_SHARE_WRITE */
        ((access & del) && !(existing_sharing & 4)))      /* FILE_SHARE_DELETE */
        return 1;
    if (!(access & (read | write | del))) return 0;
    return ((existing_access & read) && !(sharing & 1)) ||
           ((existing_access & write) && !(sharing & 2)) ||
           ((existing_access & del) && !(sharing & 4));
}

/* FILE_APPEND_DATA is also included in GENERIC_WRITE. Only an append-only
 * handle should force O_APPEND; normal writable handles must support seeking. */
static inline int horizon_file_access_mode( unsigned int access )
{
    unsigned int mapped = horizon_file_map_access( access );
    int read = !!(mapped & 1u), write = !!(mapped & 6u);
    int flags = read && write ? O_RDWR : write ? O_WRONLY : O_RDONLY;
    if ((mapped & 4u) && !(mapped & 2u)) flags |= O_APPEND;
    return flags;
}

/* Whether a descriptor the server already holds, opened for fd_access, can
 * serve a new open for access with these open() flags. The SD card refuses a
 * second open of a file while it is open for writing (FS result 0xe02, EIO in
 * libnx), where Windows lets two handles that share each other's access both
 * open it: Mewgenics keeps its save open read-write in SQLite and opens it
 * again read-only to copy it, and the copy found no database and crashed
 * Such an open takes a dup() of the descriptor there
 * instead, which libsysbase backs with the same open file. It may not
 * truncate or insist on creating, which a shared descriptor cannot do for
 * it, and append-only must match, since O_APPEND belongs to the descriptor. */
static inline int horizon_file_fd_serves( unsigned int fd_access, unsigned int access, int flags )
{
    int have = horizon_file_access_mode( fd_access ), need = horizon_file_access_mode( access );

    if (flags & (O_TRUNC | O_EXCL)) return 0;
    if ((have & O_APPEND) != (need & O_APPEND)) return 0;
    have &= O_ACCMODE;
    need &= O_ACCMODE;
    if (need == O_RDONLY) return have != O_WRONLY;
    if (need == O_WRONLY) return have != O_RDONLY;
    return have == O_RDWR;
}

/* An open that asks for none of the file's data: no reading, writing,
 * appending, executing or deleting, only its security, attributes or
 * synchronization, as SetFileSecurity opens with READ_CONTROL|WRITE_DAC, and
 * nothing to create or truncate. Windows opens that whoever has the file open,
 * and checks no sharing for it; the SD card refuses even to read a file open
 * for writing (FS result 0xe02, EIO in libnx), and refused Splinter Cell:
 * Chaos Theory each saved game and its settings this way (c000000d). */
static inline int horizon_file_metadata_only( unsigned int access, int flags )
{
    unsigned int mapped = horizon_file_map_access( access );

    /* FILE_READ_DATA, WRITE_DATA, APPEND_DATA, EXECUTE; DELETE */
    if (mapped & (0x0001u | 0x0002u | 0x0004u | 0x0020u | 0x00010000u)) return 0;
    return !(flags & (O_TRUNC | O_EXCL));
}

/* The rights a handle needs to set the parts of a security descriptor
 * security_info names, as wineserver's set_security_object asks for them:
 * WRITE_OWNER for its owner, group or label, WRITE_DAC for the DACL,
 * ACCESS_SYSTEM_SECURITY for the SACL. */
static inline unsigned int horizon_security_set_access( unsigned int security_info )
{
    unsigned int access = 0;

    if (security_info & (0x1u | 0x2u | 0x10u)) access |= 0x00080000u; /* OWNER|GROUP|LABEL -> WRITE_OWNER */
    if (security_info & 0x4u) access |= 0x00040000u;                  /* DACL -> WRITE_DAC */
    if (security_info & 0x8u) access |= 0x01000000u;                  /* SACL -> ACCESS_SYSTEM_SECURITY */
    return access;
}

/* The rights a handle needs to read the parts of a security descriptor
 * security_info names, as wineserver's get_security_object asks for them:
 * READ_CONTROL always, ACCESS_SYSTEM_SECURITY besides for the SACL. */
static inline unsigned int horizon_security_get_access( unsigned int security_info )
{
    /* READ_CONTROL; SACL -> ACCESS_SYSTEM_SECURITY */
    return 0x00020000u | (security_info & 0x8u ? 0x01000000u : 0);
}

/* Status for opening an existing directory without FILE_DIRECTORY_FILE, as
 * wineserver's open_fd decides: CreateFileW with backup semantics may open a
 * directory, FILE_NON_DIRECTORY_FILE refuses one, and a disposition that would
 * create or truncate collides with it. libnx cannot open() a directory, so the
 * Horizon server asks this after open() fails on a path opendir() accepts. */
static inline unsigned int horizon_directory_open_status( unsigned int options, int flags )
{
    if (options & 0x00000040u) return 0xc00000bau;           /* STATUS_FILE_IS_A_DIRECTORY */
    if (flags & (O_EXCL | O_TRUNC)) return 0xc0000035u;      /* STATUS_OBJECT_NAME_COLLISION */
    return 0;
}

/* FileDispositionInformation(Ex), as wineserver's set_fd_disposition decides:
 * FILE_DISPOSITION_ON_CLOSE withdraws a FILE_DELETE_ON_CLOSE given at open, and
 * the file goes at its last close if the disposition or that option asks. */
static inline int horizon_disposition_update( unsigned int *options, unsigned int flags )
{
    if (flags & 0x00000008u) *options &= ~0x00001000u;    /* ON_CLOSE clears FILE_DELETE_ON_CLOSE */
    return (flags & 0x00000001u) || (*options & 0x00001000u); /* FILE_DISPOSITION_DELETE */
}

enum horizon_rename_action
{
    HORIZON_RENAME_MOVE,     /* nothing is in the way */
    HORIZON_RENAME_REPLACE,  /* remove the existing target first */
    HORIZON_RENAME_NOTHING,  /* the target is this file already */
};

/* Renaming onto a name that exists, as wineserver's set_fd_name decides: the
 * same file stays as it is, another collides unless FILE_RENAME_REPLACE_IF_EXISTS,
 * and neither a directory nor an open file can be replaced. */
static inline unsigned int horizon_rename_check( int target_exists, int same_file, int target_is_dir,
                                                 int target_open, unsigned int flags,
                                                 enum horizon_rename_action *action )
{
    *action = HORIZON_RENAME_MOVE;
    if (!target_exists) return 0;
    if (same_file)
    {
        *action = HORIZON_RENAME_NOTHING;
        return 0;
    }
    if (!(flags & 0x00000001u)) return 0xc0000035u;          /* STATUS_OBJECT_NAME_COLLISION */
    if (target_is_dir || target_open) return 0xc0000022u;    /* STATUS_ACCESS_DENIED */
    *action = HORIZON_RENAME_REPLACE;
    return 0;
}

/* End of a directory scan, as Wine's get_cached_dir_data reports it: a handle's
 * first query that matches nothing is STATUS_NO_SUCH_FILE, which FindFirstFileW
 * turns into ERROR_FILE_NOT_FOUND; later queries run out with NO_MORE_FILES. */
static inline unsigned int horizon_dir_scan_end_status( int first_query )
{
    return first_query ? 0xc000000fu /* STATUS_NO_SUCH_FILE */ : 0x80000006u /* STATUS_NO_MORE_FILES */;
}

/* Unix name of a directory entry below dir: "." names dir itself and ".." its
 * parent. A device root keeps its slash ("sdmc:/"). Returns malloc'ed memory. */
static inline char *horizon_dir_entry_path( const char *dir, const char *name )
{
    size_t dir_len = strlen( dir ), name_len = strlen( name );
    char *path;

    while (dir_len > 1 && dir[dir_len - 1] == '/' && dir[dir_len - 2] != ':') dir_len--;
    if (!strcmp( name, ".." ))
    {
        size_t parent = dir_len;

        while (parent && dir[parent - 1] != '/') parent--;
        while (parent > 1 && dir[parent - 1] == '/' && dir[parent - 2] != ':') parent--;
        if (parent) dir_len = parent;
        name_len = 0;
    }
    else if (!strcmp( name, "." )) name_len = 0;

    if (!(path = malloc( dir_len + name_len + 2 ))) return NULL;
    memcpy( path, dir, dir_len );
    if (name_len && dir_len && dir[dir_len - 1] != '/') path[dir_len++] = '/';
    memcpy( path + dir_len, name, name_len );
    path[dir_len + name_len] = 0;
    return path;
}

/* Horizon's FAT file systems ignore ASCII case, and two unix names for one
 * file may also differ in repeated or trailing slashes. */
static inline int horizon_unix_path_equal( const char *a, const char *b )
{
    for (;;)
    {
        char ca, cb;

        while (a[0] == '/' && (a[1] == '/' || !a[1])) a++;
        while (b[0] == '/' && (b[1] == '/' || !b[1])) b++;
        ca = *a;
        cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return 0;
        if (!ca) return 1;
        a++;
        b++;
    }
}

/* 16 bytes from a unix name, alike for the names horizon_unix_path_equal calls
 * equal: FSCTL_GET_OBJECT_ID's answer for a file the card gives no inode. */
static inline void horizon_unix_path_hash( const char *path, unsigned char out[16] )
{
    unsigned long long h1 = 0xcbf29ce484222325ull, h2 = 0x6a09e667f3bcc909ull;

    for (;;)
    {
        unsigned char c;

        while (path[0] == '/' && (path[1] == '/' || !path[1])) path++;
        if (!(c = *path++)) break;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        h1 = (h1 ^ c) * 0x100000001b3ull;
        h2 = (h2 + c) * 0x9e3779b97f4a7c15ull;
        h2 ^= h2 >> 31;
    }
    memcpy( out, &h1, sizeof(h1) );
    memcpy( out + 8, &h2, sizeof(h2) );
}
#endif
