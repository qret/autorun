/* Exercise the registry wire adapter, including actual protocol layouts, and
 * the hives it saves and loads. */
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wine/server_protocol.h"
#include "../../dlls/ntdll/unix/horizon_registry.h"
struct horizon_server_request_header { int req; unsigned int request_size, reply_size; };
struct horizon_server_reply_header { unsigned int error, reply_size; };
#include "../../dlls/ntdll/unix/horizon_registry_wire.h"
#define HORIZON_REQ_CREATE_KEY REQ_create_key
#define HORIZON_REQ_OPEN_KEY REQ_open_key
#define HORIZON_REQ_DELETE_KEY REQ_delete_key
#define HORIZON_REQ_ENUM_KEY REQ_enum_key
#define HORIZON_REQ_SET_KEY_VALUE REQ_set_key_value
#define HORIZON_REQ_GET_KEY_VALUE REQ_get_key_value
#define HORIZON_REQ_ENUM_KEY_VALUE REQ_enum_key_value
#define HORIZON_REQ_DELETE_KEY_VALUE REQ_delete_key_value
#define HORIZON_REQ_SET_REGISTRY_NOTIFICATION REQ_set_registry_notification
#define HORIZON_REQ_RENAME_KEY REQ_rename_key
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_STATUS_BUFFER_TOO_SMALL 0xc0000023u
#define HORIZON_STATUS_NOT_IMPLEMENTED 0xc0000002u
#define HORIZON_SERVER_OBJECT_REG_KEY 1
#define HORIZON_SERVER_OBJECT_EVENT 2
struct horizon_server_connection { int reply_fd; };
struct horizon_server_object { int type; unsigned int refs, signaled; struct horizon_reg_key *reg_key; };
struct horizon_server_handle_entry { unsigned int handle; struct horizon_server_object *object; };
struct horizon_object_attributes { unsigned int rootdir, attributes, sd_len, name_len; };
struct horizon_object_name { unsigned int rootdir, name_len; const unsigned char *name; };
static struct horizon_reg horizon_registry;
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_handle_entry handles[64];
static unsigned int handle_count;
static unsigned char last_reply[64], payload[2048];
static unsigned int payload_size;
static struct horizon_server_handle_entry *horizon_server_find_handle_locked(unsigned int h)
{ return h && h <= handle_count && handles[h-1].object ? &handles[h-1] : NULL; }
static struct horizon_server_handle_entry *horizon_server_create_handle_locked(int type)
{
    struct horizon_server_handle_entry *e = &handles[handle_count++];
    assert(handle_count <= 64);
    e->handle = handle_count; e->object = calloc(1, sizeof(*e->object));
    e->object->type = type; e->object->refs = 1; return e;
}
static void horizon_server_free_object(struct horizon_server_object *o)
{ if(o->reg_key) horizon_reg_release(&horizon_registry, o->reg_key); free(o); }
static int horizon_server_write_reply(int fd, const void *r, unsigned int size, const void *data, unsigned int len)
{
    (void)fd; assert(size <= sizeof(last_reply) && len <= sizeof(payload));
    memset(last_reply,0,sizeof(last_reply)); memcpy(last_reply,r,size);
    if(len) memcpy(payload,data,len); payload_size = len; return 0;
}
static int horizon_server_write_status(int fd, unsigned int status)
{ struct horizon_server_reply_header r = {status,0}; return horizon_server_write_reply(fd,&r,sizeof(r),NULL,0); }
static unsigned int horizon_server_parse_object_attributes(const unsigned char *data, unsigned int size, struct horizon_object_name *n)
{
    const struct horizon_object_attributes *a = (const void *)data;
    if(size < sizeof(*a) || a->sd_len > size-sizeof(*a) || a->name_len > size-sizeof(*a)-a->sd_len) return HORIZON_REG_INVALID_PARAMETER;
    n->rootdir=a->rootdir; n->name=data+sizeof(*a)+a->sd_len; n->name_len=a->name_len; return 0;
}
static unsigned int horizon_server_object_attributes_size(const unsigned char *data, unsigned int size, unsigned int *offset)
{
    const struct horizon_object_attributes *a=(const void *)data;
    *offset=(sizeof(*a)+a->sd_len+a->name_len+3)&~3u;
    return *offset > size ? HORIZON_REG_INVALID_PARAMETER : 0;
}
/* horizon.c's fast waits (horizon_sync_fast.h): an event's state changes under
 * their lock, and its waiters are woken with it held (check_sync_fast.py runs
 * the real ones). */
static int fast_depth, fast_notified;
static void horizon_fast_lock_take(void) { fast_depth++; }
static void horizon_fast_lock_drop(void) { assert(fast_depth > 0); fast_depth--; }
static void horizon_sync_notify_object_locked(struct horizon_server_object *o, int satisfy)
{ assert(fast_depth && o->signaled && satisfy); fast_notified++; }
/* The hives go to a scratch directory, where rename fails over an existing
 * file as Horizon's RenameFile does. */
static char registry_dir[256];
#define HORIZON_REGISTRY_DIR registry_dir
static int horizon_rename(const char *from, const char *to)
{
    if (!access(to, F_OK)) { errno = EEXIST; return -1; }
    return rename(from, to);
}
static unsigned int hive_writes[2];
static int fail_write;
static void (*during_write)(void);
static FILE *checked_fopen(const char *path, const char *mode)
{
    if (!strcmp(mode, "wb"))
    {
        /* Disk I/O must never retain the shared server mutex. */
        assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
        pthread_mutex_unlock(&horizon_server_objects_mutex);
        hive_writes[strstr(path, "user.reg") != NULL]++;
        if (during_write) { void (*callback)(void) = during_write; during_write = NULL; callback(); }
        if (fail_write) { errno = EIO; return NULL; }
    }
    return fopen(path, mode);
}
#define fopen checked_fopen
#define rename horizon_rename
#include "../../dlls/ntdll/unix/horizon_registry_server.h"
/* The runtime's log; macOS will not link a weak reference nothing defines. */
int wine_nx_runtime_verbose;
static char traced[64][512];
static unsigned int traced_count;
void wine_nx_runtime_trace( const char *msg )
{
    assert(traced_count < 64);
    /* The log is written with the server unlocked. */
    assert(!pthread_mutex_trylock(&horizon_server_objects_mutex));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    snprintf(traced[traced_count++], sizeof(traced[0]), "%s", msg);
}
#undef rename
#undef fopen
#define CHECK_LAYOUT(n) _Static_assert(sizeof(struct horizon_##n) == sizeof(struct n), #n)
CHECK_LAYOUT(create_key_request); CHECK_LAYOUT(create_key_reply);
CHECK_LAYOUT(open_key_request); CHECK_LAYOUT(open_key_reply);
CHECK_LAYOUT(enum_key_request); CHECK_LAYOUT(enum_key_reply);
CHECK_LAYOUT(get_key_value_reply); CHECK_LAYOUT(enum_key_value_reply);
CHECK_LAYOUT(set_registry_notification_request);
_Static_assert(offsetof(struct horizon_enum_key_reply, modif) == offsetof(struct enum_key_reply, modif), "timestamp offset");
static struct horizon_server_connection connection;
static unsigned int status(void) { return ((struct horizon_server_reply_header *)last_reply)->error; }
static unsigned int wide(unsigned short *out, const char *in)
{ unsigned int n=0; while(*in) out[n++]=(unsigned char)*in++; return n*2; }
static unsigned int open_path(unsigned int root, const char *path)
{
    unsigned short name[256];
    struct horizon_open_key_request req = {{REQ_open_key,0,0},root,0,0};
    horizon_server_handle_registry(&connection,(void *)&req,(void *)name,wide(name,path));
    assert(!status()); return ((struct horizon_open_key_reply *)last_reply)->hkey;
}
static unsigned int open_status(unsigned int root, const char *path)
{
    unsigned short name[256];
    struct horizon_open_key_request req = {{REQ_open_key,0,0},root,0,0};
    horizon_server_handle_registry(&connection,(void *)&req,(void *)name,wide(name,path));
    return status();
}
static unsigned int query_status(unsigned int key, const char *value)
{
    unsigned short name[64];
    struct horizon_get_key_value_request get = {{REQ_get_key_value,0,sizeof(payload)},key};
    horizon_server_handle_registry(&connection,(void *)&get,(void *)name,wide(name,value));
    return status();
}
/* What a game asked for and did not find, once each, under Software only,
 * without Windows' and Wine's own branches, at most 40 lines a run. */
