#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <curl/curl.h>
#include <lzma.h>
#include <switch.h>

#include "wine_mono.h"

extern void wine_nx_runtime_trace( const char *message );

#define MONO_ROOT "wine-mono-" WINE_MONO_VERSION
#define MONO_NAME_MAX 1024
/* The largest file in the release is 6.3 MB. */
#define MONO_FILE_MAX (64u << 20)
/* The decoder needs 65 MB for the release's dictionary. */
#define MONO_DECODER_MEMORY (128ull << 20)
#define MONO_CHUNK 65536
#define MONO_MARKER "autorun-wine-mono.txt"
#define MONO_WANTED "cache/wine-mono-wanted.txt"
#define MONO_DECLINED "cache/wine-mono-declined.txt"

/* What the archive has to hash to; a test gives its own archives one. */
static const char *mono_sha256 = WINE_MONO_SHA256;

static void trace( const char *format, ... ) __attribute__((format(printf,1,2)));
static void trace( const char *format, ... )
{
    char line[640];
    va_list args;

    va_start( args, format );
    vsnprintf( line, sizeof(line), format, args );
    va_end( args );
    wine_nx_runtime_trace( line );
}

static int join( char *out, size_t size, const char *a, const char *b )
{
    int length = snprintf( out, size, "%s/%s", a, b );
    return length > 0 && (size_t)length < size;
}

static int make_directory( const char *path )
{
    struct stat st;

    if (!mkdir( path, 0777 )) return 1;
    return errno == EEXIST && !stat( path, &st ) && S_ISDIR( st.st_mode );
}

static int make_directories( const char *path )
{
    char copy[1024], *p;

    if (strlen( path ) >= sizeof(copy)) return 0;
    strcpy( copy, path );
    for (p = strchr( copy, '/' ); p; p = strchr( p + 1, '/' ))
    {
        if (p == copy || p[-1] == ':') continue;
        *p = 0;
        if (!make_directory( copy )) return 0;
        *p = '/';
    }
    return make_directory( copy );
}

static int remove_tree( const char *path )
{
    DIR *directory = opendir( path );
    struct dirent *entry;
    int ok = 1;

    if (!directory) return errno == ENOENT;
    while ((entry = readdir( directory )))
    {
        char child[1280];
        struct stat st;

        if (!strcmp( entry->d_name, "." ) || !strcmp( entry->d_name, ".." )) continue;
        if (!join( child, sizeof(child), path, entry->d_name ) || lstat( child, &st )) { ok = 0; continue; }
        if (S_ISDIR( st.st_mode )) { if (!remove_tree( child )) ok = 0; }
        else if (remove( child )) ok = 0;
    }
    closedir( directory );
    if (rmdir( path )) ok = 0;
    return ok;
}

static int is_directory( const char *path )
{
    struct stat st;
    return !stat( path, &st ) && S_ISDIR( st.st_mode );
}

/* What mscoree loads for a program of this machine is a DLL of that machine. */
static int pe_machine_is( const char *path, unsigned short machine )
{
    unsigned char dos[64], header[6];
    uint32_t offset;
    FILE *file = fopen( path, "rb" );
    int ok;

    if (!file) return 0;
    ok = fread( dos, 1, sizeof(dos), file ) == sizeof(dos) && dos[0] == 'M' && dos[1] == 'Z';
    offset = (uint32_t)dos[0x3c] | (uint32_t)dos[0x3d] << 8 | (uint32_t)dos[0x3e] << 16 | (uint32_t)dos[0x3f] << 24;
    ok = ok && offset >= 64 && offset < 0x10000000 && !fseek( file, offset, SEEK_SET ) &&
         fread( header, 1, sizeof(header), file ) == sizeof(header) && !memcmp( header, "PE\0\0", 4 ) &&
         (header[4] | header[5] << 8) == machine;
    fclose( file );
    return ok;
}

/* mscoree's test (find_mono_dll): the runtime for the program's machine. The
 * class library comes with it. */
static int runtime_complete( const char *dir )
{
    static const struct { const char *path; unsigned short machine; } dlls[] =
        { { "bin/libmono-2.0-x86.dll", 0x014c }, { "bin/libmono-2.0-x86_64.dll", 0x8664 } };
    char path[1280];
    struct stat st;
    size_t i;

    for (i = 0; i < sizeof(dlls) / sizeof(dlls[0]); i++)
        if (!join( path, sizeof(path), dir, dlls[i].path ) || !pe_machine_is( path, dlls[i].machine )) return 0;
    return join( path, sizeof(path), dir, "lib/mono/4.5/mscorlib.dll" ) && !stat( path, &st ) && S_ISREG( st.st_mode );
}

