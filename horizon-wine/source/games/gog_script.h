#ifndef AUTORUN_GOG_SCRIPT_H
#define AUTORUN_GOG_SCRIPT_H

/* A game from GOG has goggame-<id>.script in the root of its folder when it
 * needs more than its files: after copying them, GOG's installer or Galaxy
 * runs it, and its setRegistry steps write the registry values the game
 * reads, {app} standing for the game's folder. A folder copied to the card
 * never ran it. These helpers read such a script, a JSON object with
 * "productId" and "actions", each action { "name", "languages",
 * "osBitness", "install": { "action", "arguments" } }, and turn a
 * setRegistry step into a key or a value; runtime_gog_registry (runtime.c)
 * writes the ones the registry lacks. Carafe's decision 0056 does the same
 * on the PC (app/crates/carafe-core/src/install_script.rs); the JSON reader
 * here takes only what those steps need and skips the rest. */

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* GOG's scripts take a few kilobytes. */
#define GOG_SCRIPT_MAX_BYTES (1u << 20)
#define GOG_SCRIPT_MAX_FILES 8
#define GOG_SCRIPT_NAME      96
#define GOG_JSON_DEPTH       32

enum { GOG_FIELD_ABSENT, GOG_FIELD_TEXT, GOG_FIELD_BAD };

/* One action of the script, as read. */
struct gog_step
{
    char name[64];          /* the action's name, for the log */
    char action[32];        /* install.action: setRegistry, savePath, Execute... */
    char languages[96];     /* its languages, with commas, when it names any */
    char bitness[32];       /* its osBitness, likewise */
    int has_languages, has_bitness;
    int root_state, subkey_state, value_name_state, value_data_state, value_type_state;
    char root[64], subkey[512], value_name[256], value_data[1024], value_type[32];
};

enum
{
    GOG_STEP_OTHER,  /* not a setRegistry step */
    GOG_STEP_SKIP,   /* a setRegistry step that is not written, and why */
    GOG_STEP_KEY,    /* a key alone */
    GOG_STEP_VALUE,  /* a value in its key */
};

#define GOG_REG_SZ        1
#define GOG_REG_EXPAND_SZ 2
#define GOG_REG_DWORD     4
#define GOG_REG_QWORD     11

/* What a setRegistry step writes. */
struct gog_entry
{
    char path[640];   /* \Registry\Machine\... or \Registry\User\<sid>\... */
    char shown[640];  /* HKLM\..., as the log names it */
    char name[256];   /* the value's name; empty for the default value */
    int has_name;
    uint32_t type;
    char text[1280];  /* a string's data, UTF-8 */
    uint64_t number;  /* a number's */
};

#define GOG_USER_KEY "\\Registry\\User\\S-1-5-21-0-0-0-1000"

/* goggame-<something>.script, in any case. */
static inline int gog_script_file_name( const char *name )
{
    size_t len = strlen( name );

    return len > 8 + 7 && !strncasecmp( name, "goggame-", 8 ) && !strcasecmp( name + len - 7, ".script" );
}

/* The install scripts in a folder, by name; their number. */
static inline int gog_script_find( const char *dir, char names[][GOG_SCRIPT_NAME], int max )
{
    struct dirent *entry;
    DIR *d;
    int count = 0, i, j;

    if (!(d = opendir( dir ))) return 0;
    while ((entry = readdir( d )) && count < max)
    {
        if (!gog_script_file_name( entry->d_name ) || strlen( entry->d_name ) >= GOG_SCRIPT_NAME) continue;
        memcpy( names[count++], entry->d_name, strlen( entry->d_name ) + 1 );
    }
    closedir( d );
    for (i = 1; i < count; i++)
        for (j = i; j > 0 && strcasecmp( names[j - 1], names[j] ) > 0; j--)
        {
            char swap[GOG_SCRIPT_NAME];

            memcpy( swap, names[j], sizeof(swap) );
            memcpy( names[j], names[j - 1], sizeof(swap) );
            memcpy( names[j - 1], swap, sizeof(swap) );
        }
    return count;
}

struct gog_json
{
    const char *p, *end;
    int depth;
};

static inline int gog_json_peek( struct gog_json *j )
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
    return j->p < j->end ? (unsigned char)*j->p : -1;
}