static void test_misses(void)
{
    static const char *const quiet[] = {
        "\\Registry\\Machine\\Software\\Microsoft\\DirectX",
        "\\Registry\\Machine\\Software\\Wow6432Node\\Microsoft\\DirectX",
        "\\Registry\\Machine\\Software\\Classes\\CLSID\\{00000000-0000-0000-0000-000000000000}",
        "\\Registry\\Machine\\Software\\Policies\\Microsoft",
        "\\Registry\\Machine\\Software\\Clients\\Media",
        "\\Registry\\Machine\\Software\\RegisteredApplications\\x",
        "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Wine\\AppDefaults\\generals.exe",
        "\\Registry\\Machine\\System\\CurrentControlSet\\Services\\Nothing",
        "\\Registry\\Machine\\Software",
        "\\Registry\\Machine\\SoftwareX\\Game",
    };
    struct horizon_reg_key *made;
    unsigned int software, game, i, before;
    char path[128];

    traced_count = 0;
    for (i = 0; i < sizeof(quiet) / sizeof(quiet[0]); i++)
        assert(open_status(0, quiet[i]) == HORIZON_REG_NAME_NOT_FOUND || !status());
    assert(!traced_count);
    assert(open_status(0, "\\Registry\\Machine\\Software\\Electronic Arts\\EA Games\\Generals") == HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == 1 && !strcmp(traced[0], "[REGMISS] HKLM\\SOFTWARE\\Electronic Arts\\EA Games\\Generals"));
    assert(open_status(0, "\\REGISTRY\\MACHINE\\SOFTWARE\\electronic arts\\EA Games\\Generals") == HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == 1);
    assert(open_status(0, "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Electronic Arts\\EA Games\\Generals") ==
           HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == 2 && !strcmp(traced[1], "[REGMISS] HKCU\\Software\\Electronic Arts\\EA Games\\Generals"));
    software = open_path(0, "\\Registry\\Machine\\Software");
    assert(open_status(software, "CD Projekt RED\\The Witcher") == HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == 3 && !strcmp(traced[2], "[REGMISS] HKLM\\SOFTWARE\\CD Projekt RED\\The Witcher"));
    assert(open_status(software, "Wow6432Node\\Electronic Arts") == HORIZON_REG_NAME_NOT_FOUND);
    assert(open_status(software, "MicrosoftGames\\Age") == HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == 5 && !strcmp(traced[3], "[REGMISS] HKLM\\SOFTWARE\\Wow6432Node\\Electronic Arts") &&
           !strcmp(traced[4], "[REGMISS] HKLM\\SOFTWARE\\MicrosoftGames\\Age"));
    made = horizon_reg_create_ascii(&horizon_registry, horizon_registry_hives[0], "Software\\Test Game");
    assert(made);  /* the tree holds it from here, as horizon_registry_init's keys */
    game = open_path(software, "Test Game");
    assert(traced_count == 5);
    assert(query_status(game, "Language") == HORIZON_REG_NAME_NOT_FOUND);
    assert(query_status(game, "") == HORIZON_REG_NAME_NOT_FOUND);
    assert(query_status(game, "LANGUAGE") == HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == 7 && !strcmp(traced[5], "[REGMISS] HKLM\\SOFTWARE\\Test Game : Language") &&
           !strcmp(traced[6], "[REGMISS] HKLM\\SOFTWARE\\Test Game : (default)"));
    assert(query_status(open_path(0, "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Wine\\Drivers"), "Nothing") ==
           HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == 7);
    /* 40 lines, the last saying so; then nothing more. */
    for (i = 0; i < 60; i++)
    {
        snprintf(path, sizeof(path), "Game %u", i);
        assert(open_status(software, path) == HORIZON_REG_NAME_NOT_FOUND);
    }
    assert(traced_count == HORIZON_REGISTRY_MISS_LIMIT);
    assert(!strcmp(traced[39], "[REGMISS] HKLM\\SOFTWARE\\Game 32 (and no more of these this run)"));
    assert(!strstr(traced[38], "no more"));
    before = traced_count;
    assert(open_status(0, "\\Registry\\Machine\\Software\\Another Game") == HORIZON_REG_NAME_NOT_FOUND);
    assert(query_status(game, "Version") == HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == before && horizon_registry_misses == HORIZON_REGISTRY_MISS_LIMIT);
    puts("Registry misses: Software only, without Windows' and Wine's branches, once each, 40 at most passed");
}
/* Nothing made or written since line from: misses named at most. */
static int no_fill_since(unsigned int from)
{
    for (; from < traced_count; from++) if (strncmp(traced[from], "[REGMISS] ", 10)) return 0;
    return 1;
}
/* A string value's UTF-16 as ASCII, for the checks below. */
static int payload_is(const char *text)
{
    unsigned int i, n = strlen(text);
    if (payload_size != (n + 1) * 2) return 0;
    for (i = 0; i <= n; i++) if (payload[i * 2] != (unsigned char)text[i] || payload[i * 2 + 1]) return 0;
    return 1;
}
static unsigned int query_reply(unsigned int key, const char *value)
{
    unsigned int result = query_status(key, value);
    return result;
}
/* A copied game's keys and values filled in as it asks for them
 * (horizon_registry_fill.h): its own only, made persistent, nothing there
 * already changed, serials not guessed. */