int wine_mono_installed( const char *runtime_dir )
{
    char dir[1024];

    return runtime_dir && join( dir, sizeof(dir), runtime_dir, WINE_MONO_DIR ) && runtime_complete( dir );
}

void wine_mono_installed_version( const char *runtime_dir, char *version, size_t size )
{
    char path[1024], line[128];
    FILE *file;

    if (!size) return;
    version[0] = 0;
    if (!runtime_dir || !join( path, sizeof(path), runtime_dir, WINE_MONO_DIR "/" MONO_MARKER ) ||
        !(file = fopen( path, "r" ))) return;
    while (fgets( line, sizeof(line), file ))
        if (!strncmp( line, "version=", 8 ))
        {
            line[strcspn( line, "\r\n" )] = 0;
            snprintf( version, size, "%s", line + 8 );
            break;
        }
    fclose( file );
}

int wine_mono_card_archive( const char *runtime_dir, char *path, size_t size )
{
    struct stat st;

    return runtime_dir && join( path, size, runtime_dir, WINE_MONO_PARENT "/" WINE_MONO_ARCHIVE ) &&
           !stat( path, &st ) && S_ISREG( st.st_mode );
}

const char *wine_mono_error( enum wine_mono_result result )
{
    switch (result)
    {
    case WINE_MONO_OK: return "Wine Mono is installed.";
    case WINE_MONO_NETWORK: return "Could not download Wine Mono from WineHQ.";
    case WINE_MONO_HASH: return "The downloaded archive failed SHA-256 verification.";
    case WINE_MONO_CARD_ARCHIVE:
        return "The archive copied to the card is not the official " WINE_MONO_ARCHIVE ": it failed SHA-256 "
               "verification. Copy it again, or delete it to download it here.";
    case WINE_MONO_INVALID: return "The Wine Mono archive could not be read.";
    case WINE_MONO_IO: return "Wine Mono could not be written to the SD card.";
    case WINE_MONO_MEMORY: return "Not enough memory to unpack Wine Mono.";
    case WINE_MONO_CANCELLED: return "Installation cancelled.";
    }
    return "Installation failed.";
}

/***********************************************************************
 * What is kept
 */

static const char *const native_libraries[] =
{
    "MonoPosixHelper.dll", "libmono-btls-shared.dll", "PresentationNative_cor3.dll",
    "wpfgfx_cor3.dll", "wmwpfdwhelper.dll",
};
/* Compilers, build tools and game frameworks a game brings itself. */
static const char *const excluded_assemblies[] =
{
    "Microsoft.Build", "Microsoft.CodeAnalysis", "Microsoft.DirectX",
    "Microsoft.Xna.", "WineMono.FNA", "WineMono.XBuild",
};

static int ends_with( const char *text, const char *suffix )
{
    size_t length = strlen( text ), suffix_length = strlen( suffix );
    return length >= suffix_length && !strcmp( text + length - suffix_length, suffix );
}

/* tools/wine_mono_payload.py's is_runtime_file, for a path inside the release's
 * folder: the runtimes, their configuration, their native helpers, and the
 * 4.5 profile's assemblies and the GAC without what is excluded. */
static int runtime_file( const char *path )
{
    const char *parts[16], *name;
    size_t lengths[16], i;
    int n = 0;

    while (*path)
    {
        const char *slash = strchr( path, '/' );
        size_t length = slash ? (size_t)(slash - path) : strlen( path );

        if (!length || n == 16) return 0;
        parts[n] = path;
        lengths[n++] = length;
        path += length;
        if (*path) path++;
    }
    if (!n) return 0;
#define PART(i, text) (lengths[i] == sizeof(text) - 1 && !memcmp( parts[i], text, sizeof(text) - 1 ))
    name = parts[n - 1];
    if (PART( 0, "bin" ))
        return n == 2 && (!strcmp( name, "libmono-2.0-x86.dll" ) || !strcmp( name, "libmono-2.0-x86_64.dll" ));
    if (n >= 2 && PART( 0, "etc" ) && PART( 1, "mono" )) return n >= 3 && !PART( 2, "mconfig" );
    if (n >= 2 && PART( 0, "lib" ) && (PART( 1, "x86" ) || PART( 1, "x86_64" )))
    {
        if (n != 3) return 0;
        for (i = 0; i < sizeof(native_libraries) / sizeof(native_libraries[0]); i++)
            if (!strcmp( name, native_libraries[i] )) return 1;
        return 0;
    }
    if (n < 4 || !PART( 0, "lib" ) || !PART( 1, "mono" ) || !(PART( 2, "gac" ) || PART( 2, "4.5" ))) return 0;
    for (i = 0; i < sizeof(excluded_assemblies) / sizeof(excluded_assemblies[0]); i++)
        if (!strncmp( name, excluded_assemblies[i], strlen( excluded_assemblies[i] ) )) return 0;
    if (PART( 2, "4.5" ) && n > 4 && !PART( 3, "Facades" )) return 0;
#undef PART
    return ends_with( name, ".dll" ) || ends_with( name, ".dll.config" );
}

