/* Host test of source/games/gog_script.h, which runtime_gog_registry uses to
 * write the registry values of a GOG game's install script
 * (check_gog_script.py builds it and its mutants). The first script is GOG's
 * own goggame-1202885143.script of Tomb Raider: Anniversary, as Playport's
 * GOGInstallScriptTests.swift holds it; the second the setRegistry steps of
 * Spore's, as Carafe's install_script.rs tests them. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../source/games/gog_script.h"

#define CHECK(x) do { if (!(x)) { fprintf( stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x ); exit( 1 ); } } while (0)

static const char tomb_raider_anniversary[] =
    "{\n"
    "    \"productId\": \"1202885143\",\n"
    "    \"actions\": [\n"
    "        {\n"
    "            \"name\": \"saveFolders\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"savePath\",\n"
    "                \"arguments\": {\n"
    "                    \"savePath\": \"{userdocs}/Eidos/Tomb Raider - Anniversary\",\n"
    "                    \"type\": \"folder\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"name\": \"registryKey\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"setRegistry\",\n"
    "                \"arguments\": {\n"
    "                    \"deleteSubkeys\": true,\n"
    "                    \"root\": \"HKLM\",\n"
    "                    \"subkey\": \"Software\\\\Crystal Dynamics\\\\Tomb Raider: Anniversary\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"name\": \"registryKey0\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"setRegistry\",\n"
    "                \"arguments\": {\n"
    "                    \"deleteSubkeys\": true,\n"
    "                    \"root\": \"HKCU\",\n"
    "                    \"saveGameData\": true,\n"
    "                    \"subkey\": \"Software\\\\Crystal Dynamics\\\\Tomb Raider: Anniversary\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"name\": \"registryKey1\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"setRegistry\",\n"
    "                \"arguments\": {\n"
    "                    \"root\": \"HKLM\",\n"
    "                    \"subkey\": \"Software\\\\Crystal Dynamics\\\\Tomb Raider: Anniversary\",\n"
    "                    \"valueData\": \"{app}\",\n"
    "                    \"valueName\": \"InstallPath\",\n"
    "                    \"valueType\": \"string\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"languages\": [\n"
    "                \"*\"\n"
    "            ],\n"
    "            \"name\": \"registryKey2\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"setRegistry\",\n"
    "                \"arguments\": {\n"
    "                    \"root\": \"HKLM\",\n"
    "                    \"subkey\": \"Software\\\\Crystal Dynamics\\\\Tomb Raider: Anniversary\",\n"
    "                    \"valueData\": \"1\",\n"
    "                    \"valueName\": \"FullInstall\",\n"
    "                    \"valueType\": \"dword\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"languages\": [\n"
    "                \"*\"\n"
    "            ],\n"
    "            \"name\": \"registryKey3\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"setRegistry\",\n"
    "                \"arguments\": {\n"
    "                    \"root\": \"HKLM\",\n"
    "                    \"subkey\": \"Software\\\\Crystal Dynamics\\\\Tomb Raider: Anniversary\",\n"
    "                    \"valueData\": \"256\",\n"
    "                    \"valueName\": \"Version\",\n"
    "                    \"valueType\": \"dword\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"languages\": [\n"
    "                \"*\"\n"
    "            ],\n"
    "            \"name\": \"registryKey4\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"setRegistry\",\n"
    "                \"arguments\": {\n"
    "                    \"root\": \"HKCU\",\n"
    "                    \"subkey\": \"Software\\\\Crystal Dynamics\\\\Tomb Raider: Anniversary\",\n"
    "                    \"valueData\": \"1\",\n"
    "                    \"valueName\": \"ExtendedDialog\",\n"
    "                    \"valueType\": \"dword\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"name\": \"install_sdb\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"installSDB\",\n"
    "                \"arguments\": {\n"
    "                    \"GUID\": \"{dae86ddb-6063-441d-85c3-5bbc2cdf9486}\",\n"
    "                    \"sdbFile\": \"{app}/goggame.sdb\"\n"
    "                }\n"
    "            }\n"
    "        },\n"
    "        {\n"
    "            \"name\": \"regUX\",\n"
    "            \"action\": \"\",\n"
    "            \"install\": {\n"
    "                \"action\": \"Execute\",\n"
    "                \"arguments\": {\n"
    "                    \"conditions\": [\n"
    "                        \"onlyOnce\"\n"
    "                    ],\n"
    "                    \"executable\": \"{supportDir}/add/gameux.cmd\",\n"
    "                    \"runAsAdmin\": true,\n"
    "                    \"workingDir\": \"{supportDir}/add\"\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "    ]\n"
    "}\n";

static const char spore[] =
    "{\"actions\":[\n"
    " {\"install\":{\"action\":\"savePath\",\"arguments\":{\"savePath\":\"{userdocs}/My Spore Creations\"}}},\n"
    " {\"install\":{\"action\":\"setRegistry\",\"arguments\":{\"root\":\"HKEY_LOCAL_MACHINE\",\n"
    "  \"subkey\":\"SOFTWARE\\\\electronic arts\\\\spore\",\"valueData\":\"{app}\\\\Data\",\n"
    "  \"valueName\":\"datadir\",\"valueType\":\"string\"}}},\n"
    " {\"install\":{\"action\":\"setRegistry\",\"arguments\":{\"conditions\":[\"onlyOnce\"],\n"
    "  \"root\":\"HKEY_LOCAL_MACHINE\",\"subkey\":\"SOFTWARE\\\\electronic arts\\\\spore_EP1\",\n"
    "  \"valueData\":\"128448390\",\"valueName\":\"PackID\",\"valueType\":\"dword\"}}},\n"
    " {\"install\":{\"action\":\"setRegistry\",\"arguments\":{\"root\":\"HKEY_LOCAL_MACHINE\",\n"
    "  \"subkey\":\"SOFTWARE\\\\electronic arts\\\\ea games\\\\spore(tm)\"}}}\n"
    "],\"productId\":\"1948823323\"}";

#define APP  "C:\\Games\\Tomb Raider Anniversary"
#define USER "C:\\users\\steamuser"
#define TRA  "Software\\Crystal Dynamics\\Tomb Raider: Anniversary"

struct seen
{
    int count, kinds[16];
    struct gog_entry entries[16];
    char why[16][160], names[16][64];
    const char *locale, *product;
};

static void collect( const struct gog_step *step, void *context )
{
    struct seen *seen = context;
    int i = seen->count++;

    CHECK( i < 16 );
    snprintf( seen->names[i], sizeof(seen->names[i]), "%s", step->name );
    seen->kinds[i] = gog_step_entry( step, seen->locale, APP, seen->product, USER, &seen->entries[i], seen->why[i],
                                     sizeof(seen->why[i]) );
}

static int parse( const char *text, struct seen *seen, const char *locale )
{
    char product[64];
    int n;

    memset( seen, 0, sizeof(*seen) );
    seen->locale = locale;
    if ((n = gog_script_parse( text, strlen( text ), product, sizeof(product), NULL, NULL )) < 0) return n;
    seen->product = strdup( product );
    CHECK( gog_script_parse( text, strlen( text ), product, sizeof(product), collect, seen ) == n );
    CHECK( n == seen->count );
    return n;
}

/* One setRegistry step with these arguments and, before install, these
 * attributes of its action. */