static void test_fill(void)
{
    static const char hkcu[] = "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\";
    struct horizon_registry_fill *fill = &horizon_registry_fill;
    struct horizon_reg_key *made;
    unsigned int mafia, machine, other, before, i;
    char path[256], normal[64];

    /* The names: generic ones and short ones are not taken; "The " is left out. */
    assert(horizon_fill_normalize("The Witcher", 11, normal, sizeof(normal)) == 7 && !strcmp(normal, "witcher"));
    assert(horizon_fill_normalize("Theatre", 7, normal, sizeof(normal)) == 7 && !strcmp(normal, "theatre"));
    assert(horizon_fill_normalize("Illusion Softworks, Inc.", 24, normal, sizeof(normal)) &&
           !strcmp(normal, "illusionsoftworksinc"));
    assert(horizon_fill_value_kind("InstallPath") == HORIZON_FILL_FOLDER);
    assert(horizon_fill_value_kind("Install Path") == HORIZON_FILL_FOLDER);
    assert(horizon_fill_value_kind("Install_Dir") == HORIZON_FILL_FOLDER);
    assert(horizon_fill_value_kind("InstallLocation") == HORIZON_FILL_FOLDER);
    assert(horizon_fill_value_kind("ExePath") == HORIZON_FILL_EXE);
    assert(horizon_fill_value_kind("Version") == HORIZON_FILL_VERSION);
    assert(horizon_fill_value_kind("Language") == HORIZON_FILL_LANGUAGE);
    assert(horizon_fill_value_kind("CDKey") == HORIZON_FILL_SECRET);
    assert(horizon_fill_value_kind("Serial Number") == HORIZON_FILL_SECRET);
    assert(horizon_fill_value_kind("ergc") == HORIZON_FILL_SECRET);
    assert(horizon_fill_value_kind("Volume") == HORIZON_FILL_NONE);
    assert(horizon_fill_value_kind("PathOfExile") == HORIZON_FILL_NONE);
    /* A string's Hungarian prefix: Fallout 4's sBasePath, and others'. */
    assert(horizon_fill_value_kind("sBasePath") == HORIZON_FILL_FOLDER);
    assert(horizon_fill_value_kind("szInstallDir") == HORIZON_FILL_FOLDER);
    assert(horizon_fill_value_kind("strGamePath") == HORIZON_FILL_FOLDER);
    assert(horizon_fill_value_kind("sExePath") == HORIZON_FILL_EXE);
    assert(horizon_fill_value_kind("sLanguage") == HORIZON_FILL_LANGUAGE);
    assert(horizon_fill_value_kind("sSerial") == HORIZON_FILL_SECRET);
    assert(horizon_fill_value_kind("sbasepath") == HORIZON_FILL_NONE);
    assert(horizon_fill_value_kind("steamPath") == HORIZON_FILL_NONE);
    assert(horizon_fill_value_kind("SBasePath") == HORIZON_FILL_NONE);
    assert(horizon_fill_value_kind("sVolume") == HORIZON_FILL_NONE);
    assert(horizon_fill_value_kind("s") == HORIZON_FILL_NONE);
    assert(horizon_fill_value_kind("xBasePath") == HORIZON_FILL_NONE);
    assert(horizon_fill_program_folder("System", 6) && horizon_fill_program_folder("Binaries", 8) &&
           !horizon_fill_program_folder("Mafia", 5));
    horizon_fill_language("ru-RU", normal, sizeof(normal));
    assert(!strcmp(normal, "russian"));
    horizon_fill_language("en-US", normal, sizeof(normal));
    assert(!strcmp(normal, "english"));
    horizon_fill_language("xx-XX", normal, sizeof(normal));
    assert(!normal[0]);
    horizon_fill_language("rus", normal, sizeof(normal));
    assert(!normal[0]);

    memset(fill, 0, sizeof(*fill));
    assert(horizon_fill_add(fill, "Mafia", 5, "ProductName", 1));
    assert(horizon_fill_add(fill, "Illusion Softworks", 18, "CompanyName", 0));
    assert(!horizon_fill_add(fill, "Game", 4, "the program", 1));
    assert(!horizon_fill_add(fill, "PC", 2, "its folder", 1));
    assert(!horizon_fill_add(fill, "MAFIA", 5, "its folder", 1));
    assert(horizon_fill_add(fill, "witcher", 7, "the program", 1));
    assert(fill->count == 3);
    snprintf(fill->folder, sizeof(fill->folder), "Z:\\PC Games\\Mafia\\");
    snprintf(fill->exe, sizeof(fill->exe), "Z:\\PC Games\\Mafia\\Game.exe");
    snprintf(fill->version, sizeof(fill->version), "1.2");
    snprintf(fill->language, sizeof(fill->language), "english");

    /* Off: nothing is made, the miss is only a miss. */
    traced_count = 0;
    snprintf(path, sizeof(path), "%sIllusion Softworks\\Mafia", hkcu);
    assert(open_status(0, path) == HORIZON_REG_NAME_NOT_FOUND);
    assert(!traced_count);

    fill->enabled = 1;
    mafia = open_path(0, path);
    assert(traced_count == 1 &&
           !strcmp(traced[0], "[REGFILL] HKCU\\Software\\Illusion Softworks\\Mafia = key made "
                              "(the game's: ProductName \"Mafia\")"));
    assert(!horizon_registry_key(mafia, &made));
    assert(!(made->flags & HORIZON_REG_FLAG_VOLATILE) && !(made->parent->flags & HORIZON_REG_FLAG_VOLATILE));
    /* Made once: the next open finds it, with nothing more to say. */
    assert(open_status(0, path) == HORIZON_REG_SUCCESS && traced_count == 1);

    /* The settings Mafia quits without, known for its key. */
    assert(query_reply(mafia, "LS3D_setup") == HORIZON_REG_SUCCESS);
    assert(payload_size == 0x3f && payload[0] == 0x14 && payload[2] == 0x20 && payload[3] == 0x03 &&
           payload[6] == 0x58 && payload[7] == 0x02 && payload[10] == 32 && payload[0x15] == 1 &&
           payload[0x16] == 1 && payload[0x26] == 1 && payload[0x29] == 0x80 && payload[0x2a] == 0x3f);
    assert(((struct horizon_get_key_value_reply *)last_reply)->type == 3);
    assert(traced_count == 2 && strstr(traced[1], "[REGFILL] HKCU\\Software\\Illusion Softworks\\Mafia\\LS3D_setup = 63 bytes: "));
    assert(query_reply(mafia, "InstallPath") == HORIZON_REG_SUCCESS && payload_is("Z:\\PC Games\\Mafia\\"));
    assert(((struct horizon_get_key_value_reply *)last_reply)->type == 1);
    assert(traced_count == 3 &&
           !strcmp(traced[2], "[REGFILL] HKCU\\Software\\Illusion Softworks\\Mafia\\InstallPath = "
                              "\"Z:\\PC Games\\Mafia\\\", the game's folder (the game's key: ProductName \"Mafia\")"));
    assert(query_reply(mafia, "ExePath") == HORIZON_REG_SUCCESS && payload_is("Z:\\PC Games\\Mafia\\Game.exe"));
    assert(query_reply(mafia, "Version") == HORIZON_REG_SUCCESS && payload_is("1.2"));
    assert(query_reply(mafia, "Language") == HORIZON_REG_SUCCESS && payload_is("english"));
    before = traced_count;
    /* Asked again: there now, as the game would find it next time. */
    assert(query_reply(mafia, "InstallPath") == HORIZON_REG_SUCCESS && traced_count == before);
    /* A serial is not guessed, and said so once; what nothing is known of stays a miss. */
    assert(query_reply(mafia, "CDKey") == HORIZON_REG_NAME_NOT_FOUND);
    assert(traced_count == before + 1 && strstr(traced[before], "Mafia\\CDKey not filled: a serial or key"));
    assert(query_reply(mafia, "CDKey") == HORIZON_REG_NAME_NOT_FOUND && traced_count == before + 1);
    assert(query_reply(mafia, "Volume") == HORIZON_REG_NAME_NOT_FOUND && traced_count == before + 1);
    assert(query_reply(mafia, "") == HORIZON_REG_NAME_NOT_FOUND && traced_count == before + 1);

    /* A value there already stays as it is. */
    made = horizon_reg_create_ascii(&horizon_registry, horizon_registry_hives[0], "Software\\Illusion Softworks\\Mafia");
    assert(made);
    {
        static const unsigned short install[] = u"InstallPath", old[] = u"D:\\Old\\";
        assert(!horizon_reg_set_value(&horizon_registry, made, install, sizeof(install) - 2, 1, old, sizeof(old)));
    }
    machine = open_path(0, "\\Registry\\Machine\\Software\\Illusion Softworks\\Mafia");
    before = traced_count;
    assert(query_reply(machine, "InstallPath") == HORIZON_REG_SUCCESS && payload_is("D:\\Old\\"));
    assert(traced_count == before);

    /* Others' keys: another program's, Windows', a game of the same company. */
    static const char *const others[] = {
        "\\Registry\\Machine\\Software\\Codemasters\\Colin McRae Rally",
        "\\Registry\\Machine\\Software\\Microsoft\\Mafia",
        "\\Registry\\Machine\\Software\\Wow6432Node\\Microsoft\\Mafia",
        "\\Registry\\Machine\\Software\\Havok",
        "\\Registry\\Machine\\Software\\Illusion Softworks\\Hidden & Dangerous 2",
        "\\Registry\\Machine\\System\\Mafia",
        "\\Registry\\Machine\\Software\\Mafiaso\\Game",
    };
    for (i = 0; i < sizeof(others) / sizeof(others[0]); i++)
    {
        assert(open_status(0, others[i]) == HORIZON_REG_NAME_NOT_FOUND);
        assert(traced_count == before);
    }
    /* Under a name that only ends like Mafia's key, no settings of Mafia's. */
    other = open_path(0, "\\Registry\\Machine\\Software\\Not Illusion Softworks\\Mafia");
    assert(traced_count == before + 1);
    assert(query_reply(other, "LS3D_setup") == HORIZON_REG_NAME_NOT_FOUND);
    /* The company's own root key, which its installer makes first, and the
     * 32-bit view; "The " left out of The Witcher's. */
    assert(open_status(0, "\\Registry\\Machine\\Software\\Wow6432Node\\Illusion Softworks") == HORIZON_REG_SUCCESS);
    assert(traced_count == before + 2 &&
           strstr(traced[before + 1], "Wow6432Node\\Illusion Softworks = key made (the game's: CompanyName"));
    assert(open_status(0, "\\Registry\\Machine\\Software\\Wow6432Node\\Illusion Softworks\\Mafia") == HORIZON_REG_SUCCESS);
    other = open_path(0, "\\Registry\\Machine\\Software\\CD Projekt RED\\The Witcher");
    assert(traced_count == before + 4 && strstr(traced[before + 3], "The Witcher = key made (the game's: the program \"witcher\")"));
    assert(query_reply(other, "InstallFolder") == HORIZON_REG_SUCCESS && payload_is("Z:\\PC Games\\Mafia\\"));
    fill->enabled = 0;

    /* A Unity player: PlayerPrefs' names carry "_h" and the djb2 hash of the
     * name, as BALDI and CloverPit asked for them and
     * as Unity's documentation names DeckBase_h3232628825. */
    assert(horizon_fill_unity_hash(HORIZON_FILL_UNITY_QUALITY) == 1669003810u);
    assert(horizon_fill_unity_hash("DeckBase") == 3232628825u);
    assert(horizon_fill_unity_hash("Screenmanager Resolution Width") == 182942802u);
    assert(horizon_fill_unity_hash("NotifChecked") == 2720808280u);
    {
        /* A level saved before, as a [UNITY] line says it. */
        static const unsigned char zero[4], two[4] = { 2 }, big[4] = { 0, 0, 0, 0x80 };
        char what[160];

        horizon_fill_unity_saved(4, zero, 4, what, sizeof(what));
        assert(!strcmp(what, "0 (REG_DWORD), saved before: kept; the first level, as a rule the lowest"));
        horizon_fill_unity_saved(4, big, 4, what, sizeof(what));
        assert(strstr(what, "2147483648 (REG_DWORD), saved before: kept; not the first") == what);
        horizon_fill_unity_saved(1, two, 4, what, sizeof(what));
        assert(!strcmp(what, "type 1, 4 bytes, saved before: kept as it is"));
        horizon_fill_unity_saved(4, two, 2, what, sizeof(what));
        assert(!strcmp(what, "type 4, 2 bytes, saved before: kept as it is"));
    }
    /* app.info: the company's line, then the product's. */
    memset(fill, 0, sizeof(*fill));
    assert(!horizon_fill_unity(fill, "Panik Arcade", 12) && !fill->unity[0]);
    assert(!horizon_fill_unity(fill, "\nCloverPit", 10) && !fill->unity[0]);
    assert(!horizon_fill_unity(fill, "Panik\\Arcade\nCloverPit", 22) && !fill->unity[0]);
    assert(horizon_fill_unity(fill, "Panik Arcade\r\nCloverPit\r\n", 25));
    assert(!strcmp(fill->unity, "panikarcade\\cloverpit") && !strcmp(fill->unity_shown, "Panik Arcade\\CloverPit"));
    assert(horizon_fill_unity(fill, "Basically Games\nBaldi's Basics Plus", 35));
    assert(!strcmp(fill->unity, "basicallygames\\baldisbasicsplus") &&
           !strcmp(fill->unity_shown, "Basically Games\\Baldi's Basics Plus"));
    /* Its key is the game's whatever the program is called (BALDI.exe names
     * no part of it); the quality level it lacks is the first, a DWORD 0. */
    fill->enabled = 1;
    traced_count = 0;
    snprintf(path, sizeof(path), "%sBasically Games\\Baldi's Basics Plus", hkcu);
    other = open_path(0, path);
    assert(traced_count == 1 &&
           !strcmp(traced[0], "[REGFILL] HKCU\\Software\\Basically Games\\Baldi's Basics Plus = key made (the game's: "
                              "app.info of its Unity player, \"Basically Games\\Baldi's Basics Plus\")"));
    assert(query_reply(other, "UnityGraphicsQuality_h1669003810") == HORIZON_REG_SUCCESS);
    assert(((struct horizon_get_key_value_reply *)last_reply)->type == 4 && payload_size == 4 &&
           !payload[0] && !payload[1] && !payload[2] && !payload[3]);
    assert(traced_count == 2 &&
           strstr(traced[1], "[UNITY] HKCU\\Software\\Basically Games\\Baldi's Basics Plus\\"
                             "UnityGraphicsQuality_h1669003810 = 0 (REG_DWORD): the first of its quality levels") ==
               traced[1]);
    before = traced_count;
    /* Its other preferences, and the name without the hash, are its own. */
    assert(query_reply(other, "UnityGraphicsQuality") == HORIZON_REG_NAME_NOT_FOUND);
    assert(query_reply(other, "Screenmanager Resolution Width_h182942802") == HORIZON_REG_NAME_NOT_FOUND);
    assert(no_fill_since(before));
    /* Another key of the game's, by its program's name: no quality level. */
    assert(horizon_fill_add(fill, "BALDI", 5, "the program", 1));
    snprintf(path, sizeof(path), "%sBaldi", hkcu);
    other = open_path(0, path);
    assert(traced_count == before + 1 && strstr(traced[before], "Baldi = key made (the game's: the program"));
    assert(query_reply(other, "UnityGraphicsQuality_h1669003810") == HORIZON_REG_NAME_NOT_FOUND);
    before = traced_count;
    assert(no_fill_since(before));
    /* A level the player chose is kept. */
    made = horizon_reg_create_ascii(&horizon_registry, horizon_registry_hives[1], "Software\\Panik Arcade\\CloverPit");
    assert(made);
    {
        static const unsigned short quality[] = u"UnityGraphicsQuality_h1669003810";
        static const unsigned int three = 3;
        assert(!horizon_reg_set_value(&horizon_registry, made, quality, sizeof(quality) - 2, 4, &three, 4));
    }
    assert(horizon_fill_unity(fill, "Panik Arcade\nCloverPit\n", 23));
    snprintf(path, sizeof(path), "%sPanik Arcade\\CloverPit", hkcu);
    other = open_path(0, path);
    /* Kept, and said once a run with the level it is (Fears to Fathom's and
     * Gloomwood's second runs said nothing). Baldi's run above said its
     * filled level; this is another run. */
    assert(horizon_registry_unity_said);
    horizon_registry_unity_said = 0;
    assert(query_reply(other, "UnityGraphicsQuality_h1669003810") == HORIZON_REG_SUCCESS &&
           payload_size == 4 && payload[0] == 3);
    assert(traced_count == before + 1 &&
           !strcmp(traced[before], "[UNITY] HKCU\\Software\\Panik Arcade\\CloverPit\\UnityGraphicsQuality_h1669003810 = "
                                   "3 (REG_DWORD), saved before: kept; not the first level, which may take more "
                                   "memory; the game's menu can lower it"));
    before = traced_count;
    assert(query_reply(other, "UnityGraphicsQuality_h1669003810") == HORIZON_REG_SUCCESS && no_fill_since(before));
    /* Its other values and a name one digit off say nothing. */
    horizon_registry_unity_said = 0;
    assert(query_reply(other, "UnityGraphicsQuality_h1669003811") == HORIZON_REG_NAME_NOT_FOUND);
    {
        static const unsigned short width[] = u"Screenmanager Resolution Width_h182942802";
        static const unsigned int zero = 0;
        assert(!horizon_reg_set_value(&horizon_registry, made, width, sizeof(width) - 2, 4, &zero, 4));
    }
    assert(query_reply(other, "Screenmanager Resolution Width_h182942802") == HORIZON_REG_SUCCESS &&
           no_fill_since(before) && !horizon_registry_unity_said);
    horizon_registry_unity_said = 1;
    /* The first run (horizon-wine/source/first_run.h): the screen size and
     * mode it asks for and has not saved are 1280x720 in a full-screen
     * window, persistent, in a [FIRSTRUN] line; a size it saved is kept, and
     * the quality level's line is still to come. */
    fill->unity_screen = 1;
    horizon_registry_unity_said = 0;
    before = traced_count;
    assert(query_reply(other, "Screenmanager Resolution Width_h182942802") == HORIZON_REG_SUCCESS &&
           payload_size == 4 && !payload[0] && !payload[1] && no_fill_since(before));
    {
        static const struct { const char *name; unsigned int value; const char *line; } screen[] =
        {
            { "Screenmanager Resolution Height_h2627697771", 720, "the height of the Switch's screen" },
            { "Screenmanager Fullscreen mode_h3630240806", 1, "a full-screen window" },
            { "Screenmanager Is Fullscreen mode_h3981298716", 1, "full screen" },
        };
        unsigned int i;

        for (i = 0; i < sizeof(screen) / sizeof(screen[0]); i++)
        {
            char expect[400];

            before = traced_count;
            assert(query_reply(other, screen[i].name) == HORIZON_REG_SUCCESS);
            assert(((struct horizon_get_key_value_reply *)last_reply)->type == 4 && payload_size == 4 &&
                   (payload[0] | payload[1] << 8 | payload[2] << 16 | (unsigned int)payload[3] << 24) ==
                       screen[i].value);
            snprintf(expect, sizeof(expect), "[FIRSTRUN] Unity: HKCU\\Software\\Panik Arcade\\CloverPit\\%s = %u "
                     "(REG_DWORD): %s, for the first run; the game's menu still changes it (the game's key: app.info "
                     "of its Unity player, \"Panik Arcade\\CloverPit\")", screen[i].name, screen[i].value,
                     screen[i].line);
            assert(traced_count == before + 1 && !strcmp(traced[before], expect));
            before = traced_count;
            assert(query_reply(other, screen[i].name) == HORIZON_REG_SUCCESS && payload[0] == (screen[i].value & 0xff) &&
                   no_fill_since(before));
        }
    }
    assert(!horizon_registry_unity_said);
    /* Not a name without its hash, nor one a digit off, nor its other values. */
    before = traced_count;
    assert(query_reply(other, "Screenmanager Resolution Height") == HORIZON_REG_NAME_NOT_FOUND);
    assert(query_reply(other, "Screenmanager Resolution Height_h2627697772") == HORIZON_REG_NAME_NOT_FOUND);
    assert(query_reply(other, "Screenmanager Resolution Use Native_h1405027254") == HORIZON_REG_NAME_NOT_FOUND);
    assert(no_fill_since(before));
    /* Nor in another key of the game's, named by its program. */
    snprintf(path, sizeof(path), "%sBaldi", hkcu);
    assert(query_reply(open_path(0, path), "Screenmanager Resolution Height_h2627697771") ==
           HORIZON_REG_NAME_NOT_FOUND && no_fill_since(before));
    /* Later runs: not filled, the player's own size from his menu or none. */
    fill->unity_screen = 0;
    assert(horizon_fill_unity(fill, "Basically Games\nBaldi's Basics Plus", 35));
    snprintf(path, sizeof(path), "%sBasically Games\\Baldi's Basics Plus", hkcu);
    {
        unsigned int baldi = open_path(0, path);

        assert(query_reply(baldi, "Screenmanager Resolution Width_h182942802") == HORIZON_REG_NAME_NOT_FOUND &&
               no_fill_since(before));
        fill->unity_screen = 1;
        assert(query_reply(baldi, "Screenmanager Resolution Width_h182942802") == HORIZON_REG_SUCCESS &&
               payload_size == 4 && payload[0] == (1280 & 0xff) && payload[1] == 1280 >> 8 && payload[2] == 0 &&
               traced_count == before + 1 && strstr(traced[before], "[FIRSTRUN] Unity: "));
        before = traced_count;
    }
    fill->unity_screen = 0;
    assert(horizon_fill_unity(fill, "Panik Arcade\nCloverPit\n", 23));
    horizon_registry_unity_said = 1;
    /* Not the machine's key of that name, a key below it nor the company's. */
    assert(open_status(0, "\\Registry\\Machine\\Software\\Panik Arcade\\CloverPit") == HORIZON_REG_NAME_NOT_FOUND);
    snprintf(path, sizeof(path), "%sPanik Arcade\\CloverPit\\Saves", hkcu);
    assert(open_status(0, path) == HORIZON_REG_NAME_NOT_FOUND);
    snprintf(path, sizeof(path), "%sPanik Arcade Two", hkcu);
    assert(open_status(0, path) == HORIZON_REG_NAME_NOT_FOUND && no_fill_since(before));
    /* Off, nothing: another player's key stays a miss. */
    fill->enabled = 0;
    assert(horizon_fill_unity(fill, "Ved\nMegabonk", 12));
    snprintf(path, sizeof(path), "%sVed\\Megabonk", hkcu);
    assert(open_status(0, path) == HORIZON_REG_NAME_NOT_FOUND && no_fill_since(before));
    /* Nor a level saved before. */
    assert(horizon_fill_unity(fill, "Panik Arcade\nCloverPit\n", 23));
    horizon_registry_unity_said = 0;
    snprintf(path, sizeof(path), "%sPanik Arcade\\CloverPit", hkcu);
    other = open_path(0, path);
    assert(query_reply(other, "UnityGraphicsQuality_h1669003810") == HORIZON_REG_SUCCESS && payload[0] == 3 &&
           no_fill_since(before) && !horizon_registry_unity_said);
    memset(fill, 0, sizeof(*fill));
    puts("Registry fill: a copied game's own keys and values made as it asks, persistent; others', values there "
         "and serials left alone; a Unity player's missing quality level the first, its screen 1280x720 on the first run passed");
}
static const unsigned short none[1];
static struct horizon_reg_key *open_key(struct horizon_reg_key *base, const unsigned short *path, unsigned int len)
{
    struct horizon_reg_key *key;
    return horizon_reg_open(&horizon_registry, base, path, len, 0, &key) ? NULL : key;
}
static struct horizon_reg_key *machine_key(void)
{
    static const unsigned short name[] = u"Machine";
    unsigned int index;
    return horizon_reg_find_subkey(horizon_registry.root, name, sizeof(name) - 2, &index);
}
/* horizon_reg_create makes only the last element of a path. */
static struct horizon_reg_key *create_path(const unsigned short *path, unsigned int len, unsigned int options,
                                           const unsigned short *class, unsigned int classlen)
{
    struct horizon_reg_key *key = NULL;
    unsigned int end;
    for (end = 2; end <= len; end += 2)
    {
        if (end < len && path[end / 2] != '\\') continue;
        if (key) horizon_reg_release(&horizon_registry, key);
        horizon_reg_create(&horizon_registry, machine_key(), path, end, 0, end == len ? options : 0,
                           end == len ? class : NULL, end == len ? classlen : 0, &key);
        assert(key);
    }
    return key;
}
static void check_value(struct horizon_reg_key *base, const unsigned short *path, unsigned int path_len,
                        const unsigned short *name, unsigned int namelen, int type, const void *data, unsigned int len)
{
    struct horizon_reg_key *key = open_key(base, path, path_len);
    unsigned char buffer[256];
    unsigned int total = 0, size;
    int got;
    assert(key);
    assert(horizon_reg_get_value(key, name, namelen, &got, &total, buffer, sizeof(buffer), &size) == HORIZON_REG_SUCCESS);
    assert(got == type && total == len && size == len && !memcmp(buffer, data, len));
    horizon_reg_release(&horizon_registry, key);
}
static int key_exists(const unsigned short *path, unsigned int len)
{
    struct horizon_reg_key *key = open_key(machine_key(), path, len);
    if (key) horizon_reg_release(&horizon_registry, key);
    return key != NULL;
}
/* A restart of the runtime: the hives load again from the files. */
static void reload(void)
{
    horizon_reg_release(&horizon_registry, horizon_registry.root);
    horizon_registry.root = NULL;
    assert(!horizon_registry_init());
}
static void test_machine_identity(void)
{
    static const unsigned short *computer_paths[] = {
        u"System\\CurrentControlSet\\Control\\ComputerName\\ComputerName",
        u"System\\CurrentControlSet\\Control\\ComputerName\\ActiveComputerName"
    };
    static const unsigned short parameters[] = u"System\\CurrentControlSet\\Services\\Tcpip\\Parameters";
    static const unsigned short computer[] = u"ComputerName", hostname[] = u"Hostname", domain[] = u"Domain";
    static const unsigned short netbios[] = u"WINE-NX", dns[] = u"wine-nx", custom[] = u"MY-SWITCH";
    unsigned int i, len;
    struct horizon_reg_key *key;

    for (i = 0; i < 2; i++)
    {
        for (len = 0; computer_paths[i][len / 2]; len += 2) {}
        check_value(machine_key(), computer_paths[i], len, computer, sizeof(computer) - 2,
                    HORIZON_REG_SZ, netbios, sizeof(netbios));
        key = open_key(machine_key(), computer_paths[i], len);
        assert(!horizon_reg_set_value(&horizon_registry, key, computer, sizeof(computer) - 2,
                                      HORIZON_REG_SZ, custom, sizeof(custom)));
        horizon_reg_release(&horizon_registry, key);
    }
    check_value(machine_key(), parameters, sizeof(parameters) - 2, hostname, sizeof(hostname) - 2,
                HORIZON_REG_SZ, dns, sizeof(dns));
    check_value(machine_key(), parameters, sizeof(parameters) - 2, domain, sizeof(domain) - 2,
                HORIZON_REG_SZ, none, sizeof(none));
    assert(horizon_registry_flush());
    reload();
    for (i = 0; i < 2; i++)
    {
        for (len = 0; computer_paths[i][len / 2]; len += 2) {}
        check_value(machine_key(), computer_paths[i], len, computer, sizeof(computer) - 2,
                    HORIZON_REG_SZ, custom, sizeof(custom));
    }
    puts("Machine identity: NetBIOS/DNS defaults and saved overrides passed");
}
/* The seed fills in what a saved hive lacks and leaves what it has. */
static void test_documents_parsing(void)
{
    static const unsigned short path[] = u"Software\\Classes\\CLSID\\{450d8fba-ad25-11d0-98a8-0800361b1103}\\ShellFolder";
    static const unsigned short name[] = u"WantsForParsing", custom[] = u"existing";
    struct horizon_reg_key *key;

    check_value(machine_key(), path, sizeof(path) - 2, name, sizeof(name) - 2, HORIZON_REG_SZ, none, sizeof(none));
    key = open_key(machine_key(), path, sizeof(path) - 2);
    assert(key);
    assert(!horizon_reg_set_value(&horizon_registry, key, name, sizeof(name) - 2,
                                  HORIZON_REG_SZ, custom, sizeof(custom)));
    horizon_reg_release(&horizon_registry, key);
    assert(horizon_registry_flush());
    reload();
    check_value(machine_key(), path, sizeof(path) - 2, name, sizeof(name) - 2, HORIZON_REG_SZ, custom, sizeof(custom));
    key = open_key(machine_key(), path, sizeof(path) - 2);
    assert(key);
    assert(!horizon_reg_delete(&horizon_registry, key));
    horizon_reg_release(&horizon_registry, key);
    assert(horizon_registry_flush());
    reload();
    check_value(machine_key(), path, sizeof(path) - 2, name, sizeof(name) - 2, HORIZON_REG_SZ, none, sizeof(none));
    puts("My Documents parsing: seeded, saved value kept, missing value restored passed");
}
/* The Visual C++ runtime in the seed, as wine.inf writes it and as Unreal's
 * BootstrapPackagedGame reads it through the server: Major, Minor, Bld and
 * Rbld of the x64 key; x86 for 32-bit programs, also under Wow6432Node. */