/***********************************************************************
 * The archive
 */

struct mono_reader
{
    /* 1 when all of it came. */
    int (*read)( struct mono_reader *reader, void *data, size_t size );
    unsigned long long consumed, total;
};

struct xz_reader
{
    struct mono_reader base;
    FILE *file;
    lzma_stream stream;
    int ended;
    unsigned char input[MONO_CHUNK];
};

static int xz_read( struct mono_reader *base, void *data, size_t size )
{
    struct xz_reader *r = (struct xz_reader *)base;

    r->stream.next_out = data;
    r->stream.avail_out = size;
    while (r->stream.avail_out)
    {
        lzma_ret ret;

        if (r->ended) return 0;
        if (!r->stream.avail_in && !feof( r->file ))
        {
            r->stream.next_in = r->input;
            r->stream.avail_in = fread( r->input, 1, sizeof(r->input), r->file );
            if (ferror( r->file )) return 0;
        }
        ret = lzma_code( &r->stream, r->stream.avail_in ? LZMA_RUN : LZMA_FINISH );
        r->base.consumed = r->stream.total_in;
        if (ret == LZMA_STREAM_END) r->ended = 1;
        else if (ret != LZMA_OK) return 0;
    }
    return 1;
}

struct mono_entry
{
    char *path;      /* inside the release's folder */
    char *target;    /* a link's file, inside it too; NULL for a file */
    int kept;
};

struct mono_unpack
{
    struct mono_reader *reader;
    const char *dest;
    struct mono_entry *entries;
    size_t count, capacity;
    unsigned int files;
    unsigned long long bytes;
    char made[1024];         /* the last folder made */
    unsigned char *buffer;   /* MONO_CHUNK */
    wine_mono_progress progress;
    void *opaque;
    char why[384];
};

static enum wine_mono_result fail( struct mono_unpack *u, enum wine_mono_result result, const char *what, const char *name )
{
    if (!u->why[0]) snprintf( u->why, sizeof(u->why), "%.80s%s%.290s", what, name ? ": " : "", name ? name : "" );
    return result;
}

static struct mono_entry *find_entry( struct mono_unpack *u, const char *path )
{
    size_t i;

    for (i = 0; i < u->count; i++) if (!strcmp( u->entries[i].path, path )) return &u->entries[i];
    return NULL;
}

static enum wine_mono_result add_entry( struct mono_unpack *u, const char *path, const char *target, int kept )
{
    struct mono_entry *entry;
    size_t i;

    /* The card does not tell case apart: two names that differ in it would be one file. */
    if (kept)
        for (i = 0; i < u->count; i++)
            if (u->entries[i].kept && !strcasecmp( u->entries[i].path, path ))
                return fail( u, WINE_MONO_INVALID, "Duplicate Wine Mono path", path );
    if (find_entry( u, path )) return fail( u, WINE_MONO_INVALID, "Duplicate Wine Mono path", path );
    if (u->count == u->capacity)
    {
        size_t capacity = u->capacity ? u->capacity * 2 : 512;
        struct mono_entry *grown = realloc( u->entries, capacity * sizeof(*grown) );

        if (!grown) return WINE_MONO_MEMORY;
        u->entries = grown;
        u->capacity = capacity;
    }
    entry = &u->entries[u->count];
    if (!(entry->path = strdup( path ))) return WINE_MONO_MEMORY;
    entry->target = target ? strdup( target ) : NULL;
    if (target && !entry->target) { free( entry->path ); return WINE_MONO_MEMORY; }
    entry->kept = kept;
    u->count++;
    return WINE_MONO_OK;
}

static unsigned long long octal( const unsigned char *field, size_t length, int *ok )
{
    unsigned long long value = 0;
    size_t i = 0;

    while (i < length && field[i] == ' ') i++;
    for (; i < length && field[i] && field[i] != ' '; i++)
    {
        if (field[i] < '0' || field[i] > '7' || value > (UINT64_MAX >> 3)) { *ok = 0; return 0; }
        value = value * 8 + field[i] - '0';
    }
    return value;
}

static int skip( struct mono_unpack *u, unsigned long long size )
{
    while (size)
    {
        size_t part = size < MONO_CHUNK ? (size_t)size : MONO_CHUNK;

        if (!u->reader->read( u->reader, u->buffer, part )) return 0;
        size -= part;
    }
    return 1;
}

