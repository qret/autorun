#ifndef AUTORUN_MEWGENICS_H
#define AUTORUN_MEWGENICS_H

/* Tyler Glaiel's engine keeps a game's settings in
 * %APPDATA%\Glaiel Games\<game>\<SteamID>\settings.txt: a "key value" line
 * each, CRLF. Mewgenics (Mewgenics.exe beside its resources.gpak) reads them
 * into a map, asks the map for each with its own default, so a key that is
 * not there is its default, and writes every key back when it saves. With
 * its defaults it holds about 5.9 GB on a PC, most of it texture atlases
 * kept uncompressed beside the GPU's compressed copies; the values below
 * bring that to about 4.1 GB. Each is set once: a key set is named in
 * autorun-defaults.txt beside settings.txt and never touched again, so what
 * the player chooses afterwards stays. Only keys the file has are set; a
 * file not there yet is made with them, which the game reads as it reads
 * its own. Other games of the engine are not known to have these keys. */

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define GLAIEL_FOLDER "Glaiel Games"
#define GLAIEL_FILE   "settings.txt"
/* Beside settings.txt: the keys set once, one "key value" line each. */
#define GLAIEL_DEFAULTS "autorun-defaults.txt"
#define GLAIEL_STEAM_ID_BASE 76561197960265728ull
/* The game's file is a few kilobytes; larger is not its file. */
#define GLAIEL_LIMIT 65536

struct glaiel_value
{
    const char *key, *value;
    /* Added to a file that has no line of it: a key the game asks for only
     * when it needs it, and so never writes back before. */
    int add;
};

/* Half-size textures (texture_scale_big/small 0.5), atlases of 2048 instead
 * of 4096, coarser curves, no antialiasing and a 64 MB sound cache instead
 * of 200: 5958 -> 4120 MB on a PC, 564 -> 384 MB of video memory. */
static const struct glaiel_value glaiel_values[] =
{
    { "antialias", "0", 0 },
    { "curve_resolution", "2", 0 },
    { "soundeffect_cache_size_mb", "64", 0 },
    /* A warning of the game (its function at 0x9522c0, "WARNING") made the
     * window again, twice, and with it the OpenGL context, when the screen
     * mode is borderless: a white level of Mewgenics came after one
     * The warning asks this key, with
     * one p; suppress_errors, of the game's errors, stays the game's. The
     * game's file has no line of it (a PC's): added. The
     * warning's text is then not shown, and not in [DIALOG]; Mesa's log of
     * a shader that failed is in logs/mesa.txt (runtime_opengl_diagnostics). */
    { "supress_errors", "true", 1 },
    { "texture_atlas_size", "2048", 0 },
    { "texture_scale_big", "0.5", 0 },
    { "texture_scale_small", "0.5", 0 },
};
#define GLAIEL_VALUE_COUNT (sizeof(glaiel_values) / sizeof(glaiel_values[0]))

struct glaiel_game
{
    const char *executable, *data, *folder;
    /* The player's folder this copy's Steam emulator gave on a PC, made when
     * there is none yet and steam_emu.ini names no AccountId. */
    const char *steam_id;
};

static const struct glaiel_game glaiel_games[] =
{
    { "Mewgenics.exe", "resources.gpak", "Mewgenics", "76561197960271872" },
};

static inline const char *glaiel_basename( const char *path )
{
    const char *name = path;

    for (const char *p = path; *p; p++) if (*p == '/' || *p == '\\') name = p + 1;
    return name;
}

/* The game whose program this is, or NULL. */
static inline const struct glaiel_game *glaiel_target( const char *target )
{
    for (size_t i = 0; i < sizeof(glaiel_games) / sizeof(glaiel_games[0]); i++)
        if (!strcasecmp( glaiel_basename( target ), glaiel_games[i].executable )) return &glaiel_games[i];
    return NULL;
}

/* The game's data in the program's folder, in any case. */
static inline int glaiel_folder( const char *dir, const struct glaiel_game *game )
{
    DIR *listing = opendir( dir );
    struct dirent *entry;
    int found = 0;

    if (!listing) return 0;
    while (!found && (entry = readdir( listing )))
        found = !strcasecmp( entry->d_name, game->data );
    closedir( listing );
    return found;
}