static void test_vc_runtime(void)
{
    static const char *keys[] = {
        "\\Registry\\Machine\\Software\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\x64",
        "\\Registry\\Machine\\SOFTWARE\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\x86",
        "\\Registry\\Machine\\Software\\Wow6432Node\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\x86",
    };
    static const struct { const char *name; unsigned int value; } dwords[] = {
        { "Installed", 1 }, { "Major", 14 }, { "Minor", 42 }, { "Bld", 34433 }, { "Rbld", 0 },
    };
    static const unsigned short version[] = u"14.42.34433.0";
    struct horizon_get_key_value_request get = {{REQ_get_key_value,0,sizeof(payload)},0};
    unsigned short name[64];
    unsigned int i, j, value;

    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
    {
        get.hkey = open_path(0, keys[i]);
        assert(get.hkey);
        for (j = 0; j < sizeof(dwords) / sizeof(dwords[0]); j++)
        {
            horizon_server_handle_registry(&connection, (void *)&get, (void *)name, wide(name, dwords[j].name));
            assert(!status() && ((struct horizon_get_key_value_reply *)last_reply)->type == HORIZON_REG_DWORD);
            assert(payload_size == 4);
            memcpy(&value, payload, 4);
            assert(value == dwords[j].value);
        }
        horizon_server_handle_registry(&connection, (void *)&get, (void *)name, wide(name, "Version"));
        assert(!status() && ((struct horizon_get_key_value_reply *)last_reply)->type == HORIZON_REG_SZ);
        assert(payload_size == sizeof(version) && !memcmp(payload, version, sizeof(version)));
    }
    puts("VC++ runtime: x64 and x86 keys with wine.inf's 14.42.34433.0, as BootstrapPackagedGame reads them passed");
}
/* The Windows Runtime classes in the seed, read as combase's
 * get_library_for_classid reads them: ApiInformation in wintypes.dll and the
 * eight windows.gaming.input.dll serves. */