/* A name in the archive: inside the release's folder, without a way out of it. */
static int valid_name( const char *name )
{
    const char *p;

    if (strncmp( name, MONO_ROOT, strlen( MONO_ROOT ) ) || (name[strlen( MONO_ROOT )] && name[strlen( MONO_ROOT )] != '/') ||
        strchr( name, '\\' ) || strchr( name, ':' ))
        return 0;
    for (p = name; p; p = strchr( p, '/' ))
    {
        if (*p == '/') p++;
        if (!strncmp( p, "..", 2 ) && (!p[2] || p[2] == '/')) return 0;
    }
    return 1;
}

/* A link's file, from the folder the link is in: inside the release's folder,
 * relative to it, or 0. */
static int link_target( const char *link, const char *target, char *out, size_t size )
{
    char path[MONO_NAME_MAX * 2 + 2], *parts[256], *p, *save = NULL;
    size_t n = 0, i, used = 0;
    const char *slash = strrchr( link, '/' );

    if (!target[0] || target[0] == '/' || strchr( target, '\\' ) || strchr( target, ':' ) ||
        (size_t)snprintf( path, sizeof(path), "%.*s/%s", slash ? (int)(slash - link) : 0, link, target ) >= sizeof(path))
        return 0;
    for (p = strtok_r( path, "/", &save ); p; p = strtok_r( NULL, "/", &save ))
    {
        if (!strcmp( p, "." )) continue;
        if (!strcmp( p, ".." ))
        {
            if (!n) return 0;
            n--;
            continue;
        }
        if (n == sizeof(parts) / sizeof(parts[0])) return 0;
        parts[n++] = p;
    }
    /* The release's folder and something in it. */
    if (n < 2 || strcmp( parts[0], MONO_ROOT )) return 0;
    for (i = 1; i < n; i++)
    {
        int length = snprintf( out + used, size - used, "%s%s", i > 1 ? "/" : "", parts[i] );

        if (length < 0 || (size_t)length >= size - used) return 0;
        used += length;
    }
    return 1;
}

static FILE *create_file( struct mono_unpack *u, const char *relative )
{
    char path[1280], folder[1280], *slash;

    if (!join( path, sizeof(path), u->dest, relative )) return NULL;
    strcpy( folder, path );
    if ((slash = strrchr( folder, '/' ))) *slash = 0;
    if (strcmp( folder, u->made ))
    {
        if (!make_directories( folder ) || strlen( folder ) >= sizeof(u->made)) return NULL;
        strcpy( u->made, folder );
    }
    return fopen( path, "wb" );
}

static enum wine_mono_result extract_file( struct mono_unpack *u, const char *relative, unsigned long long size )
{
    FILE *file = create_file( u, relative );
    int ok = file != NULL;

    if (!file) return fail( u, WINE_MONO_IO, "Could not create", relative );
    while (size && ok)
    {
        size_t part = size < MONO_CHUNK ? (size_t)size : MONO_CHUNK;

        if (!u->reader->read( u->reader, u->buffer, part )) { fclose( file ); return fail( u, WINE_MONO_INVALID, "Truncated", relative ); }
        ok = fwrite( u->buffer, 1, part, file ) == part;
        size -= part;
        u->bytes += part;
    }
    if (fclose( file )) ok = 0;
    if (!ok) return fail( u, WINE_MONO_IO, "Could not write", relative );
    u->files++;
    return WINE_MONO_OK;
}

static enum wine_mono_result copy_file( struct mono_unpack *u, const char *from, const char *to )
{
    char source[1280];
    FILE *input, *output;
    size_t got;
    int ok = 1;

    if (!join( source, sizeof(source), u->dest, from ) || !(input = fopen( source, "rb" )))
        return fail( u, WINE_MONO_IO, "Could not read", from );
    if (!(output = create_file( u, to ))) { fclose( input ); return fail( u, WINE_MONO_IO, "Could not create", to ); }
    while (ok && (got = fread( u->buffer, 1, MONO_CHUNK, input )) > 0)
    {
        ok = fwrite( u->buffer, 1, got, output ) == got;
        u->bytes += got;
    }
    if (ferror( input )) ok = 0;
    fclose( input );
    if (fclose( output )) ok = 0;
    if (!ok) return fail( u, WINE_MONO_IO, "Could not write", to );
    u->files++;
    return WINE_MONO_OK;
}

/* The card has no links: each kept link becomes a copy of its file, which has to
 * be one kept itself. */
static enum wine_mono_result resolve_links( struct mono_unpack *u )
{
    size_t i;

    for (i = 0; i < u->count; i++)
    {
        const struct mono_entry *link = &u->entries[i], *entry = link;
        int depth;
        enum wine_mono_result result;

        if (!link->target || !link->kept) continue;
        for (depth = 0; entry && entry->target && depth < 32; depth++) entry = find_entry( u, entry->target );
        if (entry && entry->target) return fail( u, WINE_MONO_INVALID, "Cyclic Wine Mono link", link->path );
        if (!entry || !entry->kept) return fail( u, WINE_MONO_INVALID, "Invalid Wine Mono link", link->path );
        if ((result = copy_file( u, entry->path, link->path )) != WINE_MONO_OK) return result;
    }
    return WINE_MONO_OK;
}

