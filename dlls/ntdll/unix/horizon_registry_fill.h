#ifndef HORIZON_REGISTRY_FILL_H
#define HORIZON_REGISTRY_FILL_H

/* A game copied to the card never ran its installer, and the keys that wrote
 * are not in the registry: The Witcher, Generals and Mafia quit at once over
 * one. What a copied game asks for and lacks under Software is filled in by
 * the registry server (horizon_registry_server.h) the moment it asks, before
 * it is answered, so it starts the first time; a run that only noted the
 * misses could not learn the values' names, since a game that is refused its
 * key quits before it asks for any.
 *
 * Only the game's own keys are filled: a key is the game's when one of its
 * names (below) names it, the folder its installer would have made under the
 * company's. The runtime gives those names before the game starts
 * (runtime_registry_fill_prepare, runtime.c): the product's, from the version
 * resource of its program, the program's and its folder's; and the company's,
 * which names only its own root key, as a company has other games. A key so
 * named is made as an installer makes it, persistent. In it, a value the game
 * asks for and does not have is written when its name says what it is: the
 * game's folder for an install path, its program for one of an executable,
 * the version of its resource, the console's language; a few values whose
 * data no name tells are known for their key (horizon_fill_known). Serials,
 * CD keys and the like are not guessed, only named in the log. Nothing there
 * already is changed, nor anything outside the game's keys. A Unity player's
 * key, which its app.info names, is the game's too, and the quality level it
 * asks for there and has not saved is the first ([UNITY] lines). */

#include <stdio.h>
#include <string.h>
#include <strings.h>

#define HORIZON_FILL_MAX_NAMES 12
#define HORIZON_FILL_NAME      64

enum
{
    HORIZON_FILL_NONE,
    HORIZON_FILL_FOLDER,    /* the game's folder, ending in a backslash */
    HORIZON_FILL_EXE,       /* the game's program */
    HORIZON_FILL_VERSION,   /* ProductVersion or FileVersion of its resource */
    HORIZON_FILL_LANGUAGE,  /* the console's language, as a Steam game names it */
    HORIZON_FILL_SECRET,    /* a serial or key: not guessed, only logged */
};

struct horizon_fill_name
{
    char name[HORIZON_FILL_NAME];  /* as horizon_fill_normalize gives it */
    char why[96];                  /* where it came from, for the log */
    int product;                   /* 0: the company's, which names only its own root key */
};

struct horizon_registry_fill
{
    int enabled;
    unsigned int count;
    struct horizon_fill_name names[HORIZON_FILL_MAX_NAMES];
    char folder[520];    /* Windows form, ending in a backslash */
    char exe[520];       /* Windows form */
    char version[64];    /* empty: the resource has none */
    char language[32];   /* empty: unknown */
    /* A Unity player's key, HKCU\Software\<company>\<product> from its
     * app.info (horizon_fill_unity): normalized as horizon_fill_owner gives
     * it, and as written there for the log. Empty: no Unity player. */
    char unity[2 * HORIZON_FILL_NAME + 2];
    char unity_shown[2 * HORIZON_FILL_NAME + 2];
    /* The game's first run on the Switch (horizon-wine/source/first_run.h):
     * the Unity player's screen size and mode it asks for and has not saved
     * are the screen's, 1280x720 in a full-screen window ([FIRSTRUN] lines).
     * Set by the runtime only on that run; later runs find what this or the
     * player saved. */
    int unity_screen;
};

/* The value a Unity player keeps its quality level in, the index of one of
 * the levels in its Quality settings: PlayerPrefs' "UnityGraphicsQuality"
 * with the suffix "_h" and the djb2 hash of the name, h = h * 33 ^ c from
 * 5381 (horizon_fill_unity_hash). The first level, 0, is as a rule the
 * lowest; Unity's own templates start at "Very Low" or "Fastest", with
 * textures at half size. */
#define HORIZON_FILL_UNITY_QUALITY "UnityGraphicsQuality"