static void test_winrt_class(void)
{
    static const char *gaming[] = {
        "RawGameController", "Gamepad", "RacingWheel", "Custom.GameControllerFactoryManager",
        "ForceFeedback.ConstantForceEffect", "ForceFeedback.RampForceEffect",
        "ForceFeedback.PeriodicForceEffect", "ForceFeedback.ConditionForceEffect",
    };
    static const unsigned short gaming_dll[] = u"C:\\windows\\system32\\windows.gaming.input.dll";
    char class_name[128];
    unsigned int i, count;
    static const unsigned short path[] =
        u"Software\\Microsoft\\WindowsRuntime\\ActivatableClassId\\Windows.Foundation.Metadata.ApiInformation";
    static const unsigned short activation[] = u"ActivationType", threading[] = u"Threading";
    static const unsigned short dll[] = u"C:\\windows\\system32\\wintypes.dll";
    static const unsigned char zero[4];
    unsigned short name[64];
    struct horizon_get_key_value_request get = {{REQ_get_key_value,0,sizeof(payload)},0};
    unsigned int root = open_path(0, "\\Registry\\Machine\\Software\\Microsoft\\WindowsRuntime\\ActivatableClassId");

    get.hkey = open_path(root, "Windows.Foundation.Metadata.ApiInformation");
    horizon_server_handle_registry(&connection, (void *)&get, (void *)name, wide(name, "DllPath"));
    assert(!status() && ((struct horizon_get_key_value_reply *)last_reply)->type == HORIZON_REG_SZ);
    assert(payload_size == sizeof(dll) && !memcmp(payload, dll, sizeof(dll)));
    check_value(machine_key(), path, sizeof(path) - 2, activation, sizeof(activation) - 2, HORIZON_REG_DWORD, zero, 4);
    check_value(machine_key(), path, sizeof(path) - 2, threading, sizeof(threading) - 2, HORIZON_REG_DWORD, zero, 4);
    for (i = 0; i < sizeof(gaming) / sizeof(gaming[0]); i++)
    {
        snprintf(class_name, sizeof(class_name), "Windows.Gaming.Input.%s", gaming[i]);
        get.hkey = open_path(root, class_name);
        horizon_server_handle_registry(&connection, (void *)&get, (void *)name, wide(name, "DllPath"));
        assert(!status() && ((struct horizon_get_key_value_reply *)last_reply)->type == HORIZON_REG_SZ);
        assert(payload_size == sizeof(gaming_dll) && !memcmp(payload, gaming_dll, sizeof(gaming_dll)));
    }
    /* No more of them than that. */
    {
        struct horizon_reg_key *classes = open_key(machine_key(), u"Software\\Microsoft\\WindowsRuntime\\ActivatableClassId",
                                                   sizeof(u"Software\\Microsoft\\WindowsRuntime\\ActivatableClassId") - 2);
        assert(classes);
        count = classes->subkey_count;
        horizon_reg_release(&horizon_registry, classes);
    }
    assert(count == 1 + sizeof(gaming) / sizeof(gaming[0]));
    puts("WinRT classes: ApiInformation in wintypes.dll, Windows.Gaming.Input's in its DLL, as combase reads them passed");
}

/* The runtime's HID gamepad writes its Plug and Play keys from the registry's
 * load (horizon-wine/source/hid_gamepad.c); here a stand-in writes one device
 * the same way once asked, with the objects lock held as the load holds it. */
static int announce_devices, announce_calls;
#define HID_ENUM "System\\CurrentControlSet\\Enum\\HID\\VID_045E&PID_028E&XI_00\\0000"
#define HID_IFACE "System\\CurrentControlSet\\Control\\DeviceClasses\\{6c53d5fd-6480-440f-b618-476750c5e1a6}\\" \
                  "##?#HID#VID_045E&PID_028E&XI_00#0000#{6c53d5fd-6480-440f-b618-476750c5e1a6}"