static enum wine_mono_result unpack( struct mono_unpack *u )
{
    static const char *const required[] =
    {
        "bin/libmono-2.0-x86.dll", "bin/libmono-2.0-x86_64.dll", "lib/mono/4.5/mscorlib.dll",
        "etc/mono/config", "etc/mono/4.5/machine.config",
    };
    unsigned char header[512];
    char long_name[MONO_NAME_MAX] = "", long_link[MONO_NAME_MAX] = "";
    int zero_blocks = 0;
    size_t i;
    enum wine_mono_result result;

    while (zero_blocks < 2)
    {
        char name[MONO_NAME_MAX + 160], link[MONO_NAME_MAX];
        const char *relative;
        unsigned long long size, sum = 0;
        int ok = 1, type;

        if (!u->reader->read( u->reader, header, sizeof(header) )) return fail( u, WINE_MONO_INVALID, "Truncated archive", NULL );
        for (i = 0; i < sizeof(header) && !header[i]; i++);
        if (i == sizeof(header)) { zero_blocks++; continue; }
        zero_blocks = 0;
        for (i = 0; i < sizeof(header); i++) sum += i >= 148 && i < 156 ? ' ' : header[i];
        if (octal( header + 148, 8, &ok ) != sum || !ok) return fail( u, WINE_MONO_INVALID, "Bad tar header", NULL );
        size = octal( header + 124, 12, &ok );
        if (!ok || size > MONO_FILE_MAX) return fail( u, WINE_MONO_INVALID, "Bad tar size", NULL );
        type = header[156];
        if (u->progress && u->progress( u->opaque, WINE_MONO_UNPACK, u->reader->consumed, u->reader->total ))
            return WINE_MONO_CANCELLED;
        /* GNU tar's long names, for the member that follows. */
        if (type == 'L' || type == 'K')
        {
            char *out = type == 'L' ? long_name : long_link;

            if (size >= MONO_NAME_MAX || !u->reader->read( u->reader, out, size ) || !skip( u, (512 - size % 512) % 512 ))
                return fail( u, WINE_MONO_INVALID, "Bad long name", NULL );
            out[size] = 0;
            continue;
        }
        if (long_name[0]) snprintf( name, sizeof(name), "%s", long_name );
        else if (!memcmp( header + 257, "ustar\0", 6 ) && header[345])
            snprintf( name, sizeof(name), "%.155s/%.100s", (const char *)header + 345, (const char *)header );
        else snprintf( name, sizeof(name), "%.100s", (const char *)header );
        if (long_link[0]) snprintf( link, sizeof(link), "%s", long_link );
        else snprintf( link, sizeof(link), "%.100s", (const char *)header + 157 );
        long_name[0] = long_link[0] = 0;
        while (strlen( name ) > 1 && name[strlen( name ) - 1] == '/') name[strlen( name ) - 1] = 0;
        if (!valid_name( name )) return fail( u, WINE_MONO_INVALID, "Invalid Wine Mono path", name );
        relative = name[strlen( MONO_ROOT )] ? name + strlen( MONO_ROOT ) + 1 : "";
        if (type == '5' || !relative[0])
        {
            if (type != '5' || !skip( u, size + (512 - size % 512) % 512 ))
                return fail( u, WINE_MONO_INVALID, "Unsupported Wine Mono member", name );
            continue;
        }
        if (type == '0' || type == 0)
        {
            int kept = runtime_file( relative );

            if ((result = add_entry( u, relative, NULL, kept )) != WINE_MONO_OK) return result;
            result = kept ? extract_file( u, relative, size ) :
                     skip( u, size ) ? WINE_MONO_OK : fail( u, WINE_MONO_INVALID, "Truncated", relative );
            if (result != WINE_MONO_OK) return result;
        }
        else if (type == '2')
        {
            char target[MONO_NAME_MAX];

            if (!link_target( name, link, target, sizeof(target) ))
                return fail( u, WINE_MONO_INVALID, "Invalid Wine Mono link", name );
            if ((result = add_entry( u, relative, target, runtime_file( relative ) )) != WINE_MONO_OK) return result;
            if (!skip( u, size )) return fail( u, WINE_MONO_INVALID, "Truncated", relative );
        }
        else return fail( u, WINE_MONO_INVALID, "Unsupported Wine Mono member", name );
        if (!skip( u, (512 - size % 512) % 512 )) return fail( u, WINE_MONO_INVALID, "Truncated", relative );
    }
    if ((result = resolve_links( u )) != WINE_MONO_OK) return result;
    for (i = 0; i < sizeof(required) / sizeof(required[0]); i++)
    {
        const struct mono_entry *entry = find_entry( u, required[i] );

        if (!entry || !entry->kept) return fail( u, WINE_MONO_INVALID, "Wine Mono archive lacks required runtime files", required[i] );
    }
    if (!runtime_complete( u->dest )) return fail( u, WINE_MONO_INVALID, "Wine Mono runtimes are not x86 and x86-64", NULL );
    return WINE_MONO_OK;
}