static inline int glaiel_append( char *out, size_t *size, size_t limit, const char *text, size_t length )
{
    if (length > limit - *size) return 0;
    memcpy( out + *size, text, length );
    *size += length;
    return 1;
}

/* Which of glaiel_values a line names; GLAIEL_VALUE_COUNT for none. */
static inline size_t glaiel_line_key( const char *text, size_t start, size_t body_end )
{
    size_t key, key_end, i;

    for (key = start; key < body_end && (text[key] == ' ' || text[key] == '\t'); key++) {}
    for (key_end = key; key_end < body_end && text[key_end] != ' ' && text[key_end] != '\t'; key_end++) {}
    for (i = 0; i < GLAIEL_VALUE_COUNT; i++)
        if (key_end - key == strlen( glaiel_values[i].key ) &&
            !memcmp( text + key, glaiel_values[i].key, key_end - key )) break;
    return i;
}

/* The line at *stop: where it starts, where its text ends (before CR LF)
 * and, in *stop, where the next one starts. 0 past the end. */
static inline int glaiel_next_line( const char *text, size_t size, size_t *start, size_t *body_end, size_t *stop )
{
    size_t pos = *stop;

    if (pos >= size) return 0;
    *start = pos;
    while (pos < size && text[pos] != '\n') pos++;
    if (pos < size) pos++;
    *stop = *body_end = pos;
    if (*body_end > *start && text[*body_end - 1] == '\n') (*body_end)--;
    if (*body_end > *start && text[*body_end - 1] == '\r') (*body_end)--;
    return 1;
}

/* The keys autorun-defaults.txt names: each set once already. */
static inline void glaiel_done_keys( const char *text, size_t size, int *done )
{
    size_t start, body_end, stop = 0, i;

    while (glaiel_next_line( text, size, &start, &body_end, &stop ))
        if ((i = glaiel_line_key( text, start, body_end )) < GLAIEL_VALUE_COUNT) done[i] = 1;
}

/* The settings text with each of glaiel_values not done yet set where the
 * file has its key: the line becomes "key value" with its own ending. A
 * key the file does not have is left for a later start, unless the file is
 * being made (create) or the key is one to add, when it gets a CRLF line at
 * the end (after one ending the last line, if it had none). set[] tells
 * which keys were set now, whether or not their line changed. Returns how
 * many lines changed, or -1 when the result would not fit in limit bytes. */
static inline int glaiel_settings_edit( const char *text, size_t size, int create, const int *done, int *set,
                                        char *out, size_t *out_size, size_t limit )
{
    size_t start, body_end, stop = 0, i;
    int changed = 0;

    *out_size = 0;
    for (i = 0; i < GLAIEL_VALUE_COUNT; i++) set[i] = 0;
    while (glaiel_next_line( text, size, &start, &body_end, &stop ))
    {
        char line[128];
        int n;

        i = glaiel_line_key( text, start, body_end );
        if (i == GLAIEL_VALUE_COUNT || done[i])
        {
            if (!glaiel_append( out, out_size, limit, text + start, stop - start )) return -1;
            continue;
        }
        set[i] = 1;
        n = snprintf( line, sizeof(line), "%s %s", glaiel_values[i].key, glaiel_values[i].value );
        if (n < 0 || (size_t)n >= sizeof(line)) return -1;
        if (body_end - start != (size_t)n || memcmp( text + start, line, n )) changed++;
        if (!glaiel_append( out, out_size, limit, line, n ) ||
            !glaiel_append( out, out_size, limit, text + body_end, stop - body_end )) return -1;
    }
    for (i = 0; i < GLAIEL_VALUE_COUNT; i++)
    {
        char line[128];
        int n;

        if (done[i] || set[i] || !(create || glaiel_values[i].add)) continue;
        if (*out_size && out[*out_size - 1] != '\n' && !glaiel_append( out, out_size, limit, "\r\n", 2 ))
            return -1;
        n = snprintf( line, sizeof(line), "%s %s\r\n", glaiel_values[i].key, glaiel_values[i].value );
        if (n < 0 || (size_t)n >= sizeof(line) || !glaiel_append( out, out_size, limit, line, n )) return -1;
        set[i] = 1;
        changed++;
    }
    return changed;
}

