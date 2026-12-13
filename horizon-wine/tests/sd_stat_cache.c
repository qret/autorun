/* Host test for the SD card stat cache (source/sd_stat_cache.h). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../source/sd_stat_cache.h"

static struct stat file_of_size( long long size )
{
    struct stat st;

    memset( &st, 0, sizeof(st) );
    st.st_mode = S_IFREG;
    st.st_size = (off_t)size;
    return st;
}

/* F.E.A.R. asking for PunkBuster, the way Wine looks it up. */
static void test_missing_files_asked_again(void)
{
    static struct sd_stat_cache cache;
    static const char *const lookup[] =
    {
        "sdmc:/switch/wine/drive_c/users",
        "sdmc:/switch/wine/drive_c/users/Public",
        "sdmc:/switch/wine/drive_c/users/Public/Documents",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR/pb",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR/pb/pbcl.dll",
        "sdmc:/switch/wine/drive_c/users/Public/Documents/Monolith Productions/FEAR/pb/pbclnew.dll",
    };
    unsigned int round, i, asked = 0;
    struct stat st, dir;
    int error;

    memset( &dir, 0, sizeof(dir) );
    dir.st_mode = S_IFDIR;
    for (round = 0; round < 1000; round++)
    {
        for (i = 0; i < sizeof(lookup) / sizeof(lookup[0]); i++)
        {
            if (sd_stat_lookup( &cache, lookup[i], &st, &error ))
            {
                /* The last two are not there; the rest are directories. */
                assert( i >= 6 ? error == ENOENT : !error && S_ISDIR( st.st_mode ) );
                continue;
            }
            asked++;
            if (i >= 6) sd_stat_store( &cache, lookup[i], NULL, ENOENT );
            else sd_stat_store( &cache, lookup[i], &dir, 0 );
        }
    }
    assert( asked == sizeof(lookup) / sizeof(lookup[0]) );
    printf( "PunkBuster lookups: the card asked %u times instead of %u\n", asked,
            1000 * (unsigned int)(sizeof(lookup) / sizeof(lookup[0])) );
    sd_stat_forget_all( &cache );
}

/* The same path however it is written. */
static void test_path_spellings(void)
{
    static struct sd_stat_cache cache;
    struct stat st = file_of_size( 10 ), got;
    int error;

    sd_stat_store( &cache, "sdmc:/switch/wine/Save.SAV", &st, 0 );
    assert( sd_stat_lookup( &cache, "/switch//wine/save.sav", &got, &error ) && !error && got.st_size == 10 );
    assert( sd_stat_lookup( &cache, "sdmc:/SWITCH/wine/save.sav/", &got, &error ) && got.st_size == 10 );
    assert( !sd_stat_lookup( &cache, "sdmc:/switch/wine/save.sa", &got, &error ) );
    /* A relative path is never kept. */
    sd_stat_store( &cache, "wine/save.sav", &st, 0 );
    assert( !sd_stat_lookup( &cache, "wine/save.sav", &got, &error ) );
    sd_stat_forget_all( &cache );
}

/* Creating, writing or deleting a path takes it out; other failures are not kept. */
static void test_forget(void)
{
    static struct sd_stat_cache cache;
    struct stat st = file_of_size( 4 ), got;
    int error;

    sd_stat_store( &cache, "/a/new.sav", NULL, ENOENT );
    sd_stat_store( &cache, "/a/old.sav", &st, 0 );
    sd_stat_forget( &cache, "sdmc:/A/NEW.sav" );
    assert( !sd_stat_lookup( &cache, "/a/new.sav", &got, &error ) );
    assert( sd_stat_lookup( &cache, "/a/old.sav", &got, &error ) );
    sd_stat_forget_all( &cache );
    assert( !sd_stat_lookup( &cache, "/a/old.sav", &got, &error ) );
    sd_stat_store( &cache, "/a/busy", NULL, EIO );
    assert( !sd_stat_lookup( &cache, "/a/busy", &got, &error ) );
    /* A later answer replaces an earlier one. */
    sd_stat_store( &cache, "/a/grow", &st, 0 );
    st.st_size = 8;
    sd_stat_store( &cache, "/a/grow", &st, 0 );
    assert( sd_stat_lookup( &cache, "/a/grow", &got, &error ) && got.st_size == 8 );
    sd_stat_forget_all( &cache );
}