static enum wine_mono_result unpack_reader( struct mono_reader *reader, const char *dest,
                                            wine_mono_progress progress, void *opaque,
                                            unsigned int *files, unsigned long long *bytes )
{
    struct mono_unpack u = { .reader = reader, .dest = dest, .progress = progress, .opaque = opaque };
    enum wine_mono_result result;
    size_t i;

    if (!(u.buffer = malloc( MONO_CHUNK ))) return WINE_MONO_MEMORY;
    result = unpack( &u );
    if (result != WINE_MONO_OK && result != WINE_MONO_CANCELLED)
        trace( "[MONO] unpacking stopped: %s", u.why[0] ? u.why : wine_mono_error( result ) );
    *files = u.files;
    *bytes = u.bytes;
    for (i = 0; i < u.count; i++)
    {
        free( u.entries[i].path );
        free( u.entries[i].target );
    }
    free( u.entries );
    free( u.buffer );
    return result;
}

static enum wine_mono_result unpack_xz( const char *archive, const char *dest, wine_mono_progress progress,
                                        void *opaque, unsigned int *files, unsigned long long *bytes )
{
    struct xz_reader *r = calloc( 1, sizeof(*r) );
    lzma_stream init = LZMA_STREAM_INIT;
    struct stat st;
    enum wine_mono_result result;

    if (!r) return WINE_MONO_MEMORY;
    r->stream = init;
    r->base.read = xz_read;
    if (stat( archive, &st ) || !(r->file = fopen( archive, "rb" ))) { free( r ); return WINE_MONO_IO; }
    r->base.total = st.st_size;
    if (lzma_stream_decoder( &r->stream, MONO_DECODER_MEMORY, 0 ) != LZMA_OK)
    {
        fclose( r->file );
        free( r );
        return WINE_MONO_MEMORY;
    }
    result = unpack_reader( &r->base, dest, progress, opaque, files, bytes );
    lzma_end( &r->stream );
    fclose( r->file );
    free( r );
    return result;
}

/***********************************************************************
 * Installing
 */

static int hash_file( const char *path, char hex[65], wine_mono_progress progress, void *opaque, int *cancelled )
{
    static const char digits[] = "0123456789abcdef";
    unsigned char digest[SHA256_HASH_SIZE], *buffer;
    unsigned long long done = 0, total;
    Sha256Context context;
    struct stat st;
    FILE *file;
    size_t got, i;
    int ok = 1;

    *cancelled = 0;
    if (stat( path, &st ) || !(file = fopen( path, "rb" ))) return 0;
    if (!(buffer = malloc( 1 << 20 ))) { fclose( file ); return 0; }
    total = st.st_size;
    sha256ContextCreate( &context );
    while ((got = fread( buffer, 1, 1 << 20, file )) > 0)
    {
        sha256ContextUpdate( &context, buffer, got );
        done += got;
        if (progress && progress( opaque, WINE_MONO_VERIFY, done, total )) { *cancelled = 1; ok = 0; break; }
    }
    if (ferror( file )) ok = 0;
    fclose( file );
    free( buffer );
    sha256ContextGetHash( &context, digest );
    for (i = 0; i < sizeof(digest); i++)
    {
        hex[i * 2] = digits[digest[i] >> 4];
        hex[i * 2 + 1] = digits[digest[i] & 15];
    }
    hex[64] = 0;
    return ok;
}