static inline unsigned int horizon_fill_unity_hash( const char *name )
{
    unsigned int hash = 5381;

    while (*name) hash = hash * 33 ^ (unsigned char)*name++;
    return hash;
}

/* A name as it is compared: letters and digits only, lower case, a leading
 * "The " left out ("The Witcher" is the key of witcher.exe); other bytes of
 * UTF-8 are kept, so a name in another script still matches itself. */
static inline size_t horizon_fill_normalize( const char *text, size_t len, char *out, size_t size )
{
    size_t i = 0, n = 0;

    if (!size) return 0;
    if (len > 4 && !strncasecmp( text, "the", 3 ) && (text[3] == ' ' || text[3] == '_' || text[3] == '-')) i = 4;
    for (; i < len && text[i]; i++)
    {
        unsigned char c = text[i];

        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80) && n + 1 < size) out[n++] = c;
    }
    out[n] = 0;
    return n;
}

/* Names that are no game's: a program or folder called so says nothing of
 * whose a key is. */
static inline int horizon_fill_generic( const char *name )
{
    static const char *const generic[] =
    {
        "game", "games", "pcgames", "launcher", "launch", "setup", "install", "installer", "system", "system32",
        "bin", "bin32", "bin64", "binaries", "binary", "win32", "win64", "x86", "x64", "amd64", "pc", "exe",
        "release", "retail", "client", "app", "application", "program", "programs", "programfiles", "main",
        "start", "run", "play", "data", "default", "steam", "steamapps", "common", "gog", "gogcom", "software",
        "sdmc", "switch", "windows", "microsoft", "microsoftcorporation", "wine", "unity", "unitytechnologies",
        "epicgames", "unrealengine", "ue4game", "shipping", "unknown", "company", "defaultcompany",
    };
    size_t i;

    for (i = 0; i < sizeof(generic) / sizeof(generic[0]); i++) if (!strcmp( name, generic[i] )) return 1;
    return 0;
}

/* One of the game's names; product 0 for the company's. Returns whether it
 * was taken: a short, generic or repeated name is not. */
static inline int horizon_fill_add( struct horizon_registry_fill *fill, const char *text, size_t len,
                                    const char *source, int product )
{
    char name[HORIZON_FILL_NAME];
    unsigned int i;

    if (!text || horizon_fill_normalize( text, len, name, sizeof(name) ) < 3 || horizon_fill_generic( name ))
        return 0;
    for (i = 0; i < fill->count; i++)
    {
        if (strcmp( fill->names[i].name, name )) continue;
        if (product && !fill->names[i].product)
        {
            fill->names[i].product = 1;
            snprintf( fill->names[i].why, sizeof(fill->names[i].why), "%s \"%.*s\"", source, (int)len, text );
        }
        return 0;
    }
    if (fill->count >= HORIZON_FILL_MAX_NAMES) return 0;
    snprintf( fill->names[fill->count].name, sizeof(fill->names[0].name), "%s", name );
    snprintf( fill->names[fill->count].why, sizeof(fill->names[0].why), "%s \"%.*s\"", source, (int)len, text );
    fill->names[fill->count].product = product;
    fill->count++;
    return 1;
}

/* A Unity player's app.info, text of two lines, its company's name and its
 * product's as in its Player settings: the key its PlayerPrefs, quality level
 * among them, live in. Returns whether it named one. */