static int one( const char *arguments, const char *attributes, const char *locale, struct gog_entry *entry,
                char *why )
{
    static char text[4096];
    struct seen seen;

    snprintf( text, sizeof(text), "{\"productId\":\"1948823323\",\"actions\":[{\"name\":\"r\",%s\"install\":"
              "{\"action\":\"setRegistry\",\"arguments\":{%s}}}]}", attributes, arguments );
    CHECK( parse( text, &seen, locale ) == 1 );
    *entry = seen.entries[0];
    strcpy( why, seen.why[0] );
    return seen.kinds[0];
}

static void value( const struct gog_entry *e, const char *path, const char *shown, const char *name, uint32_t type,
                   const char *text, uint64_t number )
{
    if (strcmp( e->path, path ) || strcmp( e->shown, shown ) || strcmp( e->name, name ) || e->type != type ||
        (text && strcmp( e->text, text )) || (!text && e->number != number) || !e->has_name)
    {
        fprintf( stderr, "got %s | %s | %s | %u | %s | %llu\n", e->path, e->shown, e->name, e->type, e->text,
                 (unsigned long long)e->number );
        exit( 1 );
    }
}

static void test_tomb_raider_anniversary( void )
{
    struct seen seen;
    int i;

    CHECK( parse( tomb_raider_anniversary, &seen, "en-US" ) == 9 );
    CHECK( !strcmp( seen.product, "1202885143" ) );
    CHECK( seen.kinds[0] == GOG_STEP_OTHER && seen.kinds[7] == GOG_STEP_OTHER && seen.kinds[8] == GOG_STEP_OTHER );
    CHECK( seen.kinds[1] == GOG_STEP_KEY && !strcmp( seen.entries[1].path, "\\Registry\\Machine\\" TRA ) );
    CHECK( !strcmp( seen.entries[1].shown, "HKLM\\" TRA ) );
    CHECK( seen.kinds[2] == GOG_STEP_KEY && !strcmp( seen.entries[2].path, GOG_USER_KEY "\\" TRA ) );
    CHECK( !strcmp( seen.entries[2].shown, "HKCU\\" TRA ) );
    for (i = 3; i < 7; i++) CHECK( seen.kinds[i] == GOG_STEP_VALUE );
    value( &seen.entries[3], "\\Registry\\Machine\\" TRA, "HKLM\\" TRA, "InstallPath", GOG_REG_SZ, APP, 0 );
    value( &seen.entries[4], "\\Registry\\Machine\\" TRA, "HKLM\\" TRA, "FullInstall", GOG_REG_DWORD, NULL, 1 );
    value( &seen.entries[5], "\\Registry\\Machine\\" TRA, "HKLM\\" TRA, "Version", GOG_REG_DWORD, NULL, 256 );
    value( &seen.entries[6], GOG_USER_KEY "\\" TRA, "HKCU\\" TRA, "ExtendedDialog", GOG_REG_DWORD, NULL, 1 );
    /* Its languages are "*": any console's. */
    CHECK( parse( tomb_raider_anniversary, &seen, "ru-RU" ) == 9 && seen.kinds[4] == GOG_STEP_VALUE );
    CHECK( parse( tomb_raider_anniversary, &seen, NULL ) == 9 && seen.kinds[6] == GOG_STEP_VALUE );
}