enum wine_mono_result wine_mono_install_archive( const char *runtime_dir, const char *archive,
                                                 wine_mono_progress progress, void *opaque )
{
    char parent[1024], fresh[1280], final[1280], old[1280], marker[1400], hex[65], text[512];
    unsigned long long bytes = 0;
    unsigned int files = 0;
    enum wine_mono_result result;
    FILE *file;
    int cancelled, ok, length;

    if (!runtime_dir || !archive) return WINE_MONO_INVALID;
    if (!hash_file( archive, hex, progress, opaque, &cancelled ))
        return cancelled ? WINE_MONO_CANCELLED : WINE_MONO_IO;
    if (strcmp( hex, mono_sha256 ))
    {
        trace( "[MONO] %s has SHA-256 %s, not %s", archive, hex, mono_sha256 );
        return WINE_MONO_HASH;
    }
    if (!join( parent, sizeof(parent), runtime_dir, WINE_MONO_PARENT ) || !make_directories( parent ) ||
        !join( fresh, sizeof(fresh), parent, "mono-2.0.new" ) || !join( final, sizeof(final), parent, "mono-2.0" ) ||
        !join( old, sizeof(old), parent, "mono-2.0.old" ) || !join( marker, sizeof(marker), fresh, MONO_MARKER ))
        return WINE_MONO_IO;
    /* What a stopped install left. */
    remove_tree( fresh );
    if (!make_directory( fresh )) return WINE_MONO_IO;
    result = unpack_xz( archive, fresh, progress, opaque, &files, &bytes );
    if (result == WINE_MONO_OK)
    {
        length = snprintf( text, sizeof(text), "version=%s\nsha256=%s\nsource=%s\nfiles=%u\nbytes=%llu\n",
                           WINE_MONO_VERSION, mono_sha256, WINE_MONO_URL, files, bytes );
        ok = (file = fopen( marker, "w" )) != NULL;
        if (file && fwrite( text, 1, length, file ) != (size_t)length) ok = 0;
        if (file && fclose( file )) ok = 0;
        if (!ok) result = WINE_MONO_IO;
    }
    /* The old runtime goes aside only once the new one is whole, and comes back
     * if the new one cannot take its place. */
    if (result == WINE_MONO_OK)
    {
        remove_tree( old );
        if (is_directory( final ) && rename( final, old )) result = WINE_MONO_IO;
        else if (rename( fresh, final ))
        {
            rename( old, final );
            result = WINE_MONO_IO;
        }
        else remove_tree( old );
    }
    if (result != WINE_MONO_OK) remove_tree( fresh );
    trace( "[MONO] Wine Mono " WINE_MONO_VERSION " from %s: %s (%u files, %llu KB in " WINE_MONO_DIR ")",
           archive, result == WINE_MONO_OK ? "installed" : wine_mono_error( result ), files, bytes >> 10 );
    return result;
}

struct download
{
    FILE *file;
    unsigned long long size;
    wine_mono_progress progress;
    void *opaque;
};

static size_t download_write( void *data, size_t size, size_t count, void *opaque )
{
    struct download *d = opaque;

    if (count && size > SIZE_MAX / count) return 0;
    if (d->size + size * count > WINE_MONO_ARCHIVE_SIZE * 2) return 0;
    if (fwrite( data, size, count, d->file ) != count) return 0;
    d->size += size * count;
    return size * count;
}

static int download_progress( void *opaque, curl_off_t total, curl_off_t current, curl_off_t up_total, curl_off_t up_current )
{
    struct download *d = opaque;

    (void)up_total;
    (void)up_current;
    return d->progress && d->progress( d->opaque, WINE_MONO_DOWNLOAD, current > 0 ? (unsigned long long)current : 0,
                                       total > 0 ? (unsigned long long)total : WINE_MONO_ARCHIVE_SIZE );
}

static enum wine_mono_result download( const char *path, wine_mono_progress progress, void *opaque )
{
    struct download d = { .progress = progress, .opaque = opaque };
    char error[CURL_ERROR_SIZE] = "";
    CURL *curl;
    CURLcode code;
    long status = 0;
    int closed;

    if (!(d.file = fopen( path, "wb" ))) return WINE_MONO_IO;
    if (curl_global_init( CURL_GLOBAL_DEFAULT ) != CURLE_OK || !(curl = curl_easy_init()))
    {
        fclose( d.file );
        remove( path );
        return WINE_MONO_NETWORK;
    }
    curl_easy_setopt( curl, CURLOPT_URL, WINE_MONO_URL );
    curl_easy_setopt( curl, CURLOPT_WRITEFUNCTION, download_write );
    curl_easy_setopt( curl, CURLOPT_WRITEDATA, &d );
    curl_easy_setopt( curl, CURLOPT_FOLLOWLOCATION, 1L );
    curl_easy_setopt( curl, CURLOPT_MAXREDIRS, 5L );
    curl_easy_setopt( curl, CURLOPT_CONNECTTIMEOUT, 12L );
    /* 41 MB on a slow network takes minutes: a stalled one is what stops it. */
    curl_easy_setopt( curl, CURLOPT_LOW_SPEED_LIMIT, 1024L );
    curl_easy_setopt( curl, CURLOPT_LOW_SPEED_TIME, 30L );
    curl_easy_setopt( curl, CURLOPT_NOSIGNAL, 1L );
    curl_easy_setopt( curl, CURLOPT_USERAGENT, "Autorun/WineMono" );
    curl_easy_setopt( curl, CURLOPT_ERRORBUFFER, error );
    curl_easy_setopt( curl, CURLOPT_NOPROGRESS, 0L );
    curl_easy_setopt( curl, CURLOPT_XFERINFOFUNCTION, download_progress );
    curl_easy_setopt( curl, CURLOPT_XFERINFODATA, &d );
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt( curl, CURLOPT_PROTOCOLS_STR, "https" );
    curl_easy_setopt( curl, CURLOPT_REDIR_PROTOCOLS_STR, "https" );
#else
    curl_easy_setopt( curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS );
    curl_easy_setopt( curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS );
#endif
    code = curl_easy_perform( curl );
    curl_easy_getinfo( curl, CURLINFO_RESPONSE_CODE, &status );
    curl_easy_cleanup( curl );
    closed = !fclose( d.file );
    trace( "[MONO] download of " WINE_MONO_URL ": curl=%d (%s), http=%ld, %llu bytes", (int)code,
           error[0] ? error : curl_easy_strerror( code ), status, d.size );
    if (code == CURLE_OK && status >= 200 && status < 300 && closed) return WINE_MONO_OK;
    remove( path );
    if (code == CURLE_ABORTED_BY_CALLBACK) return WINE_MONO_CANCELLED;
    return code == CURLE_WRITE_ERROR || !closed ? WINE_MONO_IO : WINE_MONO_NETWORK;
}