void wine_nx_hid_gamepad_announce(void)
{
    static const unsigned short instance[] = u"HID\\VID_045E&PID_028E&XI_00\\0000";
    unsigned short path[256], name[64];
    unsigned int len, one = 1;

    announce_calls++;
    assert(horizon_registry_hives[0] && horizon_registry_hives[1]);
    if (!announce_devices) return;
    assert(pthread_mutex_trylock(&horizon_server_objects_mutex));
    len = wide(path, HID_ENUM);
    assert(wine_nx_registry_create_volatile(2, path, len) == HORIZON_REG_INVALID_PARAMETER);
    assert(!wine_nx_registry_create_volatile(0, path, len));
    assert(!wine_nx_registry_set(0, path, len, name, wide(name, "DeviceDesc"), HORIZON_REG_SZ, instance, sizeof(instance)));
    len = wide(path, HID_IFACE);
    assert(!wine_nx_registry_set(0, path, len, name, wide(name, "DeviceInstance"), HORIZON_REG_SZ, instance, sizeof(instance)));
    len = wide(path, HID_IFACE "\\#");
    assert(!wine_nx_registry_create_volatile(0, path, len));
    len = wide(path, HID_IFACE "\\#\\Control");
    assert(!wine_nx_registry_create_volatile(0, path, len));
    assert(!wine_nx_registry_set(0, path, len, name, wide(name, "Linked"), HORIZON_REG_DWORD, &one, 4));
    /* A key that comes under a volatile one is volatile too. */
    len = wide(path, HID_ENUM "\\Device Parameters");
    assert(!wine_nx_registry_set(0, path, len, name, wide(name, "x"), HORIZON_REG_DWORD, &one, 4));
}
static int key_volatile(const char *path)
{
    unsigned short name[256];
    struct horizon_reg_key *key = open_key(machine_key(), name, wide(name, path));
    int flags;
    assert(key);
    flags = key->flags;
    horizon_reg_release(&horizon_registry, key);
    return (flags & HORIZON_REG_FLAG_VOLATILE) != 0;
}
static int key_present(const char *path)
{
    unsigned short name[256];
    return key_exists(name, wide(name, path));
}
static void read_file(const char *path, char *buffer, size_t size);
static void test_hid_devices(void)
{
    static char text[65536];
    unsigned short path[256], name[64];
    static const unsigned char one[4] = {1, 0, 0, 0};
    char file[512];
    int calls = announce_calls;

    announce_devices = 1;
    pthread_mutex_lock(&horizon_server_objects_mutex);
    reload();
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    assert(announce_calls == calls + 1);
    assert(key_volatile(HID_ENUM) && key_volatile(HID_ENUM "\\Device Parameters"));
    assert(!key_volatile("System\\CurrentControlSet\\Enum\\HID\\VID_045E&PID_028E&XI_00"));
    assert(!key_volatile("System\\CurrentControlSet\\Enum\\HID"));
    assert(!key_volatile(HID_IFACE));
    assert(key_volatile(HID_IFACE "\\#") && key_volatile(HID_IFACE "\\#\\Control"));
    check_value(machine_key(), path, wide(path, HID_IFACE "\\#\\Control"), name, wide(name, "Linked"),
                HORIZON_REG_DWORD, one, 4);
    /* The volatile keys are not saved; the ordinary ones are. */
    horizon_registry_flush();
    snprintf(file, sizeof(file), "%sregistry/system.reg", registry_dir);
    read_file(file, text, sizeof(text));
    assert(strstr(text, "\"DeviceInstance\""));
    assert(!strstr(text, "\"Linked\"") && !strstr(text, "\"DeviceDesc\"") && !strstr(text, "Device Parameters"));
    /* Started without the pad: nothing of it is there. */
    announce_devices = 0;
    reload();
    assert(!key_present(HID_ENUM) && !key_present(HID_IFACE "\\#"));
    assert(key_present(HID_IFACE));
    puts("HID devices: volatile instance and interface keys, ordinary parents, not saved passed");
}
/* windowscodecs' own lists (horizon_wic_registry.h), read where its info.c
 * reads them: the decoders by category, a decoder's pattern, a pixel format's
 * masks. classes.reg, which names the same classes in lower case and is read
 * after them (check_wic_registry.py checks the order), adds to them and wins
 * where both have a value. */
static void test_wic_registry(void)
{
#define WIC_CLSID u"Software\\Classes\\CLSID\\"
#define WIC_DECODERS WIC_CLSID "{7ED96837-96F0-4812-B211-F13C24117ED3}\\Instance\\"
#define WIC_PNG u"{389EA17B-5078-4CDE-B6EF-25C15175C751}"
#define WIC_JPEG u"{9456A480-E88B-43EA-9E73-0B2D9B71B1CA}"
    static const unsigned short png_instance[] = WIC_DECODERS WIC_PNG, jpeg_instance[] = WIC_DECODERS WIC_JPEG;
    static const unsigned short png[] = WIC_CLSID WIC_PNG, png_pattern[] = WIC_CLSID WIC_PNG u"\\Patterns\\0";
    static const unsigned short png_server[] = WIC_CLSID WIC_PNG u"\\InprocServer32";
    static const unsigned short jpeg[] = WIC_CLSID WIC_JPEG, jpeg_pattern[] = WIC_CLSID WIC_JPEG u"\\Patterns\\0";
    static const unsigned short bgra_masks[] = WIC_CLSID u"{6FDDC324-4E03-4BFE-B185-3D77768DC90F}\\ChannelMasks";
    static const unsigned short converter[] =
        WIC_CLSID u"{7835EAE8-BF14-49D1-93CE-533A407B2248}\\Instance\\{1A3F11DC-B514-4B17-8C5F-2154513852F1}";
    static const unsigned short png_formats[] = WIC_CLSID WIC_PNG u"\\Formats\\{6FDDC324-4E03-4BFE-B185-3D77768DC90F}";
    static const unsigned short clsid[] = u"CLSID", friendly[] = u"FriendlyName", pattern[] = u"Pattern";
    static const unsigned short mask[] = u"Mask", length[] = u"Length", alpha[] = u"3";
    static const unsigned short png_id[] = WIC_PNG, jpeg_id[] = WIC_JPEG, png_name[] = u"PNG Decoder";
    static const unsigned short jpeg_name[] = u"JPEG from classes.reg", dll[] = u"windowscodecs.dll";
    static const unsigned char png_magic[] = {0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a}, jpeg_magic[] = {0xff,0xd8};
    static const unsigned char all[8] = {0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff}, eight[4] = {8};
    static const unsigned char alpha_mask[4] = {0,0,0,0xff};
    static const char classes[] =
        "WINE REGISTRY Version 2\n"
        "[Software\\\\Classes\\\\CLSID\\\\{389ea17b-5078-4cde-b6ef-25c15175c751}\\\\InprocServer32]\n"
        "@=\"windowscodecs.dll\"\n\"ThreadingModel\"=\"Both\"\n"
        "[Software\\\\Classes\\\\CLSID\\\\{9456a480-e88b-43ea-9e73-0b2d9b71b1ca}]\n"
        "\"FriendlyName\"=\"JPEG from classes.reg\"\n";
    unsigned int errors = 0;

    check_value(machine_key(), png_instance, sizeof(png_instance) - 2, clsid, sizeof(clsid) - 2,
                HORIZON_REG_SZ, png_id, sizeof(png_id));
    check_value(machine_key(), jpeg_instance, sizeof(jpeg_instance) - 2, clsid, sizeof(clsid) - 2,
                HORIZON_REG_SZ, jpeg_id, sizeof(jpeg_id));
    check_value(machine_key(), png_pattern, sizeof(png_pattern) - 2, pattern, sizeof(pattern) - 2,
                HORIZON_REG_BINARY, png_magic, sizeof(png_magic));
    check_value(machine_key(), png_pattern, sizeof(png_pattern) - 2, mask, sizeof(mask) - 2,
                HORIZON_REG_BINARY, all, sizeof(png_magic));
    check_value(machine_key(), png_pattern, sizeof(png_pattern) - 2, length, sizeof(length) - 2,
                HORIZON_REG_DWORD, eight, 4);
    check_value(machine_key(), jpeg_pattern, sizeof(jpeg_pattern) - 2, pattern, sizeof(pattern) - 2,
                HORIZON_REG_BINARY, jpeg_magic, sizeof(jpeg_magic));
    check_value(machine_key(), bgra_masks, sizeof(bgra_masks) - 2, alpha, sizeof(alpha) - 2,
                HORIZON_REG_BINARY, alpha_mask, sizeof(alpha_mask));
    assert(key_exists(converter, sizeof(converter) - 2) && key_exists(png_formats, sizeof(png_formats) - 2));

    assert(!horizon_reg_load(&horizon_registry, machine_key(), classes, sizeof(classes) - 1, &errors) && !errors);
    check_value(machine_key(), png, sizeof(png) - 2, friendly, sizeof(friendly) - 2,
                HORIZON_REG_SZ, png_name, sizeof(png_name));
    check_value(machine_key(), png_server, sizeof(png_server) - 2, none, 0, HORIZON_REG_SZ, dll, sizeof(dll));
    check_value(machine_key(), jpeg, sizeof(jpeg) - 2, friendly, sizeof(friendly) - 2,
                HORIZON_REG_SZ, jpeg_name, sizeof(jpeg_name));
    check_value(machine_key(), png_pattern, sizeof(png_pattern) - 2, pattern, sizeof(pattern) - 2,
                HORIZON_REG_BINARY, png_magic, sizeof(png_magic));
    puts("WIC registry: decoders by category, PNG and JPEG patterns, pixel format masks; classes.reg adds and wins passed");
#undef WIC_CLSID
#undef WIC_DECODERS
#undef WIC_PNG
#undef WIC_JPEG
}
static void read_file(const char *path, char *buffer, size_t size)
{
    FILE *file = fopen(path, "rb");
    size_t len;
    assert(file);
    len = fread(buffer, 1, size - 1, file);
    buffer[len] = 0;
    fclose(file);
}
/* Keys and values survive a restart in Wine's format, after saves over
 * existing hives and a stop between removing a hive and moving its successor in. */