/* A whole file into text (GLAIEL_LIMIT + 1 bytes): 1 read, 0 not there, -1
 * unreadable or not a text of the game's size. A file left as
 * name.autorun-old by a write that stopped halfway is taken back first. */
static inline int glaiel_read( const char *path, char *text, size_t *size )
{
    char backup[1100];
    FILE *file;
    int ok, error;

    *size = 0;
    if ((size_t)snprintf( backup, sizeof(backup), "%s.autorun-old", path ) >= sizeof(backup)) return -1;
    file = fopen( path, "rb" );
    error = errno;
    if (!file && error == ENOENT && !rename( backup, path ))
    {
        file = fopen( path, "rb" );
        error = errno;
    }
    if (!file) return error == ENOENT ? 0 : -1;
    *size = fread( text, 1, GLAIEL_LIMIT + 1, file );
    ok = !ferror( file ) && *size <= GLAIEL_LIMIT;
    if (fclose( file ) || !ok || memchr( text, 0, *size )) return -1;
    return 1;
}

/* Written beside the file and put in its place, the old file kept as
 * name.autorun-old until then and taken back if the new one never arrived. */
static inline int glaiel_write( const char *path, const char *text, size_t size )
{
    char temp[1100], backup[1100];
    FILE *file;
    int ok, exists = !access( path, F_OK );

    if ((size_t)snprintf( temp, sizeof(temp), "%s.autorun-new", path ) >= sizeof(temp) ||
        (size_t)snprintf( backup, sizeof(backup), "%s.autorun-old", path ) >= sizeof(backup) ||
        !(file = fopen( temp, "wb" ))) return 0;
    ok = fwrite( text, 1, size, file ) == size;
    if (fflush( file ) || fsync( fileno( file ) )) ok = 0;
    if (fclose( file )) ok = 0;
    if (!ok) { remove( temp ); return 0; }
    if (exists && ((remove( backup ) && errno != ENOENT) || rename( path, backup ))) { remove( temp ); return 0; }
    if (rename( temp, path ))
    {
        if (exists) rename( backup, path );
        remove( temp );
        return 0;
    }
    if (exists) remove( backup );
    return 1;
}

struct glaiel_result
{
    unsigned int files, set, changed, kept, failed, made;
    char last[24];  /* the last player's folder handled */
};

/* One player's folder: settings.txt set where autorun-defaults.txt does not
 * name a key yet, then the keys set now added to autorun-defaults.txt.
 * Returns 0 when something could not be read or written. */
static inline int glaiel_settings_folder( const char *folder, struct glaiel_result *result )
{
    char path[1100], defaults[1100], line[128];
    char *text, *out, *marks;
    size_t size, out_size, marks_size;
    int done[GLAIEL_VALUE_COUNT] = { 0 }, set[GLAIEL_VALUE_COUNT], found, changed, added = 0, ok = 0;
    size_t i;

    if ((size_t)snprintf( path, sizeof(path), "%s/%s", folder, GLAIEL_FILE ) >= sizeof(path) ||
        (size_t)snprintf( defaults, sizeof(defaults), "%s/%s", folder, GLAIEL_DEFAULTS ) >= sizeof(defaults) ||
        !(text = malloc( 3 * (GLAIEL_LIMIT + 1) ))) return 0;
    out = text + GLAIEL_LIMIT + 1;
    marks = out + GLAIEL_LIMIT + 1;
    if (glaiel_read( defaults, marks, &marks_size ) < 0) goto done;
    glaiel_done_keys( marks, marks_size, done );
    for (i = 0; i < GLAIEL_VALUE_COUNT; i++) result->kept += done[i];
    if ((found = glaiel_read( path, text, &size )) < 0) goto done;
    if ((changed = glaiel_settings_edit( text, size, !found, done, set, out, &out_size, GLAIEL_LIMIT )) < 0)
        goto done;
    if (changed && !glaiel_write( path, out, out_size )) goto done;
    result->changed += changed;
    if (!found && changed) result->made++;
    for (i = 0; i < GLAIEL_VALUE_COUNT; i++)
    {
        int n;

        if (!set[i]) continue;
        if (marks_size && marks[marks_size - 1] != '\n' && !glaiel_append( marks, &marks_size, GLAIEL_LIMIT, "\r\n", 2 ))
            goto done;
        n = snprintf( line, sizeof(line), "%s %s\r\n", glaiel_values[i].key, glaiel_values[i].value );
        if (n < 0 || (size_t)n >= sizeof(line) || !glaiel_append( marks, &marks_size, GLAIEL_LIMIT, line, n ))
            goto done;
        result->set++;
        added = 1;
    }
    ok = !added || glaiel_write( defaults, marks, marks_size );
done:
    free( text );
    return ok;
}