/* More paths than slots: the ones asked for least recently make room, and
 * whatever is kept is what the card said for that path. */
static void test_many_paths(void)
{
    static struct sd_stat_cache cache;
    unsigned int i, kept = 0;
    char path[64];
    struct stat st, got;
    int error;

    for (i = 0; i < 5000; i++)
    {
        snprintf( path, sizeof(path), "/games/file%u", i );
        st = file_of_size( i );
        sd_stat_store( &cache, path, &st, 0 );
        /* One path asked for all the time stays. */
        assert( sd_stat_lookup( &cache, "/games/file0", &got, &error ) && got.st_size == 0 );
    }
    for (i = 0; i < 5000; i++)
    {
        snprintf( path, sizeof(path), "/games/file%u", i );
        if (!sd_stat_lookup( &cache, path, &got, &error )) continue;
        assert( got.st_size == (off_t)i );
        kept++;
    }
    assert( kept > 0 && kept <= SD_STAT_SLOTS );
    sd_stat_forget_all( &cache );
}

/* Wine's reparse point lookup of a missing file, never a question for the card. */
static void test_impossible_names(void)
{
    static struct sd_stat_cache cache;
    struct stat got;
    int error = 0;

    assert( sd_stat_lookup( &cache, "sdmc:/switch/wine/drive_c/FEAR/pb/pbcl.dll?", &got, &error ) && error == ENOENT );
    assert( sd_stat_lookup( &cache, "/a/b*c", &got, &error ) && error == ENOENT );
    assert( !sd_stat_lookup( &cache, "sdmc:/switch/wine/drive_c/FEAR/pb/pbcl.dll", &got, &error ) );
    sd_stat_forget_all( &cache );
}

static unsigned int *hashes_of( const char *const *names, unsigned int count )
{
    unsigned int *hashes = malloc( count * sizeof(*hashes) ), i;

    for (i = 0; i < count; i++) hashes[i] = sd_dir_name_hash( names[i] );
    return hashes;
}

/* A directory listed after SD_DIR_LIST_AFTER names missed in it, and what its
 * listing answers. */
static void test_dir_listing(void)
{
    static struct sd_stat_cache cache;
    static const char *const names[] = { "body.gon", "Mod.txt", "zzz", "data" };
    char dir[SD_DIR_PATH_MAX];
    unsigned int token, i;

    for (i = 1; i < SD_DIR_LIST_AFTER; i++) assert( !sd_dir_missed( &cache, "sdmc:/g/data/x.patch", dir ) );
    assert( (token = sd_dir_missed( &cache, "/g/DATA/y.patch", dir )) && !strcmp( dir, "/g/DATA" ) );
    /* Not twice while it is listed, and nothing answered yet. */
    assert( !sd_dir_missed( &cache, "/g/data/z.patch", dir ) );
    assert( !sd_dir_absent( &cache, "/g/data/z.patch" ) );
    sd_dir_listed( &cache, "sdmc:/g/data", token, hashes_of( names, 4 ), 4, 0 );
    assert( sd_dir_absent( &cache, "/g/data/z.patch" ) && sd_dir_absent( &cache, "sdmc:/G/Data/body.gon.patch" ) );
    assert( cache.dir_hits == 2 );
    /* There, in any ASCII case: asked. */
    assert( !sd_dir_absent( &cache, "/g/data/BODY.GON" ) && !sd_dir_absent( &cache, "/g/data/mod.TXT" ) );
    /* Other letters, a dot or a space at the end, another directory, a relative path: asked. */
    assert( !sd_dir_absent( &cache, "/g/data/Ã¤.patch" ) );
    assert( !sd_dir_absent( &cache, "/g/data/zzz." ) && !sd_dir_absent( &cache, "/g/data/q " ) );
    assert( !sd_dir_absent( &cache, "/g/other/z.patch" ) && !sd_dir_absent( &cache, "g/data/z.patch" ) );
    assert( !sd_dir_absent( &cache, "/g/data/" ) && !sd_dir_absent( &cache, "/g/data/sub/z.patch" ) );
    /* A listed directory is not listed again. */
    for (i = 0; i < 10; i++) assert( !sd_dir_missed( &cache, "/g/data/w.patch", dir ) );
    /* A name made there forgets it; a name made elsewhere does not. */
    sd_dir_forget( &cache, "/g/other/new" );
    assert( sd_dir_absent( &cache, "/g/data/z.patch" ) );
    sd_dir_forget( &cache, "sdmc:/G/DATA/z.patch" );
    assert( !sd_dir_absent( &cache, "/g/data/z.patch" ) );
    sd_stat_forget_all( &cache );
}

