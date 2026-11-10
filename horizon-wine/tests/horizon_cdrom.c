/* Host test for the disc drive's helpers (dlls/ntdll/unix/horizon_cdrom.h). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../../dlls/ntdll/unix/horizon_cdrom.h"

#define ROOT "sdmc:/switch/wine/drive_d"
#define DENIED HORIZON_CDROM_STATUS_ACCESS_DENIED

/* NT values. */
#define GENERIC_READ        0x80000000u
#define GENERIC_WRITE       0x40000000u
#define GENERIC_EXECUTE     0x20000000u
#define GENERIC_ALL         0x10000000u
#define MAXIMUM_ALLOWED     0x02000000u
#define SYNCHRONIZE         0x00100000u
#define READ_CONTROL        0x00020000u
#define FILE_READ_DATA      0x00000001u
#define FILE_READ_ATTRIBUTES 0x00000080u
#define FILE_LIST_DIRECTORY 0x00000001u
#define FILE_WRITE_DATA     0x00000002u
#define FILE_APPEND_DATA    0x00000004u
#define FILE_WRITE_EA       0x00000010u
#define FILE_DELETE_CHILD   0x00000040u
#define FILE_WRITE_ATTRIBUTES 0x00000100u
#define DELETE              0x00010000u
#define WRITE_DAC           0x00040000u
#define FILE_SUPERSEDE      0
#define FILE_OPEN           1
#define FILE_CREATE         2
#define FILE_OPEN_IF        3
#define FILE_OVERWRITE      4
#define FILE_OVERWRITE_IF   5
#define FILE_DIRECTORY_FILE 0x00000001u
#define FILE_SYNCHRONOUS_IO_NONALERT 0x00000020u
#define FILE_NON_DIRECTORY_FILE 0x00000040u
#define FILE_DELETE_ON_CLOSE 0x00001000u

static const char *label( const char *data )
{
    static char out[HORIZON_CDROM_LABEL_SIZE];
    size_t len = horizon_cdrom_parse_label( data, strlen( data ), out, sizeof(out) );

    assert( len == strlen( out ) );
    return out;
}

static unsigned int serial( const char *data )
{
    return horizon_cdrom_parse_serial( data, strlen( data ) );
}

static void test_paths(void)
{
    /* The root itself, as the drive's root directory opens. */
    assert( horizon_cdrom_path_on( ROOT, ROOT ) );
    assert( horizon_cdrom_path_on( ROOT, ROOT "/" ) );
    /* A file on the disc, by D: or by Z:\switch\wine\drive_d, in any case. */
    assert( horizon_cdrom_path_on( ROOT, ROOT "/genseczh.big" ) );
    assert( horizon_cdrom_path_on( ROOT, "sdmc:/Switch/Wine/DRIVE_D/Music.big" ) );
    assert( horizon_cdrom_path_on( ROOT, "sdmc:/switch/wine/drive_d//data/Music.big" ) );
    assert( horizon_cdrom_path_on( ROOT, "sdmc://switch/wine/drive_d/x" ) );
    /* Not the disc: C:, a neighbour with a longer name, the parent. */
    assert( !horizon_cdrom_path_on( ROOT, "sdmc:/switch/wine/drive_c/Command and Conquer - Generals/generals.exe" ) );
    assert( !horizon_cdrom_path_on( ROOT, "sdmc:/switch/wine/drive_dx/file" ) );
    assert( !horizon_cdrom_path_on( ROOT, "sdmc:/switch/wine/drive_" ) );
    assert( !horizon_cdrom_path_on( ROOT, "sdmc:/switch/wine" ) );
    assert( !horizon_cdrom_path_on( ROOT, "ums0:/drive_d" ) );
    assert( !horizon_cdrom_path_on( ROOT, "" ) );
    assert( !horizon_cdrom_path_on( NULL, ROOT ) );
    assert( !horizon_cdrom_path_on( ROOT, NULL ) );
}

static void test_labels(void)
{
    char out[8];

    assert( !strcmp( label( "GENERALS" ), "GENERALS" ) );
    /* Line ends and trailing blanks, as Notepad or echo leave them. */
    assert( !strcmp( label( "GENERALS\r\n" ), "GENERALS" ) );
    assert( !strcmp( label( "GENERALS  \n" ), "GENERALS" ) );
    assert( !strcmp( label( "ZERO HOUR\nsecond line" ), "ZERO HOUR" ) );
    /* Notepad's byte order mark. */
    assert( !strcmp( label( "\xef\xbb\xbfGENERALS\r\n" ), "GENERALS" ) );
    /* Control characters go; blanks inside stay. */
    assert( !strcmp( label( "A\tB C" ), "AB C" ) );
    /* Nothing, or an empty file: no label. */
    assert( !strcmp( label( "" ), "" ) );
    assert( !strcmp( label( "\r\n" ), "" ) );
    /* At most 32 characters, as an ISO 9660 volume identifier. */
    assert( !strcmp( label( "0123456789ABCDEF0123456789ABCDEFXYZ" ), "0123456789ABCDEF0123456789ABCDEF" ) );
    /* Characters, not bytes: 33 Cyrillic letters keep 32 of them. */
    {
        char text[33 * 2 + 1] = "", want[32 * 2 + 1] = "";
        int i;

        for (i = 0; i < 33; i++) strcat( text, "\xd0\x96" );
        for (i = 0; i < 32; i++) strcat( want, "\xd0\x96" );
        assert( !strcmp( label( text ), want ) );
    }
    /* A buffer too small for the last character drops it whole. */
    assert( horizon_cdrom_parse_label( "AB\xd0\x96\xd0\x96", 6, out, 6 ) == 4 && !strcmp( out, "AB\xd0\x96" ) );
    assert( horizon_cdrom_parse_label( "ABCDEFGHIJ", 10, out, sizeof(out) ) == 7 && !strcmp( out, "ABCDEFG" ) );
    assert( horizon_cdrom_parse_label( "AB", 2, out, 0 ) == 0 );
}