static void test_save_and_load(void)
{
    static const unsigned short clsid[] = u"Software\\Classes\\CLSID\\{4315d437-5b8c-11d0-bd3b-00a0c911ce86}\\InprocServer32";
    static const unsigned short seed[] = u"Software\\Classes\\CLSID\\{BCDE0395-E52F-467C-8E3D-C4579291692E}\\InprocServer32";
    static const unsigned short odd[] = u"Software\\Wine-NX [\"x\"] \u00e9\\sub";
    static const unsigned short empty[] = u"Software\\Empty", volatile_key[] = u"Software\\Volatile";
    static const unsigned short user_path[] = u"\\Registry\\User\\S-1-5-21-0-0-0-1000", drivers[] = u"Software\\Wine\\Drivers";
    static const unsigned short class[] = u"cls\"\\";
    static const unsigned short dll[] = u"devenum.dll", mmdevapi[] = u"mmdevapi.dll", both[] = u"Both";
    static const unsigned short model[] = u"ThreadingModel", quote_name[] = u"quote\"back\\slash";
    static const unsigned short text[] = u"line\nnext \"q\" \\ \u263aa \u00e9g \u00e9b \x01" u"7 \x01";
    static const unsigned short multi[] = u"a\0b\0", ab[] = u"ab";
    static const unsigned short dword_name[] = u"dword", binary_name[] = u"binary", multi_name[] = u"multi";
    static const unsigned short unterminated_name[] = u"unterminated", odd_name[] = u"odd";
    static const unsigned short test_name[] = u"Test", saved_name[] = u"Saved";
    static const unsigned short memory[] = u"System\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
    static const unsigned short paging_name[] = u"PagingFiles", paging[] = u"C:\\pagefile.sys 27 77";
    static const unsigned short physx[] = u"Software\\NVIDIA Corporation\\PhysX\\Runtimes";
    static const unsigned short core_path[] = u"PhysXCore Path", engine[] = u"C:\\physx\\Engine";
    static const unsigned short custom_engine[] = u"C:\\custom\\Engine";
    unsigned char binary[100], odd_data[3] = {1, 2, 3}, one[4] = {1, 0, 0, 0};
    unsigned int dword = 0x12345678, i;
    struct horizon_reg_key *key, *user;
    /* system.reg holds the seeds too, windowscodecs' lists among them. */
    static char text_file[131072];
    char path[512], tmp[512], user_file[512];

    for (i = 0; i < sizeof(binary); i++) binary[i] = i * 7;
    check_value(machine_key(), physx, sizeof(physx) - 2, core_path, sizeof(core_path) - 2,
                HORIZON_REG_SZ, engine, sizeof(engine));
    {
        /* Mafia II looks for PhysX where AGEIA's installer put it. */
        static const unsigned short ageia[] = u"Software\\AGEIA Technologies";
        check_value(machine_key(), ageia, sizeof(ageia) - 2, core_path, sizeof(core_path) - 2,
                    HORIZON_REG_SZ, engine, sizeof(engine));
    }
    key = open_key(machine_key(), physx, sizeof(physx) - 2);
    assert(!horizon_reg_set_value(&horizon_registry, key, core_path, sizeof(core_path) - 2,
                                  HORIZON_REG_SZ, custom_engine, sizeof(custom_engine)));
    horizon_reg_release(&horizon_registry, key);
    snprintf(path, sizeof(path), "%sregistry/system.reg", registry_dir);
    snprintf(tmp, sizeof(tmp), "%sregistry/system.reg.tmp", registry_dir);
    snprintf(user_file, sizeof(user_file), "%sregistry/user.reg", registry_dir);
    /* main's requests are persisted in one maintenance pass. */
    horizon_registry_flush();
    assert(!access(path, F_OK) && !access(user_file, F_OK) && access(tmp, F_OK));

    key = create_path(clsid, sizeof(clsid) - 2, 0, NULL, 0);
    assert(!horizon_reg_set_value(&horizon_registry, key, none, 0, HORIZON_REG_SZ, dll, sizeof(dll)));
    assert(!horizon_reg_set_value(&horizon_registry, key, model, sizeof(model) - 2, HORIZON_REG_SZ, both, sizeof(both)));
    horizon_reg_release(&horizon_registry, key);
    key = create_path(odd, sizeof(odd) - 2, 0, class, sizeof(class) - 2);
    assert(!horizon_reg_set_value(&horizon_registry, key, quote_name, sizeof(quote_name) - 2, HORIZON_REG_SZ, text, sizeof(text)));
    assert(!horizon_reg_set_value(&horizon_registry, key, dword_name, sizeof(dword_name) - 2, HORIZON_REG_DWORD, &dword, 4));
    assert(!horizon_reg_set_value(&horizon_registry, key, binary_name, sizeof(binary_name) - 2, HORIZON_REG_BINARY, binary, sizeof(binary)));
    assert(!horizon_reg_set_value(&horizon_registry, key, multi_name, sizeof(multi_name) - 2, HORIZON_REG_MULTI_SZ, multi, sizeof(multi)));
    assert(!horizon_reg_set_value(&horizon_registry, key, unterminated_name, sizeof(unterminated_name) - 2, HORIZON_REG_SZ, ab, 4));
    assert(!horizon_reg_set_value(&horizon_registry, key, odd_name, sizeof(odd_name) - 2, HORIZON_REG_EXPAND_SZ, odd_data, 3));
    assert(!horizon_reg_set_value(&horizon_registry, key, none, 0, HORIZON_REG_NONE, none, 0));
    horizon_reg_release(&horizon_registry, key);
    horizon_reg_release(&horizon_registry, create_path(empty, sizeof(empty) - 2, 0, NULL, 0));
    key = create_path(volatile_key, sizeof(volatile_key) - 2, HORIZON_REG_OPTION_VOLATILE, NULL, 0);
    assert(!horizon_reg_set_value(&horizon_registry, key, dword_name, sizeof(dword_name) - 2, HORIZON_REG_DWORD, &dword, 4));
    horizon_reg_release(&horizon_registry, key);

    horizon_registry_flush();  /* persist the batched mutations */
    assert(access(tmp, F_OK) && !access(path, F_OK));
    read_file(path, text_file, sizeof(text_file));
    assert(strstr(text_file, "WINE REGISTRY Version 2\n;; All keys relative to \\\\Machine\n") == text_file);
    assert(strstr(text_file, "\n[Software\\\\Classes\\\\CLSID\\\\{4315d437-5b8c-11d0-bd3b-00a0c911ce86}\\\\InprocServer32] "));
    assert(strstr(text_file, "\n\"quote\\\"back\\\\slash\"=\"line\\nnext \\\"q\\\" \\\\ \\x263aa \\xe9g \\x00e9b \\0017 \\1\"\n"));
    read_file(user_file, text_file, sizeof(text_file));
    assert(strstr(text_file, "WINE REGISTRY Version 2\n;; All keys relative to \\\\User\\\\S-1-5-21-0-0-0-1000\n") == text_file);
    assert(strstr(text_file, "\n[Software\\\\Wine\\\\Drivers] "));

    reload();
    check_value(machine_key(), physx, sizeof(physx) - 2, core_path, sizeof(core_path) - 2,
                HORIZON_REG_SZ, custom_engine, sizeof(custom_engine));
    check_value(machine_key(), seed, sizeof(seed) - 2, none, 0, HORIZON_REG_SZ, mmdevapi, sizeof(mmdevapi));
    /* wine.inf's paging file, which Aspyr's AWL.dll wants a drive in. */
    check_value(machine_key(), memory, sizeof(memory) - 2, paging_name, sizeof(paging_name) - 2, HORIZON_REG_SZ,
                paging, sizeof(paging));
    check_value(machine_key(), seed, sizeof(seed) - 2, saved_name, sizeof(saved_name) - 2, HORIZON_REG_DWORD, one, 4);
    check_value(machine_key(), clsid, sizeof(clsid) - 2, none, 0, HORIZON_REG_SZ, dll, sizeof(dll));
    check_value(machine_key(), clsid, sizeof(clsid) - 2, model, sizeof(model) - 2, HORIZON_REG_SZ, both, sizeof(both));
    check_value(machine_key(), odd, sizeof(odd) - 2, quote_name, sizeof(quote_name) - 2, HORIZON_REG_SZ, text, sizeof(text));
    check_value(machine_key(), odd, sizeof(odd) - 2, dword_name, sizeof(dword_name) - 2, HORIZON_REG_DWORD, &dword, 4);
    check_value(machine_key(), odd, sizeof(odd) - 2, binary_name, sizeof(binary_name) - 2, HORIZON_REG_BINARY, binary, sizeof(binary));
    check_value(machine_key(), odd, sizeof(odd) - 2, multi_name, sizeof(multi_name) - 2, HORIZON_REG_MULTI_SZ, multi, sizeof(multi));
    check_value(machine_key(), odd, sizeof(odd) - 2, unterminated_name, sizeof(unterminated_name) - 2, HORIZON_REG_SZ, ab, 4);
    check_value(machine_key(), odd, sizeof(odd) - 2, odd_name, sizeof(odd_name) - 2, HORIZON_REG_EXPAND_SZ, odd_data, 3);
    check_value(machine_key(), odd, sizeof(odd) - 2, none, 0, HORIZON_REG_NONE, none, 0);
    assert((key = open_key(machine_key(), odd, sizeof(odd) - 2)));
    assert(key->classlen >= sizeof(class) - 2 && !memcmp(key->class, class, sizeof(class) - 2));
    horizon_reg_release(&horizon_registry, key);
    assert(key_exists(empty, sizeof(empty) - 2) && !key_exists(volatile_key, sizeof(volatile_key) - 2));
    assert((user = open_key(NULL, user_path, sizeof(user_path) - 2)));
    check_value(user, drivers, sizeof(drivers) - 2, test_name, sizeof(test_name) - 2, HORIZON_REG_DWORD, one, 4);
    horizon_reg_release(&horizon_registry, user);

    /* stopped after removing system.reg, before moving system.reg.tmp in */
    assert(!rename(path, tmp));
    reload();
    check_value(machine_key(), clsid, sizeof(clsid) - 2, none, 0, HORIZON_REG_SZ, dll, sizeof(dll));
    horizon_registry_changed(machine_key());
    horizon_registry_flush();
    assert(access(tmp, F_OK) && !access(path, F_OK));

    horizon_reg_release(&horizon_registry, horizon_registry.root);
    horizon_registry.root = NULL;
    assert(!unlink(path) && !unlink(user_file));
    snprintf(path, sizeof(path), "%sregistry", registry_dir);
    assert(!rmdir(path) && !rmdir(registry_dir));
}
static struct horizon_reg_key *concurrent_key;
static void mutate_during_write(void)
{
    unsigned int value = 999;
    pthread_mutex_lock(&horizon_server_objects_mutex);
    assert(!horizon_reg_set_value(&horizon_registry, concurrent_key, none, 0,
                                  HORIZON_REG_DWORD, &value, sizeof(value)));
    pthread_mutex_unlock(&horizon_server_objects_mutex);
}
static void test_batching(void)
{
    static const unsigned short path[] = u"Software\\BatchTest";
    struct horizon_reg_key *key;
    unsigned int before[2], i, value;
    unsigned long long generation;
    horizon_registry_flush();
    memcpy(before, hive_writes, sizeof(before));
    key = create_path(path, sizeof(path) - 2, 0, NULL, 0);
    for (value = 0; value < 100; value++)
        assert(!horizon_reg_set_value(&horizon_registry, key, none, 0,
                                     HORIZON_REG_DWORD, &value, sizeof(value)));
    assert(!memcmp(before, hive_writes, sizeof(before)));
    generation = horizon_registry_generation[0];
    value = 99;
    assert(!horizon_reg_set_value(&horizon_registry, key, none, 0, HORIZON_REG_DWORD, &value, sizeof(value)));
    assert(generation == horizon_registry_generation[0]);
    concurrent_key = key;
    during_write = mutate_during_write;
    horizon_registry_flush();
    assert(hive_writes[0] == before[0] + 1 && hive_writes[1] == before[1]);
    assert(horizon_registry_saved[0] != horizon_registry_generation[0]);
    horizon_registry_flush();
    assert(hive_writes[0] == before[0] + 2);
    horizon_registry_flush();
    assert(hive_writes[0] == before[0] + 2);
    /* Empty unchanged values also avoid a save. */
    assert(!horizon_reg_set_value(&horizon_registry, key, none, 0, HORIZON_REG_NONE, NULL, 0));
    generation = horizon_registry_generation[0];
    assert(!horizon_reg_set_value(&horizon_registry, key, none, 0, HORIZON_REG_NONE, NULL, 0));
    assert(generation == horizon_registry_generation[0]);
    fail_write = 1;
    horizon_registry_flush();
    assert(horizon_registry_saved[0] != generation);
    fail_write = 0;
    horizon_registry_flush();
    assert(horizon_registry_saved[0] == generation);
    for (i = 0; i < 2; i++) before[i] = hive_writes[i];
    assert(!horizon_reg_delete(&horizon_registry, key));
    assert(!key->parent);
    horizon_registry_flush();
    assert(hive_writes[0] == before[0] + 1 && hive_writes[1] == before[1]);
    horizon_reg_release(&horizon_registry, key);
    puts("Registry batching: unchanged values, hive-specific delete, retry, concurrent mutation and unlocked I/O passed");
}
static void test_session_key(void)
{
    static const char path[] = "Software\\Valve\\Steam\\ActiveProcess";
    unsigned short wide_path[256], name[32];
    unsigned int length = wide(wide_path, path), name_length = wide(name, "pid"), index;
    uint32_t original = 27, running = 1;
    struct horizon_reg_key *key, *saved;
    char file_path[512], text[65536];
    FILE *file;
    size_t size;

    assert(horizon_registry_make_session_key(NULL) == HORIZON_REG_INVALID_PARAMETER);
    assert(horizon_registry_make_session_key("\\bad") == HORIZON_REG_INVALID_PARAMETER);
    assert(!horizon_registry_make_session_key(path));
    assert(!horizon_reg_open(&horizon_registry, horizon_registry_hives[1], wide_path, length, 0, &key));
    assert(key->flags & HORIZON_REG_FLAG_VOLATILE);
    assert(!horizon_reg_set_value(&horizon_registry, key, name, name_length, HORIZON_REG_DWORD, &running, 4));
    assert(horizon_registry_flush());
    snprintf(file_path, sizeof(file_path), "%s" HORIZON_REGISTRY_SUBDIR "user.reg", registry_dir);
    file = fopen(file_path, "rb"); assert(file);
    size = fread(text, 1, sizeof(text) - 1, file); fclose(file); text[size] = 0;
    assert(!strstr(text, "ActiveProcess"));
    assert(!horizon_reg_delete(&horizon_registry, key));
    horizon_reg_release(&horizon_registry, key);

    saved = horizon_reg_create_ascii(&horizon_registry, horizon_registry_hives[1], path);
    assert(saved);
    assert(!horizon_reg_set_value(&horizon_registry, saved, name, name_length, HORIZON_REG_DWORD, &original, 4));
    assert(!horizon_registry_make_session_key(path));
    assert(!horizon_registry_make_session_key(path));
    assert(!horizon_reg_open(&horizon_registry, horizon_registry_hives[1], wide_path, length, 0, &key));
    assert(key != saved && (key->flags & HORIZON_REG_FLAG_VOLATILE));
    assert(!memcmp(horizon_reg_find_value(key, name, name_length, &index)->data, &original, 4));
    assert(!horizon_reg_set_value(&horizon_registry, key, name, name_length, HORIZON_REG_DWORD, &running, 4));
    assert(horizon_registry_flush());
    file = fopen(file_path, "rb"); assert(file);
    size = fread(text, 1, sizeof(text) - 1, file); fclose(file); text[size] = 0;
    assert(strstr(text, "ActiveProcess") && strstr(text, "\"pid\"=dword:0000001b"));
    assert(!horizon_reg_delete(&horizon_registry, key));
    assert(horizon_registry_flush());
    file = fopen(file_path, "rb"); assert(file);
    size = fread(text, 1, sizeof(text) - 1, file); fclose(file); text[size] = 0;
    assert(strstr(text, "ActiveProcess") && strstr(text, "\"pid\"=dword:0000001b"));
    horizon_reg_release(&horizon_registry, key);
    horizon_reg_release(&horizon_registry, horizon_registry_session_key);
    horizon_reg_release(&horizon_registry, horizon_registry_session_saved->parent);
    horizon_reg_release(&horizon_registry, horizon_registry_session_saved);
    horizon_registry_session_key = horizon_registry_session_saved = NULL;
    puts("Registry session: transient values and existing persisted values preserved");
}