/* A listing that a name made meanwhile overtook is not kept, even when the
 * directory is being listed again; a failed one is tried again later, and one
 * too long never. */
static void test_dir_listing_overtaken(void)
{
    static struct sd_stat_cache cache;
    static const char *const old_names[] = { "a" }, *const new_names[] = { "a", "late" };
    char dir[SD_DIR_PATH_MAX];
    unsigned int first, second, i;

    for (i = 1; i < SD_DIR_LIST_AFTER; i++) sd_dir_missed( &cache, "/d/m1", dir );
    assert( (first = sd_dir_missed( &cache, "/d/m2", dir )) );
    sd_dir_forget( &cache, "/d/late" );
    for (i = 1; i < SD_DIR_LIST_AFTER; i++) assert( !sd_dir_missed( &cache, "/d/m3", dir ) );
    assert( (second = sd_dir_missed( &cache, "/d/m4", dir )) && second != first );
    sd_dir_listed( &cache, "/d", second, hashes_of( new_names, 2 ), 2, 0 );
    sd_dir_listed( &cache, "/d", first, hashes_of( old_names, 1 ), 1, 0 );
    assert( !sd_dir_absent( &cache, "/d/late" ) && sd_dir_absent( &cache, "/d/m1" ) );
    sd_stat_forget_all( &cache );
    assert( !sd_dir_absent( &cache, "/d/m1" ) );

    /* Failed: tried again after as many misses. */
    for (i = 1; i < SD_DIR_LIST_AFTER; i++) sd_dir_missed( &cache, "/d/m1", dir );
    assert( (first = sd_dir_missed( &cache, "/d/m2", dir )) );
    sd_dir_listed( &cache, "/d", first, NULL, 0, 0 );
    for (i = 1; i < SD_DIR_LIST_AFTER; i++) assert( !sd_dir_missed( &cache, "/d/m1", dir ) );
    assert( sd_dir_missed( &cache, "/d/m2", dir ) );
    sd_stat_forget_all( &cache );
    /* Too long: never again. */
    for (i = 1; i < SD_DIR_LIST_AFTER; i++) sd_dir_missed( &cache, "/d/m1", dir );
    assert( (first = sd_dir_missed( &cache, "/d/m2", dir )) );
    sd_dir_listed( &cache, "/d", first, NULL, 0, 1 );
    for (i = 0; i < 10 * SD_DIR_LIST_AFTER; i++) assert( !sd_dir_missed( &cache, "/d/m1", dir ) );
    sd_stat_forget_all( &cache );
}

/* More directories than slots: one being listed keeps its slot. */
static void test_dir_slots(void)
{
    static struct sd_stat_cache cache;
    char dir[SD_DIR_PATH_MAX], path[64];
    unsigned int token, i, j;

    for (i = 1; i < SD_DIR_LIST_AFTER; i++) sd_dir_missed( &cache, "/busy/x", dir );
    assert( (token = sd_dir_missed( &cache, "/busy/y", dir )) );
    for (i = 0; i < 4 * SD_DIR_SLOTS; i++)
    {
        snprintf( path, sizeof(path), "/dir%u/x", i );
        for (j = 0; j < SD_DIR_LIST_AFTER; j++) sd_dir_missed( &cache, path, dir );
    }
    sd_dir_listed( &cache, "/busy", token, hashes_of( (const char *const[]){ "kept" }, 1 ), 1, 0 );
    assert( sd_dir_absent( &cache, "/busy/x" ) && !sd_dir_absent( &cache, "/busy/kept" ) );
    sd_stat_forget_all( &cache );
}