static inline int gog_json_take( struct gog_json *j, int c )
{
    if (gog_json_peek( j ) != c) return 0;
    j->p++;
    return 1;
}

static inline int gog_json_hex4( struct gog_json *j, unsigned int *out )
{
    int i;

    *out = 0;
    if (j->end - j->p < 4) return 0;
    for (i = 0; i < 4; i++)
    {
        char c = *j->p++;

        *out <<= 4;
        if (c >= '0' && c <= '9') *out |= c - '0';
        else if (c >= 'a' && c <= 'f') *out |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') *out |= c - 'A' + 10;
        else return 0;
    }
    return 1;
}

/* A string, at its opening quote, into out as UTF-8 (out may be NULL to
 * skip it): 1 read, -1 read but too long for out (out is then empty),
 * 0 not JSON. */
static inline int gog_json_string( struct gog_json *j, char *out, size_t size )
{
    size_t n = 0;
    int fits = 1;

    if (!gog_json_take( j, '"' )) return 0;
    for (;;)
    {
        unsigned char bytes[4];
        unsigned int c, low;
        size_t count = 1, i;

        if (j->p >= j->end) return 0;
        c = (unsigned char)*j->p++;
        if (c == '"') break;
        if (c < 0x20) return 0;
        bytes[0] = c;
        if (c == '\\')
        {
            if (j->p >= j->end) return 0;
            switch (*j->p++)
            {
            case '"': bytes[0] = '"'; break;
            case '\\': bytes[0] = '\\'; break;
            case '/': bytes[0] = '/'; break;
            case 'b': bytes[0] = '\b'; break;
            case 'f': bytes[0] = '\f'; break;
            case 'n': bytes[0] = '\n'; break;
            case 'r': bytes[0] = '\r'; break;
            case 't': bytes[0] = '\t'; break;
            case 'u':
                if (!gog_json_hex4( j, &c )) return 0;
                if (c >= 0xd800 && c < 0xdc00)
                {
                    if (j->end - j->p < 2 || j->p[0] != '\\' || j->p[1] != 'u') return 0;
                    j->p += 2;
                    if (!gog_json_hex4( j, &low ) || low < 0xdc00 || low >= 0xe000) return 0;
                    c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
                }
                else if (c >= 0xdc00 && c < 0xe000) return 0;
                if (!c) fits = 0;  /* a NUL would cut the text short */
                if (c < 0x80) bytes[0] = c;
                else if (c < 0x800)
                {
                    bytes[0] = 0xc0 | (c >> 6);
                    bytes[1] = 0x80 | (c & 0x3f);
                    count = 2;
                }
                else if (c < 0x10000)
                {
                    bytes[0] = 0xe0 | (c >> 12);
                    bytes[1] = 0x80 | ((c >> 6) & 0x3f);
                    bytes[2] = 0x80 | (c & 0x3f);
                    count = 3;
                }
                else
                {
                    bytes[0] = 0xf0 | (c >> 18);
                    bytes[1] = 0x80 | ((c >> 12) & 0x3f);
                    bytes[2] = 0x80 | ((c >> 6) & 0x3f);
                    bytes[3] = 0x80 | (c & 0x3f);
                    count = 4;
                }
                break;
            default:
                return 0;
            }
        }
        if (!out) continue;
        for (i = 0; i < count; i++)
        {
            if (n + 1 < size) out[n++] = bytes[i];
            else fits = 0;
        }
    }
    if (out && size) out[fits ? n : 0] = 0;
    return fits ? 1 : -1;
}

/* A number, its text as written into out: 1 read, -1 too long, 0 not JSON. */
static inline int gog_json_number( struct gog_json *j, char *out, size_t size )
{
    const char *start = j->p;
    size_t len;

    if (j->p < j->end && *j->p == '-') j->p++;
    if (j->p >= j->end || *j->p < '0' || *j->p > '9') return 0;
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9') j->p++;
    if (j->p < j->end && *j->p == '.')
    {
        j->p++;
        if (j->p >= j->end || *j->p < '0' || *j->p > '9') return 0;
        while (j->p < j->end && *j->p >= '0' && *j->p <= '9') j->p++;
    }
    if (j->p < j->end && (*j->p == 'e' || *j->p == 'E'))
    {
        j->p++;
        if (j->p < j->end && (*j->p == '+' || *j->p == '-')) j->p++;
        if (j->p >= j->end || *j->p < '0' || *j->p > '9') return 0;
        while (j->p < j->end && *j->p >= '0' && *j->p <= '9') j->p++;
    }
    len = j->p - start;
    if (!out) return 1;
    if (len >= size)
    {
        if (size) out[0] = 0;
        return -1;
    }
    memcpy( out, start, len );
    out[len] = 0;
    return 1;
}