static void test_spore( void )
{
    struct seen seen;

    CHECK( parse( spore, &seen, "en-US" ) == 4 );
    CHECK( !strcmp( seen.product, "1948823323" ) );  /* after the actions */
    CHECK( seen.kinds[0] == GOG_STEP_OTHER );
    value( &seen.entries[1], "\\Registry\\Machine\\SOFTWARE\\electronic arts\\spore",
           "HKLM\\SOFTWARE\\electronic arts\\spore", "datadir", GOG_REG_SZ, APP "\\Data", 0 );
    value( &seen.entries[2], "\\Registry\\Machine\\SOFTWARE\\electronic arts\\spore_EP1",
           "HKLM\\SOFTWARE\\electronic arts\\spore_EP1", "PackID", GOG_REG_DWORD, NULL, 128448390 );
    CHECK( seen.kinds[3] == GOG_STEP_KEY );
    CHECK( !strcmp( seen.entries[3].path, "\\Registry\\Machine\\SOFTWARE\\electronic arts\\ea games\\spore(tm)" ) );
}

static void test_values( void )
{
    struct gog_entry e;
    char why[160];

    /* Placeholders in any case, the product's id, the user's folders. */
    CHECK( one( "\"root\":\"HKCU\",\"subkey\":\"Software\\\\GOG.com\\\\Games\\\\{productId}\",\"valueName\":\"saves\","
                "\"valueData\":\"{userDocs}/Game\",\"valueType\":\"string\"", "", "en", &e, why ) == GOG_STEP_VALUE );
    value( &e, GOG_USER_KEY "\\Software\\GOG.com\\Games\\1948823323", "HKCU\\Software\\GOG.com\\Games\\1948823323",
           "saves", GOG_REG_SZ, USER "\\Documents\\Game", 0 );
    CHECK( one( "\"root\":\"HKCU\",\"subkey\":\"Software\\\\G\",\"valueName\":\"a\",\"valueData\":\"{USERAPPDATA}\"",
                "", "en", &e, why ) == GOG_STEP_VALUE && !strcmp( e.text, USER "\\AppData\\Roaming" ) );
    CHECK( one( "\"root\":\"HKCU\",\"subkey\":\"Software\\\\G\",\"valueName\":\"a\",\"valueData\":\"{localAppData}/x\"",
                "", "en", &e, why ) == GOG_STEP_VALUE && !strcmp( e.text, USER "\\AppData\\Local\\x" ) );
    /* Slashes of a path become backslashes, in a key always. */
    CHECK( one( "\"root\":\"HKEY_CURRENT_USER\",\"subkey\":\"Software/A/B\",\"valueName\":\"P\","
                "\"valueData\":\"{app}/bin/x.exe\"", "", "en", &e, why ) == GOG_STEP_VALUE );
    value( &e, GOG_USER_KEY "\\Software\\A\\B", "HKCU\\Software\\A\\B", "P", GOG_REG_SZ, APP "\\bin\\x.exe", 0 );
    /* ...but a text with no placeholder is the script's own, and so is a class id. */
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"url\",\"valueData\":\"http://a/b\"",
                "", "en", &e, why ) == GOG_STEP_VALUE && !strcmp( e.text, "http://a/b" ) );
    CHECK( one( "\"root\":\"HKCR\",\"subkey\":\"CLSID\\\\{dae86ddb-6063-441d-85c3-5bbc2cdf9486}\",\"valueName\":\"\","
                "\"valueData\":\"{app}\\\\x.dll\"", "", "en", &e, why ) == GOG_STEP_VALUE );
    value( &e, "\\Registry\\Machine\\Software\\Classes\\CLSID\\{dae86ddb-6063-441d-85c3-5bbc2cdf9486}",
           "HKCR\\CLSID\\{dae86ddb-6063-441d-85c3-5bbc2cdf9486}", "", GOG_REG_SZ, APP "\\x.dll", 0 );
    /* The registry server has one view: Wow6432Node is Software. */
    CHECK( one( "\"root\":\"HKEY_LOCAL_MACHINE\",\"subkey\":\"SOFTWARE\\\\Wow6432Node\\\\Studio\\\\Game\","
                "\"valueName\":\"Path\",\"valueData\":\"{app}\"", "", "en", &e, why ) == GOG_STEP_VALUE );
    value( &e, "\\Registry\\Machine\\Software\\Studio\\Game", "HKLM\\Software\\Studio\\Game", "Path", GOG_REG_SZ,
           APP, 0 );
    /* A root with the start of the key. */
    CHECK( one( "\"root\":\"HKEY_LOCAL_MACHINE\\\\SOFTWARE\",\"subkey\":\"\\\\Studio\\\\\",\"valueName\":\"v\","
                "\"valueData\":\"a\"", "", "en", &e, why ) == GOG_STEP_VALUE );
    value( &e, "\\Registry\\Machine\\SOFTWARE\\Studio", "HKLM\\SOFTWARE\\Studio", "v", GOG_REG_SZ, "a", 0 );
    /* Numbers and types. */
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"0x10\","
                "\"valueType\":\"REG_DWORD\"", "", "en", &e, why ) == GOG_STEP_VALUE && e.number == 16 );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":7,"
                "\"valueType\":\"dword\"", "", "en", &e, why ) == GOG_STEP_VALUE && e.number == 7 );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"4294967295\","
                "\"valueType\":\"dword\"", "", "en", &e, why ) == GOG_STEP_VALUE && e.number == 0xffffffffu );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"\","
                "\"valueType\":\"dword\"", "", "en", &e, why ) == GOG_STEP_VALUE && e.number == 0 );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"q\",\"valueData\":\"4294967296\","
                "\"valueType\":\"qword\"", "", "en", &e, why ) == GOG_STEP_VALUE && e.type == GOG_REG_QWORD &&
           e.number == 4294967296ull );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"x\",\"valueData\":\"%windir%\","
                "\"valueType\":\"expandString\"", "", "en", &e, why ) == GOG_STEP_VALUE &&
           e.type == GOG_REG_EXPAND_SZ && !strcmp( e.text, "%windir%" ) );
    /* JSON's escapes, UTF-8 out. */
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\Caf\\u00e9\",\"valueName\":\"t\\\"q\","
                "\"valueData\":\"\\ud83d\\ude00\\t\"", "", "en", &e, why ) == GOG_STEP_VALUE );
    value( &e, "\\Registry\\Machine\\Software\\Caf\xc3\xa9", "HKLM\\Software\\Caf\xc3\xa9", "t\"q", GOG_REG_SZ,
           "\xf0\x9f\x98\x80\t", 0 );
}