/* A directory the card said is not there: every plain name in it is not there
 * and it is not listed again, until it or a name in it is made. A listing
 * overtaken by a name made is not kept as not there; one dropped for another
 * directory's place is counted. */
static void test_dir_not_there(void)
{
    static struct sd_stat_cache cache;
    char dir[SD_DIR_PATH_MAX], path[64];
    unsigned int token, second, i, j;

    for (i = 1; i < SD_DIR_LIST_AFTER; i++) assert( !sd_dir_missed( &cache, "/g/mods/a", dir ) );
    assert( (token = sd_dir_missed( &cache, "/g/mods/b", dir )) && !strcmp( dir, "/g/mods" ) );
    sd_dir_listed_absent( &cache, dir, token );
    assert( cache.absent_lists == 1 );
    assert( sd_dir_absent( &cache, "/g/mods/anything" ) && sd_dir_absent( &cache, "sdmc:/G/MODS/x.patch" ) );
    assert( !sd_dir_absent( &cache, "/g/mods/zzz." ) && !sd_dir_absent( &cache, "/g/mods/sub/x" ) );
    for (i = 0; i < 10 * SD_DIR_LIST_AFTER; i++) assert( !sd_dir_missed( &cache, "/g/mods/c", dir ) );
    /* A name made beside it, in /g: kept. The directory itself made: gone. */
    sd_dir_forget( &cache, "/g/other" );
    assert( sd_dir_absent( &cache, "/g/mods/anything" ) );
    sd_dir_forget( &cache, "sdmc:/G/Mods" );
    assert( !sd_dir_absent( &cache, "/g/mods/anything" ) );
    /* Made while it was listed: the first listing, which did not find it,
     * comes back after the second, which did. */
    for (i = 1; i < SD_DIR_LIST_AFTER; i++) sd_dir_missed( &cache, "/g/mods/a", dir );
    assert( (token = sd_dir_missed( &cache, "/g/mods/b", dir )) );
    sd_dir_forget( &cache, "/g/mods/late" );
    for (i = 1; i < SD_DIR_LIST_AFTER; i++) sd_dir_missed( &cache, "/g/mods/a", dir );
    assert( (second = sd_dir_missed( &cache, "/g/mods/b", dir )) && second != token );
    sd_dir_listed( &cache, "/g/mods", second, hashes_of( (const char *const[]){ "late" }, 1 ), 1, 0 );
    sd_dir_listed_absent( &cache, "/g/mods", token );
    assert( !sd_dir_absent( &cache, "/g/mods/late" ) && sd_dir_absent( &cache, "/g/mods/x" ) );
    assert( cache.absent_lists == 1 );
    sd_dir_forget( &cache, "/g/mods/again" );
    /* Dropped for other directories: counted once, as it held something. */
    for (i = 1; i < SD_DIR_LIST_AFTER; i++) sd_dir_missed( &cache, "/g/mods/a", dir );
    assert( (token = sd_dir_missed( &cache, "/g/mods/b", dir )) );
    sd_dir_listed_absent( &cache, "/g/mods", token );
    assert( cache.absent_lists == 2 && !cache.evicted );
    for (i = 0; i < SD_DIR_SLOTS; i++)
    {
        snprintf( path, sizeof(path), "/dir%u/x", i );
        for (j = 0; j < SD_DIR_LIST_AFTER - 1; j++) sd_dir_missed( &cache, path, dir );
    }
    assert( cache.evicted == 1 && !sd_dir_absent( &cache, "/g/mods/anything" ) );
    sd_stat_forget_all( &cache );
}

int main(void)
{
    test_dir_not_there();
    test_dir_listing();
    test_dir_listing_overtaken();
    test_dir_slots();
    test_impossible_names();
    test_missing_files_asked_again();
    test_path_spellings();
    test_forget();
    test_many_paths();
    printf( "sd_stat_cache: all tests passed\n" );
    return 0;
}