static inline int gog_json_word( struct gog_json *j, const char *word )
{
    size_t len = strlen( word );

    if ((size_t)(j->end - j->p) < len || memcmp( j->p, word, len )) return 0;
    j->p += len;
    return 1;
}

static inline int gog_json_skip( struct gog_json *j );

/* The next key of an object and the colon after it: 1 read (key empty when
 * too long), 0 the object ended, -1 not JSON. */
static inline int gog_json_key( struct gog_json *j, int *first, char *key, size_t size )
{
    if (gog_json_take( j, '}' )) return 0;
    if (!*first && !gog_json_take( j, ',' )) return -1;
    *first = 0;
    if (gog_json_peek( j ) != '"' || !gog_json_string( j, key, size )) return -1;
    return gog_json_take( j, ':' ) ? 1 : -1;
}

/* Whether another item of an array follows: 1 yes, 0 the array ended, -1 not JSON. */
static inline int gog_json_item( struct gog_json *j, int *first )
{
    if (gog_json_take( j, ']' )) return 0;
    if (!*first && !gog_json_take( j, ',' )) return -1;
    *first = 0;
    return gog_json_peek( j ) < 0 ? -1 : 1;
}

/* Any value, read past: 1, or 0 when it is not JSON. */
static inline int gog_json_skip( struct gog_json *j )
{
    int c = gog_json_peek( j ), first = 1, more;

    if (c == '"') return gog_json_string( j, NULL, 0 ) != 0;
    if (c == '-' || (c >= '0' && c <= '9')) return gog_json_number( j, NULL, 0 ) != 0;
    if (c == 't') return gog_json_word( j, "true" );
    if (c == 'f') return gog_json_word( j, "false" );
    if (c == 'n') return gog_json_word( j, "null" );
    if (c != '{' && c != '[') return 0;
    if (++j->depth > GOG_JSON_DEPTH) return 0;
    j->p++;
    if (c == '{')
    {
        while ((more = gog_json_key( j, &first, NULL, 0 )) > 0) if (!gog_json_skip( j )) return 0;
    }
    else
    {
        while ((more = gog_json_item( j, &first )) > 0) if (!gog_json_skip( j )) return 0;
    }
    j->depth--;
    return !more;
}

/* A string or a number as text into out: GOG_FIELD_TEXT, GOG_FIELD_BAD for
 * anything else or text too long (read past either way), -1 not JSON. */
static inline int gog_json_text( struct gog_json *j, char *out, size_t size )
{
    int c = gog_json_peek( j ), ret;

    if (c == '"') ret = gog_json_string( j, out, size );
    else if (c == '-' || (c >= '0' && c <= '9')) ret = gog_json_number( j, out, size );
    else
    {
        if (size) out[0] = 0;
        return gog_json_skip( j ) ? GOG_FIELD_BAD : -1;
    }
    return ret > 0 ? GOG_FIELD_TEXT : ret < 0 ? GOG_FIELD_BAD : -1;
}

/* An array of strings or numbers joined with commas (languages, osBitness):
 * 1, or 0 when it is not JSON. Anything else in it is left out. */
static inline int gog_json_list( struct gog_json *j, char *out, size_t size )
{
    char item[32];
    size_t at = 0;
    int first = 1, more;

    out[0] = 0;
    if (gog_json_peek( j ) != '[') return gog_json_skip( j );
    if (++j->depth > GOG_JSON_DEPTH) return 0;
    j->p++;
    while ((more = gog_json_item( j, &first )) > 0)
    {
        int got = gog_json_text( j, item, sizeof(item) );

        if (got < 0) return 0;
        if (got != GOG_FIELD_TEXT) continue;
        at += snprintf( out + at, at < size ? size - at : 0, "%s%s", at ? "," : "", item );
        if (at >= size) at = size - 1;
    }
    j->depth--;
    return !more;
}