enum wine_mono_result wine_mono_install( const char *runtime_dir, wine_mono_progress progress, void *opaque )
{
    char path[1024], folder[1024];
    enum wine_mono_result result;

    if (!runtime_dir) return WINE_MONO_INVALID;
    /* Copied by hand, for a console without a network: kept, it is the player's. */
    if (wine_mono_card_archive( runtime_dir, path, sizeof(path) ))
    {
        result = wine_mono_install_archive( runtime_dir, path, progress, opaque );
        return result == WINE_MONO_HASH ? WINE_MONO_CARD_ARCHIVE : result;
    }
    if (!join( folder, sizeof(folder), runtime_dir, "cache" ) || !make_directories( folder ) ||
        !join( path, sizeof(path), folder, WINE_MONO_ARCHIVE ".download" ))
        return WINE_MONO_IO;
    if ((result = download( path, progress, opaque )) != WINE_MONO_OK) return result;
    result = wine_mono_install_archive( runtime_dir, path, progress, opaque );
    remove( path );
    return result;
}

/***********************************************************************
 * A program that asked for it
 */

int wine_mono_missing_line( const char *line )
{
    return line && strstr( line, ":err:mscoree:" ) && strstr( line, "Wine Mono is not installed" );
}

static int wanted_path( const char *runtime_dir, char *path, size_t size )
{
    return runtime_dir && join( path, size, runtime_dir, MONO_WANTED );
}

void wine_mono_note_wanted( const char *runtime_dir, const char *program )
{
    char path[1024], folder[1024];
    FILE *file;

    if (!program || !program[0] || !wanted_path( runtime_dir, path, sizeof(path) ) ||
        !join( folder, sizeof(folder), runtime_dir, "cache" ) || !make_directories( folder ) ||
        !(file = fopen( path, "w" ))) return;
    fprintf( file, "%s\n", program );
    fclose( file );
}

int wine_mono_wanted( const char *runtime_dir, const char *program )
{
    char path[1024], line[1024];
    FILE *file;
    int wanted = 0;

    if (!program || !wanted_path( runtime_dir, path, sizeof(path) ) || !(file = fopen( path, "r" ))) return 0;
    if (fgets( line, sizeof(line), file ))
    {
        line[strcspn( line, "\r\n" )] = 0;
        wanted = !strcasecmp( line, program );
    }
    fclose( file );
    return wanted;
}

void wine_mono_forget_wanted( const char *runtime_dir )
{
    char path[1024];

    if (wanted_path( runtime_dir, path, sizeof(path) )) remove( path );
}

int wine_mono_declined( const char *runtime_dir, const char *program )
{
    char path[1024], line[1024];
    FILE *file;
    int declined = 0;

    if (!program || !runtime_dir || !join( path, sizeof(path), runtime_dir, MONO_DECLINED ) ||
        !(file = fopen( path, "r" ))) return 0;
    while (!declined && fgets( line, sizeof(line), file ))
    {
        line[strcspn( line, "\r\n" )] = 0;
        declined = !strcasecmp( line, program );
    }
    fclose( file );
    return declined;
}

void wine_mono_decline( const char *runtime_dir, const char *program )
{
    char path[1024], folder[1024];
    FILE *file;

    if (!program || !program[0] || wine_mono_declined( runtime_dir, program ) ||
        !join( path, sizeof(path), runtime_dir, MONO_DECLINED ) ||
        !join( folder, sizeof(folder), runtime_dir, "cache" ) || !make_directories( folder ) ||
        !(file = fopen( path, "a" ))) return;
    fprintf( file, "%s\n", program );
    fclose( file );
}