static inline int glaiel_steam_id_name( const char *name )
{
    size_t i;

    for (i = 0; name[i]; i++) if (name[i] < '0' || name[i] > '9' || i == 20) return 0;
    return i > 0;
}

/* The player's folder steam_emu.ini beside the game gives: an AccountId
 * that is not commented out, added to the base of individual Steam IDs;
 * else the one this copy gave on a PC. */
static inline void glaiel_steam_id( const struct glaiel_game *game, const char *game_dir, char *out, size_t size )
{
    char path[1100], line[256];
    FILE *file;

    snprintf( out, size, "%s", game->steam_id );
    if ((size_t)snprintf( path, sizeof(path), "%s/steam_emu.ini", game_dir ) >= sizeof(path) ||
        !(file = fopen( path, "r" ))) return;
    while (fgets( line, sizeof(line), file ))
    {
        char *p = line, *end;
        unsigned long long id;

        while (*p == ' ' || *p == '\t') p++;
        if (strncasecmp( p, "AccountId", 9 )) continue;
        p += 9;
        while (*p == ' ' || *p == '\t') p++;
        if (*p++ != '=') continue;
        while (*p == ' ' || *p == '\t') p++;
        id = strtoull( p, &end, 10 );
        if (end == p || !id || id > 0xffffffffull) continue;
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
        if (*end) continue;
        snprintf( out, size, "%llu", GLAIEL_STEAM_ID_BASE + id );
        break;
    }
    fclose( file );
}

static inline int glaiel_make_dirs( char *path )
{
    for (char *p = path + 1; *p; p++) if (*p == '/' && p[-1] != ':')
    {
        *p = 0;
        if (mkdir( path, 0777 ) && errno != EEXIST) { *p = '/'; return 0; }
        *p = '/';
    }
    return !mkdir( path, 0777 ) || errno == EEXIST;
}

/* Every player's folder (one named by a Steam ID) under
 * appdata/Glaiel Games/<game>; with none there, the one steam_emu.ini in
 * game_dir gives is made. */
static inline void glaiel_settings( const char *appdata, const struct glaiel_game *game, const char *game_dir,
                                    struct glaiel_result *result )
{
    char root[1024], path[1100];
    struct dirent *entry;
    DIR *listing;

    memset( result, 0, sizeof(*result) );
    if ((size_t)snprintf( root, sizeof(root), "%s/%s/%s", appdata, GLAIEL_FOLDER, game->folder ) >= sizeof(root))
    {
        result->failed++;
        return;
    }
    if ((listing = opendir( root )))
    {
        while ((entry = readdir( listing )))
        {
            struct stat st;

            if (!glaiel_steam_id_name( entry->d_name ) ||
                (size_t)snprintf( path, sizeof(path), "%s/%s", root, entry->d_name ) >= sizeof(path) ||
                stat( path, &st ) || !S_ISDIR( st.st_mode )) continue;
            snprintf( result->last, sizeof(result->last), "%.20s", entry->d_name );
            result->files++;
            if (!glaiel_settings_folder( path, result )) result->failed++;
        }
        closedir( listing );
    }
    if (result->files) return;
    glaiel_steam_id( game, game_dir, result->last, sizeof(result->last) );
    result->files++;
    if ((size_t)snprintf( path, sizeof(path), "%s/%s", root, result->last ) >= sizeof(path) ||
        !glaiel_make_dirs( path ) || !glaiel_settings_folder( path, result ))
        result->failed++;
}

#endif