static void test_serials(void)
{
    assert( serial( "1a2b3c4d" ) == 0x1a2b3c4du );
    assert( serial( "1A2B3C4D\r\n" ) == 0x1a2b3c4du );
    /* As "vol D:" shows it. */
    assert( serial( "1A2B-3C4D" ) == 0x1a2b3c4du );
    assert( serial( "0x0000BEEF" ) == 0xbeefu );
    assert( serial( "  ABCD\n" ) == 0xabcdu );
    assert( serial( "\xef\xbb\xbf" "DEADBEEF" ) == 0xdeadbeefu );
    /* Eight digits at most; nothing readable is 0. */
    assert( serial( "123456789" ) == 0x12345678u );
    assert( serial( "" ) == 0 );
    assert( serial( "no" ) == 0 );
    assert( serial( "12-34" ) == 0x12u );
}

static void test_opens(void)
{
    const unsigned int read_dir = FILE_LIST_DIRECTORY | SYNCHRONIZE;

    /* What a game does with its disc: read files, list folders, look at the root. */
    assert( !horizon_cdrom_open_status( GENERIC_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE, 0, 1 ) );
    assert( !horizon_cdrom_open_status( GENERIC_READ | GENERIC_EXECUTE, FILE_OPEN, 0, 0, 1 ) );
    assert( !horizon_cdrom_open_status( read_dir, FILE_OPEN, FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, 0, 1 ) );
    assert( !horizon_cdrom_open_status( SYNCHRONIZE, FILE_OPEN, FILE_DIRECTORY_FILE, 0, 1 ) );
    assert( !horizon_cdrom_open_status( FILE_READ_DATA | FILE_READ_ATTRIBUTES | READ_CONTROL, FILE_OPEN_IF, 0, 0, 1 ) );
    assert( !horizon_cdrom_open_status( MAXIMUM_ALLOWED, FILE_OPEN, 0, 0, 1 ) );
    assert( !horizon_cdrom_open_status( 0, FILE_OPEN, 0, 0, 1 ) );

    /* A file that is not there stays "not found" where CDFS says so. */
    assert( !horizon_cdrom_open_status( GENERIC_READ, FILE_OPEN, 0, 0, 0 ) );
    assert( !horizon_cdrom_open_status( GENERIC_WRITE, FILE_OVERWRITE, 0, 0, 0 ) );
    /* Creating anything is refused. */
    assert( horizon_cdrom_open_status( GENERIC_READ, FILE_OPEN_IF, 0, 0, 0 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_WRITE, FILE_CREATE, 0, 0, 0 ) == DENIED );
    assert( horizon_cdrom_open_status( read_dir, FILE_CREATE, FILE_DIRECTORY_FILE, 0, 0 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_WRITE, FILE_OVERWRITE_IF, 0, 0, 0 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_WRITE, FILE_SUPERSEDE, 0, 0, 0 ) == DENIED );
    /* So is replacing or truncating a file that is there. */
    assert( horizon_cdrom_open_status( GENERIC_READ, FILE_CREATE, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_READ, FILE_OVERWRITE, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_READ, FILE_OVERWRITE_IF, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_READ, FILE_SUPERSEDE, 0, 0, 1 ) == DENIED );

    /* Any access that writes (CdIllegalFcbAccess), generic or specific. */
    assert( horizon_cdrom_open_status( GENERIC_WRITE, FILE_OPEN, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_READ | GENERIC_WRITE, FILE_OPEN_IF, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_ALL, FILE_OPEN, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( FILE_WRITE_DATA, FILE_OPEN, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( FILE_APPEND_DATA, FILE_OPEN, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( FILE_WRITE_EA, FILE_OPEN, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( FILE_DELETE_CHILD | read_dir, FILE_OPEN, FILE_DIRECTORY_FILE, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( FILE_WRITE_ATTRIBUTES, FILE_OPEN, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( DELETE | SYNCHRONIZE, FILE_OPEN, 0, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( WRITE_DAC, FILE_OPEN, 0, 0, 1 ) == DENIED );
    /* Delete on close, and extended attributes. */
    assert( horizon_cdrom_open_status( GENERIC_READ, FILE_OPEN, FILE_DELETE_ON_CLOSE, 0, 1 ) == DENIED );
    assert( horizon_cdrom_open_status( GENERIC_READ, FILE_OPEN, 0, 16, 1 ) == DENIED );
}

int main( void )
{
    assert( HORIZON_CDROM_LETTER == 'D' );
    test_paths();
    test_labels();
    test_serials();
    test_opens();
    printf( "PASS: disc drive helpers\n" );
    return 0;
}