static inline int gog_json_arguments( struct gog_json *j, struct gog_step *step )
{
    char key[32];
    int first = 1, more;

    if (gog_json_peek( j ) != '{') return gog_json_skip( j );
    if (++j->depth > GOG_JSON_DEPTH) return 0;
    j->p++;
    while ((more = gog_json_key( j, &first, key, sizeof(key) )) > 0)
    {
        int *state = NULL;
        char *out = NULL;
        size_t size = 0;

#define GOG_ARGUMENT(field, json) \
        if (!strcmp( key, json )) { state = &step->field##_state; out = step->field; size = sizeof(step->field); }
        GOG_ARGUMENT(root, "root")
        GOG_ARGUMENT(subkey, "subkey")
        GOG_ARGUMENT(value_name, "valueName")
        GOG_ARGUMENT(value_data, "valueData")
        GOG_ARGUMENT(value_type, "valueType")
#undef GOG_ARGUMENT
        if (!state)
        {
            if (!gog_json_skip( j )) return 0;
            continue;
        }
        if ((*state = gog_json_text( j, out, size )) < 0) return 0;
    }
    j->depth--;
    return !more;
}

static inline int gog_json_install( struct gog_json *j, struct gog_step *step )
{
    char key[32];
    int first = 1, more;

    if (gog_json_peek( j ) != '{') return gog_json_skip( j );
    if (++j->depth > GOG_JSON_DEPTH) return 0;
    j->p++;
    while ((more = gog_json_key( j, &first, key, sizeof(key) )) > 0)
    {
        if (!strcmp( key, "action" ))
        {
            if (gog_json_text( j, step->action, sizeof(step->action) ) < 0) return 0;
        }
        else if (!strcmp( key, "arguments" ))
        {
            if (!gog_json_arguments( j, step )) return 0;
        }
        else if (!gog_json_skip( j )) return 0;
    }
    j->depth--;
    return !more;
}

static inline int gog_json_action( struct gog_json *j, struct gog_step *step )
{
    char key[32];
    int first = 1, more;

    if (++j->depth > GOG_JSON_DEPTH) return 0;
    j->p++;
    while ((more = gog_json_key( j, &first, key, sizeof(key) )) > 0)
    {
        if (!strcmp( key, "name" ))
        {
            if (gog_json_text( j, step->name, sizeof(step->name) ) < 0) return 0;
        }
        else if (!strcmp( key, "languages" ))
        {
            step->has_languages = 1;
            if (!gog_json_list( j, step->languages, sizeof(step->languages) )) return 0;
        }
        else if (!strcmp( key, "osBitness" ))
        {
            step->has_bitness = 1;
            if (!gog_json_list( j, step->bitness, sizeof(step->bitness) )) return 0;
        }
        else if (!strcmp( key, "install" ))
        {
            if (!gog_json_install( j, step )) return 0;
        }
        else if (!gog_json_skip( j )) return 0;
    }
    j->depth--;
    return !more;
}

typedef void (*gog_step_callback)( const struct gog_step *step, void *context );

/* Reads a script: its product id into product, and each of its actions, in
 * order, given to callback (which may be NULL). The number of actions, or
 * -1 when it is not JSON or has no array of actions. */
static inline int gog_script_parse( const char *text, size_t len, char *product, size_t product_size,
                                    gog_step_callback callback, void *context )
{
    struct gog_json j = { text, text + len, 0 };
    char key[32];
    int first = 1, more, actions = -1;

    if (product_size) product[0] = 0;
    if (len >= 3 && !memcmp( text, "\xef\xbb\xbf", 3 )) j.p += 3;
    if (!gog_json_take( &j, '{' )) return -1;
    j.depth = 1;
    while ((more = gog_json_key( &j, &first, key, sizeof(key) )) > 0)
    {
        if (!strcmp( key, "productId" ))
        {
            if (gog_json_text( &j, product, product_size ) < 0) return -1;
        }
        else if (!strcmp( key, "actions" ) && gog_json_peek( &j ) == '[')
        {
            int item_first = 1, item;

            j.p++;
            j.depth++;
            actions = 0;
            while ((item = gog_json_item( &j, &item_first )) > 0)
            {
                struct gog_step step;

                if (gog_json_peek( &j ) != '{')
                {
                    if (!gog_json_skip( &j )) return -1;
                    continue;
                }
                memset( &step, 0, sizeof(step) );
                if (!gog_json_action( &j, &step )) return -1;
                actions++;
                if (callback) callback( &step, context );
            }
            if (item < 0) return -1;
            j.depth--;
        }
        else if (!gog_json_skip( &j )) return -1;
    }
    if (more < 0 || gog_json_peek( &j ) >= 0) return -1;
    return actions;
}

/* Whether an action is for the console: no languages, or "*" or the
 * console's language among them (en-US and en_US match en), and no
 * osBitness, or 64 among them. */
static inline int gog_step_wanted( const struct gog_step *step, const char *locale )
{
    const char *p;
    int wanted = !step->has_languages;

    if (!locale || strlen( locale ) < 2) locale = "en";
    for (p = step->languages; *p && !wanted; p = strchr( p, ',' ) ? strchr( p, ',' ) + 1 : p + strlen( p ))
    {
        size_t len = strchr( p, ',' ) ? (size_t)(strchr( p, ',' ) - p) : strlen( p );

        if (len == 1 && *p == '*') wanted = 1;
        else if (len >= 2 && !strncasecmp( p, locale, 2 ) && (len == 2 || p[2] == '-' || p[2] == '_')) wanted = 1;
    }
    if (!wanted || !step->has_bitness) return wanted;
    for (p = step->bitness; *p; p = strchr( p, ',' ) ? strchr( p, ',' ) + 1 : p + strlen( p ))
        if (!strncmp( p, "64", 2 ) && (!p[2] || p[2] == ',')) return 1;
    return 0;
}

/* Text with GOG's placeholders put in: {app}, {productId}, {userDocs},
 * {userAppData}, {localAppData}, in any case. Braces around anything but
 * letters, a class id's, are the text's own. With slashes, a path's, as
 * backslashes when slashes is set or a placeholder was put in. 1, 0 for an
 * unknown placeholder (named in why), -1 too long. */
static inline int gog_expand( const char *in, char *out, size_t size, const char *app, const char *product,
                              const char *user, int slashes, char *why, size_t why_size )
{
    static const struct { const char *name, *below; } users[] =
    {
        { "userdocs", "Documents" }, { "userappdata", "AppData\\Roaming" }, { "localappdata", "AppData\\Local" },
    };
    size_t n = 0, i;
    int put = 0;

    while (*in)
    {
        const char *close = NULL, *value = NULL, *below = NULL;
        char name[32];
        size_t len = 0;

        if (*in == '{')
        {
            for (close = in + 1; (*close >= 'a' && *close <= 'z') || (*close >= 'A' && *close <= 'Z'); close++) {}
            if (*close != '}' || close == in + 1) close = NULL;
        }
        if (!close)
        {
            if (n + 1 >= size) return -1;
            out[n++] = *in++;
            continue;
        }
        len = close - in - 1;
        snprintf( name, sizeof(name), "%.*s", (int)(len < sizeof(name) ? len : sizeof(name) - 1), in + 1 );
        if (!strcasecmp( name, "app" )) value = app;
        else if (!strcasecmp( name, "productid" )) value = product;
        for (i = 0; i < sizeof(users) / sizeof(users[0]) && !value; i++)
            if (!strcasecmp( name, users[i].name )) { value = user; below = users[i].below; }
        if (!value || (!*value && !below))
        {
            snprintf( why, why_size, "{%s}%s", name, value ? " is not known for this script" : " is not known" );
            return 0;
        }
        len = strlen( value ) + (below ? 1 + strlen( below ) : 0);
        if (n + len >= size) return -1;
        n += snprintf( out + n, size - n, "%s%s%s", value, below ? "\\" : "", below ? below : "" );
        put = 1;
        in = close + 1;
    }
    out[n] = 0;
    if (slashes || put) for (i = 0; i < n; i++) if (out[i] == '/') out[i] = '\\';
    return 1;
}

/* A number of a dword or a qword: decimal or 0x hex, empty as 0. */
static inline int gog_number( const char *text, uint64_t max, uint64_t *out )
{
    int hex = 0, digits = 0;

    while (*text == ' ' || *text == '\t') text++;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    {
        hex = 1;
        text += 2;
    }
    *out = 0;
    for (; *text && *text != ' ' && *text != '\t'; text++, digits++)
    {
        unsigned int digit;

        if (*text >= '0' && *text <= '9') digit = *text - '0';
        else if (hex && *text >= 'a' && *text <= 'f') digit = *text - 'a' + 10;
        else if (hex && *text >= 'A' && *text <= 'F') digit = *text - 'A' + 10;
        else return 0;
        if (*out > (max - digit) / (hex ? 16 : 10)) return 0;
        *out = *out * (hex ? 16 : 10) + digit;
    }
    while (*text == ' ' || *text == '\t') text++;
    return !*text && (digits || !hex);
}

/* A part of a key after those in out, without backslashes at its ends:
 * where out ends now, or size when it is too long. */
static inline size_t gog_key_append( char *out, size_t at, size_t size, const char *part )
{
    size_t len;
    int n;

    if (at >= size) return size;
    out[at] = 0;
    while (*part == '\\') part++;
    len = strlen( part );
    while (len && part[len - 1] == '\\') len--;
    if (!len) return at;
    n = snprintf( out + at, size - at, "%s%.*s", at ? "\\" : "", (int)len, part );
    return n < 0 || (size_t)n >= size - at ? size : at + n;
}

/* What a setRegistry step writes: app is the game's folder as the game sees
 * it, without a trailing backslash, user the Wine user's profile, product
 * the script's product id. Roots as in a .reg file: HKLM, HKCU and HKCR
 * (HKLM\Software\Classes); Software\Wow6432Node under HKLM is Software, as
 * the registry server has a single view (horizon_registry.h). */
static inline int gog_step_entry( const struct gog_step *step, const char *locale, const char *app,
                                  const char *product, const char *user, struct gog_entry *entry,
                                  char *why, size_t why_size )
{
    static const struct { const char *name, *path, *shown, *below; int wow64; } roots[] =
    {
        { "HKEY_LOCAL_MACHINE", "\\Registry\\Machine", "HKLM", "", 1 },
        { "HKLM", "\\Registry\\Machine", "HKLM", "", 1 },
        { "HKEY_CURRENT_USER", GOG_USER_KEY, "HKCU", "", 0 },
        { "HKCU", GOG_USER_KEY, "HKCU", "", 0 },
        { "HKEY_CLASSES_ROOT", "\\Registry\\Machine", "HKCR", "Software\\Classes", 0 },
        { "HKCR", "\\Registry\\Machine", "HKCR", "Software\\Classes", 0 },
    };
    char root[64], subkey[600], data[sizeof(entry->text)];
    const char *rest, *type;
    size_t i, len;
    int ret;

    memset( entry, 0, sizeof(*entry) );
    if (why_size) why[0] = 0;
    if (strcasecmp( step->action, "setRegistry" )) return GOG_STEP_OTHER;
    if (!gog_step_wanted( step, locale ))
    {
        snprintf( why, why_size, "for %s%s%s%s", step->has_languages ? "languages " : "",
                  step->has_languages ? step->languages : "", step->has_bitness ? " osBitness " : "",
                  step->has_bitness ? step->bitness : "" );
        return GOG_STEP_SKIP;
    }
    if (step->root_state != GOG_FIELD_TEXT || step->subkey_state != GOG_FIELD_TEXT)
    {
        snprintf( why, why_size, "no %s", step->root_state != GOG_FIELD_TEXT ? "root" : "subkey" );
        return GOG_STEP_SKIP;
    }
    if ((ret = gog_expand( step->root, root, sizeof(root), app, product, user, 1, why, why_size )) <= 0 ||
        (ret = gog_expand( step->subkey, subkey, sizeof(subkey), app, product, user, 1, why, why_size )) <= 0)
    {
        if (ret < 0) snprintf( why, why_size, "a key too long" );
        return GOG_STEP_SKIP;
    }
    /* A root may carry the start of the key, as in HKEY_LOCAL_MACHINE\SOFTWARE. */
    len = strlen( root );
    rest = memchr( root, '\\', len );
    if (rest)
    {
        len = rest - root;
        rest++;
    }
    else rest = "";
    for (i = 0; i < sizeof(roots) / sizeof(roots[0]); i++)
        if (strlen( roots[i].name ) == len && !strncasecmp( root, roots[i].name, len )) break;
    if (i == sizeof(roots) / sizeof(roots[0]))
    {
        snprintf( why, why_size, "root %s is not known", root );
        return GOG_STEP_SKIP;
    }
    {
        char joined[sizeof(subkey) + sizeof(root) + 32];
        const char *key;
        size_t at = 0, below = strlen( roots[i].below );

        /* The parts, each without backslashes at its ends, one between them. */
        at = gog_key_append( joined, 0, sizeof(joined), roots[i].below );
        at = gog_key_append( joined, at, sizeof(joined), rest );
        at = gog_key_append( joined, at, sizeof(joined), subkey );
        key = joined;
        len = at;
        if (len >= sizeof(joined))
        {
            snprintf( why, why_size, "a key too long" );
            return GOG_STEP_SKIP;
        }
        if (len <= below || strstr( key, "\\\\" ))
        {
            snprintf( why, why_size, len <= below ? "no key below the root" : "an empty name in the key" );
            return GOG_STEP_SKIP;
        }
        if (roots[i].wow64 && len > 21 && !strncasecmp( key, "Software\\Wow6432Node\\", 21 ))
        {
            at = snprintf( entry->path, sizeof(entry->path), "%s\\Software\\%.*s", roots[i].path,
                           (int)(len - 21), key + 21 );
            snprintf( entry->shown, sizeof(entry->shown), "%s\\Software\\%.*s", roots[i].shown, (int)(len - 21),
                      key + 21 );
        }
        else
        {
            at = snprintf( entry->path, sizeof(entry->path), "%s\\%.*s", roots[i].path, (int)len, key );
            snprintf( entry->shown, sizeof(entry->shown), "%s\\%s", roots[i].shown, key + (below ? below + 1 : 0) );
        }
        if (at >= sizeof(entry->path))
        {
            snprintf( why, why_size, "a key too long" );
            return GOG_STEP_SKIP;
        }
    }
    if (step->value_name_state == GOG_FIELD_ABSENT) return GOG_STEP_KEY;
    if (step->value_name_state != GOG_FIELD_TEXT || step->value_data_state == GOG_FIELD_BAD ||
        step->value_type_state == GOG_FIELD_BAD)
    {
        snprintf( why, why_size, "a value's %s that is not text",
                  step->value_name_state != GOG_FIELD_TEXT ? "name" :
                  step->value_data_state == GOG_FIELD_BAD ? "data" : "type" );
        return GOG_STEP_SKIP;
    }
    if ((ret = gog_expand( step->value_name, entry->name, sizeof(entry->name), app, product, user, 0, why,
                           why_size )) <= 0 ||
        (ret = gog_expand( step->value_data_state ? step->value_data : "", data, sizeof(data), app, product,
                           user, 0, why, why_size )) <= 0)
    {
        if (ret < 0) snprintf( why, why_size, "a value too long" );
        return GOG_STEP_SKIP;
    }
    entry->has_name = 1;
    type = step->value_type_state == GOG_FIELD_TEXT ? step->value_type : "string";
    if (!strcasecmp( type, "string" ) || !strcasecmp( type, "sz" ) || !strcasecmp( type, "reg_sz" ))
        entry->type = GOG_REG_SZ;
    else if (!strcasecmp( type, "expandString" ) || !strcasecmp( type, "expand_sz" ) ||
             !strcasecmp( type, "reg_expand_sz" ))
        entry->type = GOG_REG_EXPAND_SZ;
    else if (!strcasecmp( type, "dword" ) || !strcasecmp( type, "reg_dword" )) entry->type = GOG_REG_DWORD;
    else if (!strcasecmp( type, "qword" ) || !strcasecmp( type, "reg_qword" )) entry->type = GOG_REG_QWORD;
    else
    {
        /* binary among them: how GOG writes its bytes (hex or base64) is not known. */
        snprintf( why, why_size, "type %s is not known", type );
        return GOG_STEP_SKIP;
    }
    if (entry->type == GOG_REG_DWORD || entry->type == GOG_REG_QWORD)
    {
        if (!gog_number( data, entry->type == GOG_REG_DWORD ? 0xffffffffu : UINT64_MAX, &entry->number ))
        {
            snprintf( why, why_size, "%s is not a %s", data, type );
            return GOG_STEP_SKIP;
        }
    }
    else snprintf( entry->text, sizeof(entry->text), "%s", data );
    return GOG_STEP_VALUE;
}

#endif