static inline int horizon_fill_unity( struct horizon_registry_fill *fill, const char *text, size_t len )
{
    char company[HORIZON_FILL_NAME], product[HORIZON_FILL_NAME];
    const char *end = memchr( text, '\n', len ), *second;
    size_t first, rest;

    fill->unity[0] = fill->unity_shown[0] = 0;
    if (!end) return 0;
    first = end - text;
    second = end + 1;
    rest = len - first - 1;
    if (first && text[first - 1] == '\r') first--;
    if ((end = memchr( second, '\n', rest ))) rest = end - second;
    if (rest && second[rest - 1] == '\r') rest--;
    if (memchr( text, '\\', first ) || memchr( second, '\\', rest ) ||
        !horizon_fill_normalize( text, first, company, sizeof(company) ) ||
        !horizon_fill_normalize( second, rest, product, sizeof(product) )) return 0;
    snprintf( fill->unity, sizeof(fill->unity), "%s\\%s", company, product );
    snprintf( fill->unity_shown, sizeof(fill->unity_shown), "%.*s\\%.*s", (int)(first < 60 ? first : 60), text,
              (int)(rest < 60 ? rest : 60), second );
    return 1;
}

/* A folder the program is in that is not the game's own but one of its
 * engine's: System of The Witcher, pc of Mafia II, Binaries\Win32. */
static inline int horizon_fill_program_folder( const char *name, size_t len )
{
    static const char *const folders[] =
    {
        "system", "bin", "bin32", "bin64", "binaries", "win32", "win64", "x86", "x64", "pc", "exe", "release",
        "retail", "shipping", "game",
    };
    char normal[HORIZON_FILL_NAME];
    size_t i;

    horizon_fill_normalize( name, len, normal, sizeof(normal) );
    for (i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) if (!strcmp( normal, folders[i] )) return 1;
    return 0;
}

/* Under Software: Windows' and Wine's own branches, which no game owns. */
static inline int horizon_fill_noise( const char *branch )
{
    static const char *const noise[] =
    {
        "Microsoft", "Wine", "Classes", "Policies", "Clients", "RegisteredApplications", "ODBC", "Khronos",
        "Valve", "NVIDIA Corporation", "AGEIA Technologies", "Intel", "ATI", "AMD", "Realtek",
    };
    size_t i, len;

    for (i = 0; i < sizeof(noise) / sizeof(noise[0]); i++)
    {
        len = strlen( noise[i] );
        if (!strncasecmp( branch, noise[i], len ) && (!branch[len] || branch[len] == '\\')) return 1;
    }
    return 0;
}

/* Whether the key at path (from the root, as horizon_registry_trace_path
 * gives it) is the game's. shown gets it as HKLM\SOFTWARE\... or
 * HKCU\Software\..., normal its components below Software normalized and
 * joined by backslashes, why the name that owns it. */