static void test_left_out( void )
{
    static const char *const arguments[] =
    {
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"x\",\"valueType\":\"dword\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"4294967296\",\"valueType\":\"dword\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"-1\",\"valueType\":\"dword\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"1\",\"valueType\":\"multiString\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"AQI=\",\"valueType\":\"binary\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"{supportDir}\\\\x\"",
        "\"root\":\"HKEY_USERS\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"1\"",
        "\"root\":\"HKLM\",\"subkey\":\"\",\"valueName\":\"n\",\"valueData\":\"1\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\\\\\G\",\"valueName\":\"n\",\"valueData\":\"1\"",
        "\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"1\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":[1,2]",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":true,\"valueData\":\"1\"",
        "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"1\",\"valueType\":{}",
    };
    struct gog_entry e;
    char why[160];
    size_t i;

    for (i = 0; i < sizeof(arguments) / sizeof(arguments[0]); i++)
        if (one( arguments[i], "", "en", &e, why ) != GOG_STEP_SKIP || !why[0])
        {
            fprintf( stderr, "not left out: %s\n", arguments[i] );
            exit( 1 );
        }
    CHECK( one( arguments[5], "", "en", &e, why ) == GOG_STEP_SKIP && strstr( why, "{supportDir}" ) );
    /* A brace that is no placeholder is text. */
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"n\",\"valueData\":\"{app\"", "", "en",
                &e, why ) == GOG_STEP_VALUE && !strcmp( e.text, "{app" ) );
    /* Languages and bitness. */
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"S\\\\G\",\"valueName\":\"L\",\"valueData\":\"russian\"",
                "\"languages\":[\"ru-RU\"],", "en-US", &e, why ) == GOG_STEP_SKIP && strstr( why, "ru-RU" ) );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"S\\\\G\",\"valueName\":\"L\",\"valueData\":\"russian\"",
                "\"languages\":[\"de-DE\",\"ru-RU\"],", "ru_RU", &e, why ) == GOG_STEP_VALUE );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"S\\\\G\",\"valueName\":\"L\",\"valueData\":\"english\"",
                "\"languages\":[\"en-US\"],", NULL, &e, why ) == GOG_STEP_VALUE );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"S\\\\G\",\"valueName\":\"L\",\"valueData\":\"english\"",
                "\"languages\":[\"es-ES\"],", "en-US", &e, why ) == GOG_STEP_SKIP );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"S\\\\G\",\"valueName\":\"v\",\"valueData\":\"a\"",
                "\"osBitness\":[\"32\"],", "en", &e, why ) == GOG_STEP_SKIP );
    CHECK( one( "\"root\":\"HKLM\",\"subkey\":\"S\\\\G\",\"valueName\":\"v\",\"valueData\":\"a\"",
                "\"osBitness\":[\"32\",\"64\"],", "en", &e, why ) == GOG_STEP_VALUE );
}