int main(void)
{
    unsigned int key, user, i;
    unsigned short name[256];
    struct horizon_get_key_value_request get = {{REQ_get_key_value,0,sizeof(payload)},0};
    struct horizon_set_key_value_request set = {{REQ_set_key_value,0,0},0,4,0};
    struct horizon_enum_key_request query = {{REQ_enum_key,0,2},0,-1,3};
    struct horizon_set_registry_notification_request notify = {{REQ_set_registry_notification,0,0},0,0,0,4,{0}};
    struct horizon_server_handle_entry *event;
    struct {struct horizon_server_request_header header; unsigned int handle, which;} token = {{REQ_get_token_sid,0,0},0xfffffffa,1};
    snprintf(registry_dir, sizeof(registry_dir), "%s/wine-nx-registry.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    assert(mkdtemp(registry_dir));
    strcat(registry_dir, "/");
    horizon_server_handle_registry_user(&connection,(void *)&token);
    assert(status()==HORIZON_STATUS_BUFFER_TOO_SMALL);
    token.header.reply_size=28; horizon_server_handle_registry_user(&connection,(void *)&token);
    assert(!status() && payload_size==28 && payload[0]==1 && payload[1]==5);
    key = open_path(0,"\\Registry\\Machine\\Software\\Classes\\CLSID\\{BCDE0395-E52F-467C-8E3D-C4579291692E}\\InprocServer32");
    get.hkey=key; horizon_server_handle_registry(&connection,(void *)&get,NULL,0);
    assert(!status() && payload_size==26 && !memcmp(payload,"m\0m\0d\0",6));
    user=open_path(0,"\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Wine\\Drivers");
    get.hkey=user; horizon_server_handle_registry(&connection,(void *)&get,(void *)name,wide(name,"Audio"));
    assert(!status() && payload_size==16 && !memcmp(payload,"n\0x\0",4));
    query.hkey=key; horizon_server_handle_registry(&connection,(void *)&query,NULL,0);
    assert(!status() && payload_size==2 && ((struct horizon_enum_key_reply *)last_reply)->total>2);
    event=horizon_server_create_handle_locked(HORIZON_SERVER_OBJECT_EVENT); event->object->signaled=1;
    notify.hkey=user; notify.event=event->handle;
    horizon_server_handle_registry(&connection,(void *)&notify,NULL,0);
    assert(status()==HORIZON_REG_PENDING && event->object->refs==2 && !event->object->signaled);
    set.hkey=user; set.namelen=wide(name,"Test"); memcpy((char *)name+set.namelen,"\1\0\0\0",4);
    horizon_server_handle_registry(&connection,(void *)&set,(void *)name,set.namelen+4);
    assert(!status() && event->object->refs==1 && event->object->signaled && fast_notified==1 && !fast_depth);
    set.hkey=key; set.namelen=wide(name,"Saved"); memcpy((char *)name+set.namelen,"\1\0\0\0",4);
    horizon_server_handle_registry(&connection,(void *)&set,(void *)name,set.namelen+4);
    assert(!status());
    set.namelen=100; horizon_server_handle_registry(&connection,(void *)&set,(void *)name,4);
    assert(status()==HORIZON_REG_INVALID_PARAMETER);
    assert(!hive_writes[0] && !hive_writes[1]); /* requests did no SD writes */
    assert(horizon_registry_flush_key(0xffffffffu) == HORIZON_STATUS_INVALID_HANDLE);
    fail_write = 1;
    assert(horizon_registry_flush_key(key) == 0xc0000001u);
    fail_write = 0;
    assert(!horizon_registry_flush_key(key));
    test_misses();
    test_fill();
    for(i=0;i<handle_count;i++) horizon_server_free_object(handles[i].object);
    test_batching();
    test_machine_identity();
    test_documents_parsing();
    test_session_key();
    test_vc_runtime();
    test_winrt_class();
    test_hid_devices();
    test_wic_registry();
    test_save_and_load();
    puts("Registry server: protocol layouts, HKCU identity, COM/audio seeds, truncated replies, notifications and saved hives passed");
    return 0;
}