static inline int horizon_fill_owner( const struct horizon_registry_fill *fill, const char *path,
                                      char *shown, size_t shown_size, char *normal, size_t normal_size,
                                      char *why, size_t why_size )
{
    static const struct { const char *prefix, *hive; } hives[] =
    {
        { "Registry\\Machine\\Software\\", "HKLM\\SOFTWARE\\" },
        { "Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\", "HKCU\\Software\\" },
    };
    const char *rest = NULL, *hive = NULL, *p, *end;
    unsigned int i, components = 0, owner = 0;
    size_t len, at = 0;

    if (!fill->enabled || !normal_size) return 0;
    while (*path == '\\') path++;
    for (i = 0; i < sizeof(hives) / sizeof(hives[0]) && !rest; i++)
    {
        len = strlen( hives[i].prefix );
        if (strncasecmp( path, hives[i].prefix, len )) continue;
        rest = path + len;
        hive = hives[i].hive;
    }
    if (!rest || !*rest) return 0;
    snprintf( shown, shown_size, "%s%s", hive, rest );
    if (!strncasecmp( rest, "Wow6432Node\\", 12 )) rest += 12;
    if (horizon_fill_noise( rest )) return 0;
    normal[0] = 0;
    for (p = rest; *p; p = *end ? end + 1 : end)
    {
        char name[HORIZON_FILL_NAME];

        for (end = p; *end && *end != '\\'; end++) {}
        if (end == p) continue;
        horizon_fill_normalize( p, end - p, name, sizeof(name) );
        components++;
        if (at && at + 1 < normal_size) normal[at++] = '\\';
        at += snprintf( normal + at, normal_size > at ? normal_size - at : 0, "%s", name );
        if (at >= normal_size) at = normal_size - 1;
        for (i = 0; i < fill->count && !owner; i++)
        {
            if (strcmp( name, fill->names[i].name )) continue;
            /* The company's name owns its root key only, which an installer
             * makes first; below it, the product's names say which game. */
            if (!fill->names[i].product && (components > 1 || *end)) continue;
            owner = 1;
            snprintf( why, why_size, "%s", fill->names[i].why );
        }
    }
    /* A Unity player's own key, whatever its program is called. */
    if (!owner && fill->unity[0] && !strcmp( hive, "HKCU\\Software\\" ) && !strcmp( normal, fill->unity ))
    {
        owner = 1;
        snprintf( why, why_size, "app.info of its Unity player, \"%s\"", fill->unity_shown );
    }
    return owner;
}

/* What a value's name says it holds. */
static inline int horizon_fill_value_kind( const char *value )
{
    static const char *const folder[] =
    {
        "installpath", "installdir", "installdirectory", "installfolder", "installlocation", "installroot",
        "installationpath", "installationdir", "installationdirectory", "installationfolder", "path", "folder",
        "directory", "dir", "gamedir", "gamepath", "gamefolder", "gamedirectory", "gameroot", "rootdir",
        "rootpath", "rootfolder", "basedir", "basepath", "basefolder", "apppath", "appdir", "programpath",
        "programdir", "programfolder",
    };
    static const char *const exe[] = { "exepath", "exe", "exefile", "executable", "executablepath", "gameexe", "gameexepath" };
    static const char *const version[] = { "version", "ver", "gameversion", "productversion", "fileversion" };
    static const char *const language[] = { "language", "lang", "gamelanguage", "languagename" };
    static const char *const secret[] =
    {
        "serial", "cdkey", "productkey", "regkey", "registrationkey", "registration", "ergc", "password",
        "activation", "licen", "regcode", "unlockcode", "keycode",
    };
    char name[HORIZON_FILL_NAME];
    size_t i, len = strlen( value );

    /* No "The " to leave out here: horizon_fill_normalize leaves out only
     * the word, which no value starts with. */
    horizon_fill_normalize( value, len, name, sizeof(name) );
    if (!name[0]) return HORIZON_FILL_NONE;
    for (i = 0; i < sizeof(secret) / sizeof(secret[0]); i++) if (strstr( name, secret[i] )) return HORIZON_FILL_SECRET;
    if (!strcmp( name, "key" ) || !strcmp( name, "code" )) return HORIZON_FILL_SECRET;
    for (i = 0; i < sizeof(folder) / sizeof(folder[0]); i++) if (!strcmp( name, folder[i] )) return HORIZON_FILL_FOLDER;
    for (i = 0; i < sizeof(exe) / sizeof(exe[0]); i++) if (!strcmp( name, exe[i] )) return HORIZON_FILL_EXE;
    for (i = 0; i < sizeof(version) / sizeof(version[0]); i++) if (!strcmp( name, version[i] )) return HORIZON_FILL_VERSION;
    for (i = 0; i < sizeof(language) / sizeof(language[0]); i++) if (!strcmp( name, language[i] )) return HORIZON_FILL_LANGUAGE;
    /* A string's Hungarian prefix, as the value is written, before a capital:
     * Bethesda's sBasePath (Fallout 3, New Vegas, 4, Oblivion, Skyrim), and
     * szInstallDir and strGamePath of others. Read once more without it; a
     * name that only starts so, as "steamPath" or "Setup", is not. */
    {
        static const char *const hungarian[] = { "str", "sz", "s" };

        for (i = 0; i < sizeof(hungarian) / sizeof(hungarian[0]); i++)
        {
            size_t prefix = strlen( hungarian[i] );

            if (!strncmp( value, hungarian[i], prefix ) && value[prefix] >= 'A' && value[prefix] <= 'Z')
                return horizon_fill_value_kind( value + prefix );
        }
    }
    return HORIZON_FILL_NONE;
}

/* Mafia's (Game.exe, LS3D) settings as its Setup.exe writes them, the block
 * the game reads from LS3D_setup and quits without, starting Setup.exe: 0x3f
 * bytes, 0x14 first. The engine's own defaults (ls3d_setup_set_defaults in
 * st0rm94/mafia-reverse-engineering-export, structs/app_bootstrap.md 5b),
 * full screen as a setup saves it (jenissimo/bottleship,
 * mafia-demo.reg) and 800x600, which the Switch's screen
 * lists. */
static const unsigned char horizon_fill_mafia_setup[0x3f] =
{
    0x14,                    /* the block's version */
    0x00,                    /* the first display adapter */
    0x20, 0x03, 0x00, 0x00,  /* 800 */
    0x58, 0x02, 0x00, 0x00,  /* 600 */
    0x20, 0x00, 0x00, 0x00,  /* 32 bits a pixel */
    0x00, 0x00, 0x00, 0x00,  /* the display's own refresh rate */
    0x00, 0x00, 0x00,        /* no antialiasing, multipass, clip always */
    0x01,                    /* full screen */
    0x01,                    /* hardware transform and lighting */
    0x00, 0x00, 0x00,        /* no vertical sync, low detail textures, triple buffering */
    0x01, 0x01, 0x00,        /* truecolor lightmaps, compressed textures; not truecolor textures */
    0x00, 0x01, 0x01, 0x00,  /* sound on, EAX off, suspend when inactive, mixing in hardware */
    0x01,                    /* speakers */
    0x00, 0x00, 0x00, 0x00,  /* language */
    0x01,                    /* W buffer */
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f,  /* two scales of 1.0 */
    0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,  /* the quality levels */
    0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
};

/* Values no name tells, known for one key: the key's last components
 * normalized, as horizon_fill_owner gives them. */
static const struct horizon_fill_known
{
    const char *key, *value, *what;
    unsigned int type;  /* REG_BINARY 3 */
    const unsigned char *data;
    unsigned int size;
}
horizon_fill_known[] =
{
    { "illusionsoftworks\\mafia", "LS3D_setup", "Mafia's settings as its Setup.exe writes them, 800x600 full screen",
      3, horizon_fill_mafia_setup, sizeof(horizon_fill_mafia_setup) },
};

/* The known value for a key and a value's name, or NULL. */
static inline const struct horizon_fill_known *horizon_fill_find_known( const char *normal, const char *value )
{
    size_t i, len = strlen( normal ), key;

    for (i = 0; i < sizeof(horizon_fill_known) / sizeof(horizon_fill_known[0]); i++)
    {
        key = strlen( horizon_fill_known[i].key );
        if (strcasecmp( value, horizon_fill_known[i].value ) || key > len ||
            strcmp( normal + len - key, horizon_fill_known[i].key ) ||
            (key < len && normal[len - key - 1] != '\\')) continue;
        return &horizon_fill_known[i];
    }
    return NULL;
}

/* UTF-8 to UTF-16 with its terminator, for a REG_SZ: the bytes written, or 0
 * when it does not fit or is no UTF-8. */
static inline unsigned int horizon_fill_wide( const char *text, unsigned short *out, unsigned int max_chars )
{
    const unsigned char *p = (const unsigned char *)text;
    unsigned int n = 0, c, extra;

    while (*p)
    {
        if (*p < 0x80) { c = *p++; extra = 0; }
        else if ((*p & 0xe0) == 0xc0) { c = *p++ & 0x1f; extra = 1; }
        else if ((*p & 0xf0) == 0xe0) { c = *p++ & 0x0f; extra = 2; }
        else if ((*p & 0xf8) == 0xf0) { c = *p++ & 0x07; extra = 3; }
        else return 0;
        while (extra--)
        {
            if ((*p & 0xc0) != 0x80) return 0;
            c = (c << 6) | (*p++ & 0x3f);
        }
        if (c >= 0x10000)
        {
            if (n + 2 >= max_chars) return 0;
            c -= 0x10000;
            out[n++] = 0xd800 | (c >> 10);
            out[n++] = 0xdc00 | (c & 0x3ff);
        }
        else
        {
            if (n + 1 >= max_chars) return 0;
            out[n++] = c;
        }
    }
    if (n >= max_chars) return 0;
    out[n++] = 0;
    return n * 2;
}

/* Whether a value is the Unity player's quality level, in its own key
 * (normal as horizon_fill_owner gives it). */
static inline int horizon_fill_unity_quality( const struct horizon_registry_fill *fill, const char *normal,
                                              const char *value )
{
    char quality[48];

    snprintf( quality, sizeof(quality), "%s_h%u", HORIZON_FILL_UNITY_QUALITY,
              horizon_fill_unity_hash( HORIZON_FILL_UNITY_QUALITY ) );
    return fill->unity[0] && !strcmp( normal, fill->unity ) && !strcasecmp( value, quality );
}

/* The Unity player's screen as PlayerPrefs keeps it, each an int (REG_DWORD)
 * under its name with "_h" and its djb2 hash: the size, and the mode --
 * Fullscreen mode, a FullScreenMode, from Unity 2018; Is Fullscreen mode, a
 * bool, before it. A game's first run starts at the screen's own 1280x720 in
 * a full-screen window (1 in both): a player whose build asks for more draws
 * pixels the screen scales away; one that asks for less keeps its own size
 * once it saves it, as every later run reads it from here. */
struct horizon_fill_unity_screen_value
{
    const char *name;
    unsigned int data;
    const char *what;
};

/* Which of those a value is, in the Unity player's own key on the first run;
 * NULL for any other. */
static inline const struct horizon_fill_unity_screen_value *
horizon_fill_unity_screen( const struct horizon_registry_fill *fill, const char *normal, const char *value )
{
    static const struct horizon_fill_unity_screen_value values[] =
    {
        { "Screenmanager Resolution Width", 1280, "the width of the Switch's screen" },
        { "Screenmanager Resolution Height", 720, "the height of the Switch's screen" },
        { "Screenmanager Fullscreen mode", 1, "a full-screen window" },
        { "Screenmanager Is Fullscreen mode", 1, "full screen" },
    };
    char name[64];
    size_t i;

    if (!fill->unity_screen || !fill->unity[0] || strcmp( normal, fill->unity )) return NULL;
    for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
    {
        snprintf( name, sizeof(name), "%s_h%u", values[i].name, horizon_fill_unity_hash( values[i].name ) );
        if (!strcasecmp( value, name )) return &values[i];
    }
    return NULL;
}

/* What a [UNITY] line says of a quality level the game had saved before and
 * keeps: which, since only the first is filled in. Fears to Fathom and
 * Gloomwood had one saved on their second run and their logs said nothing
 * of it; a level above the first may cost the memory they
 * ran out of. */
static inline void horizon_fill_unity_saved( unsigned int type, const unsigned char *data, unsigned int size,
                                             char *what, size_t what_size )
{
    unsigned int level;

    if (type != 4 || size < 4)  /* PlayerPrefs keeps an int as a REG_DWORD */
    {
        snprintf( what, what_size, "type %u, %u bytes, saved before: kept as it is", type, size );
        return;
    }
    level = data[0] | data[1] << 8 | data[2] << 16 | (unsigned int)data[3] << 24;
    snprintf( what, what_size, "%u (REG_DWORD), saved before: kept; %s", level,
              level ? "not the first level, which may take more memory; the game's menu can lower it"
                    : "the first level, as a rule the lowest" );
}

/* What to write for a value the game's key lacks: 1 with its type, data and
 * size and what it is (2 for a Unity player's quality level, 3 for its screen
 * on the first run), -1 for a serial or key, which is not guessed, 0 for a
 * value nothing is known of. */
static inline int horizon_fill_value( const struct horizon_registry_fill *fill, const char *normal, const char *value,
                                      unsigned int *type, unsigned char *data, unsigned int max, unsigned int *size,
                                      char *what, size_t what_size )
{
    const struct horizon_fill_known *known = horizon_fill_find_known( normal, value );
    const struct horizon_fill_unity_screen_value *screen = horizon_fill_unity_screen( fill, normal, value );
    const char *text = NULL, *kind_name = NULL;

    *size = 0;
    /* A Unity player with no quality level saved starts at the one its build
     * chose, as a rule one of the highest; 64-bit Unity games ran out of
     * the heap's 3 GB with their textures. The first
     * level, which every player has, takes the least. A level the player
     * chose is there and is not asked for. */
    if (horizon_fill_unity_quality( fill, normal, value ) && max >= 4)
    {
        memset( data, 0, 4 );
        *type = 4;  /* REG_DWORD */
        *size = 4;
        snprintf( what, what_size, "0 (REG_DWORD): the first of its quality levels, as a rule the lowest, "
                  "for less memory; the game's menu still changes it" );
        return 2;
    }
    if (screen && max >= 4)
    {
        data[0] = screen->data & 0xff;
        data[1] = (screen->data >> 8) & 0xff;
        data[2] = (screen->data >> 16) & 0xff;
        data[3] = screen->data >> 24;
        *type = 4;  /* REG_DWORD, as PlayerPrefs keeps an int */
        *size = 4;
        snprintf( what, what_size, "%u (REG_DWORD): %s, for the first run; the game's menu still changes it",
                  screen->data, screen->what );
        return 3;
    }
    if (known)
    {
        if (known->size > max) return 0;
        memcpy( data, known->data, known->size );
        *type = known->type;
        *size = known->size;
        snprintf( what, what_size, "%u bytes: %s", known->size, known->what );
        return 1;
    }
    switch (horizon_fill_value_kind( value ))
    {
    case HORIZON_FILL_SECRET: return -1;
    case HORIZON_FILL_FOLDER: text = fill->folder; kind_name = "the game's folder"; break;
    case HORIZON_FILL_EXE: text = fill->exe; kind_name = "the game's program"; break;
    case HORIZON_FILL_VERSION: text = fill->version; kind_name = "the version in its program's resource"; break;
    case HORIZON_FILL_LANGUAGE: text = fill->language; kind_name = "the console's language"; break;
    default: return 0;
    }
    if (!text[0] || !(*size = horizon_fill_wide( text, (unsigned short *)data, max / 2 ))) return 0;
    *type = 1;  /* REG_SZ */
    snprintf( what, what_size, "\"%s\", %s", text, kind_name );
    return 1;
}

/* The English name of a locale's language (ru-RU: russian), as Steam's games
 * keep it; empty for one not listed. */
static inline void horizon_fill_language( const char *locale, char *out, size_t size )
{
    static const struct { const char *code, *name; } languages[] =
    {
        { "en", "english" }, { "ru", "russian" }, { "de", "german" }, { "fr", "french" }, { "es", "spanish" },
        { "it", "italian" }, { "pl", "polish" }, { "pt", "portuguese" }, { "ja", "japanese" }, { "ko", "koreana" },
        { "zh", "schinese" }, { "nl", "dutch" }, { "uk", "ukrainian" }, { "cs", "czech" }, { "tr", "turkish" },
    };
    size_t i;

    if (size) out[0] = 0;
    if (!locale || strlen( locale ) < 2 || (locale[2] && locale[2] != '-' && locale[2] != '_')) return;
    for (i = 0; i < sizeof(languages) / sizeof(languages[0]); i++)
        if (!strncasecmp( locale, languages[i].code, 2 )) snprintf( out, size, "%s", languages[i].name );
}

#endif