static void test_not_scripts( void )
{
    static const char *const texts[] =
    {
        "[]", "{\"productId\":\"1\"}", "{\"actions\":{}}", "", "{\"actions\":[", "{\"actions\":[]} x",
        "{\"actions\":[{\"install\":{\"action\":\"setRegistry\",}}]}", "{\"actions\":[{\"name\":\"\\ud800\"}]}",
        "{\"actions\":[{\"name\":\"a\nb\"}]}", "{\"actions\":[],}", "{'actions':[]}", "{\"actions\":[01x]}",
    };
    char product[64], deep[512];
    struct seen seen;
    size_t i;

    for (i = 0; i < sizeof(texts) / sizeof(texts[0]); i++)
        if (gog_script_parse( texts[i], strlen( texts[i] ), product, sizeof(product), NULL, NULL ) >= 0)
        {
            fprintf( stderr, "taken for a script: %s\n", texts[i] );
            exit( 1 );
        }
    /* Too deep to read past, not a crash. */
    strcpy( deep, "{\"actions\":[{\"x\":" );
    for (i = 0; i < 100; i++) strcat( deep, "[" );
    CHECK( gog_script_parse( deep, strlen( deep ), product, sizeof(product), NULL, NULL ) < 0 );
    /* A byte-order mark, a number for a product id, actions that are no objects. */
    CHECK( gog_script_parse( "\xef\xbb\xbf{\"productId\":7,\"actions\":[1,\"a\",null]}", 41, product, sizeof(product),
                             NULL, NULL ) == 0 && !strcmp( product, "7" ) );
    CHECK( parse( "{\"actions\":[{\"name\":\"no install\"},{\"install\":{\"action\":\"setRegistry\",\"arguments\":"
                  "{\"root\":\"HKLM\",\"subkey\":\"Software\\\\G\",\"valueName\":\"m\",\"valueData\":7,"
                  "\"valueType\":\"dword\",\"extra\":{\"a\":[true,false,null,-1.5e3]}}}}]}", &seen, "en" ) == 2 );
    CHECK( seen.kinds[0] == GOG_STEP_OTHER && seen.kinds[1] == GOG_STEP_VALUE && seen.entries[1].number == 7 );
    /* {productId} without one in the script is not known. */
    CHECK( parse( "{\"actions\":[{\"install\":{\"action\":\"setRegistry\",\"arguments\":{\"root\":\"HKLM\","
                  "\"subkey\":\"Software\\\\{productId}\"}}}]}", &seen, "en" ) == 1 && seen.kinds[0] == GOG_STEP_SKIP );
}

static void test_files( void )
{
    char dir[512] = "/tmp/gogXXXXXX", path[768], names[GOG_SCRIPT_MAX_FILES][GOG_SCRIPT_NAME];
    static const char *const files[] =
        { "goggame-2.script", "GOGGAME-1.SCRIPT", "goggame-1.info", "goggame-.script", "game.script", "goggame-3.script.bak" };
    const char *tmp = getenv( "TMPDIR" );
    size_t i;
    FILE *f;

    CHECK( gog_script_file_name( "goggame-1202885143.script" ) && gog_script_file_name( "GOGGAME-7.SCRIPT" ) );
    CHECK( !gog_script_file_name( "goggame-1202885143.info" ) && !gog_script_file_name( "goggame-.script" ) &&
           !gog_script_file_name( "game.script" ) );
    if (tmp) snprintf( dir, sizeof(dir), "%s/gogXXXXXX", tmp );
    CHECK( mkdtemp( dir ) );
    for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
    {
        snprintf( path, sizeof(path), "%s/%s", dir, files[i] );
        CHECK( (f = fopen( path, "w" )) );
        fclose( f );
    }
    CHECK( gog_script_find( dir, names, GOG_SCRIPT_MAX_FILES ) == 2 );
    CHECK( !strcmp( names[0], "GOGGAME-1.SCRIPT" ) && !strcmp( names[1], "goggame-2.script" ) );
    CHECK( gog_script_find( "/nonexistent-gog", names, GOG_SCRIPT_MAX_FILES ) == 0 );
}

int main( void )
{
    test_tomb_raider_anniversary();
    test_spore();
    test_values();
    test_left_out();
    test_not_scripts();
    test_files();
    printf( "gog_script: Tomb Raider: Anniversary's and Spore's scripts, values, steps left out, not scripts, "
            "files\n" );
    return 0;
}
