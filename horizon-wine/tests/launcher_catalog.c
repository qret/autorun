#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../source/launcher_catalog.h"

/* A PE header as small as the launcher's reader needs, to say what a program
 * asks of the address space. relocations is the size of the base relocation
 * directory, stripped and dynamic the two header flags that answer the same
 * question in their own way. */
static void write_pe_at( const char *path, unsigned int lfanew, int plus, unsigned long long image_base,
                         unsigned int relocations, int stripped, int dynamic, unsigned int image_size )
{
    unsigned char image[0x1000] = {0};
    unsigned char *pe = image + lfanew, *optional = pe + 24;
    unsigned char *directories = optional + (plus ? 112 : 96);
    int base_offset = plus ? 24 : 28, base_bytes = plus ? 8 : 4;
    FILE *file;

    assert( lfanew + 0x200 <= sizeof(image) );
    image[0] = 'M'; image[1] = 'Z';
    for (int i = 0; i < 4; i++) image[0x3c + i] = (lfanew >> (8 * i)) & 0xff;
    pe[0] = 'P'; pe[1] = 'E';
    pe[4] = plus ? 0x64 : 0x4c; pe[5] = plus ? 0x86 : 0x01;   /* Machine: x86-64 or i386 */
    pe[4 + 16] = plus ? 240 : 224;                       /* SizeOfOptionalHeader */
    pe[4 + 18] = stripped ? 0x01 : 0x00;                 /* IMAGE_FILE_RELOCS_STRIPPED */
    optional[0] = 0x0b; optional[1] = plus ? 0x02 : 0x01;   /* PE32+ or PE32 */
    for (int i = 0; i < base_bytes; i++) optional[base_offset + i] = (image_base >> (8 * i)) & 0xff;
    optional[70] = dynamic ? 0x40 : 0x00;                /* IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE */
    optional[plus ? 108 : 92] = 16;                      /* NumberOfRvaAndSizes */
    for (int i = 0; i < 4; i++) directories[5 * 8 + 4 + i] = (relocations >> (8 * i)) & 0xff;
    for (int i = 0; i < 4; i++) optional[56 + i] = (image_size >> (8 * i)) & 0xff;   /* SizeOfImage */

    file = fopen( path, "wb" );
    assert( file );
    assert( fwrite( image, 1, lfanew + 0x200, file ) == lfanew + 0x200 );
    assert( !fclose( file ) );
}

static void write_pe( const char *path, int plus, unsigned long long image_base,
                      unsigned int relocations, int stripped, int dynamic )
{
    write_pe_at( path, 0x80, plus, image_base, relocations, stripped, dynamic, 0x10000 );
}

static void check_address_space(void)
{
    char path[] = "/tmp/wine-nx-program-XXXXXX";
    int fd = mkstemp( path );
    FILE *file;

    assert( fd >= 0 );
    close( fd );

    /* Relocations and a low image base: it goes wherever there is room. */
    write_pe( path, 0, 0x400000, 0x1000, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );

    /* None, and linked for an address only the low 4 GB has. */
    write_pe( path, 0, 0x400000, 0, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );
    write_pe( path, 0, 0x400000, 0x1000, 1, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );

    /* Asking to be moved answers the question by itself. */
    write_pe( path, 0, 0x400000, 0, 0, 1 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );

    /* A 64-bit program linked above 4 GB, where a 32-bit address space reaches
     * nothing: only PE32+ can say such a base at all. */
    write_pe( path, 1, 0x140000000ull, 0, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
    write_pe( path, 1, 0x400000, 0, 0, 0 );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );

    /* The PE header past the first kilobyte, after a long DOS stub or Rich
     * header: read where e_lfanew says (Split/Second's came out "unread"). How
     * far the image reaches comes with it. */
    {
        struct launcher_program_header header;

        write_pe_at( path, 0x600, 0, 0x400000, 0, 0, 0, 0x847d000 );
        assert( launcher_program_header_read( path, &header ) == LAUNCHER_ADDRESS_LOW );
        assert( !header.problem && header.machine == 0x14c );
        assert( header.image_base == 0x400000 && header.image_end == 0x887d000 );
        write_pe_at( path, 0xc00, 0, 0x400000, 0x1000, 0, 0, 0x10000 );
        assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_ANY );
        write_pe_at( path, 0xc00, 1, 0x400000, 0, 0, 0, 0x10000 );
        assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );

        /* No room in the optional header for the relocation directory: none,
         * as Windows reads it. */
        write_pe_at( path, 0x80, 0, 0x400000, 0x1000, 0, 0, 0x10000 );
        file = fopen( path, "r+b" );
        assert( file && !fseek( file, 0x80 + 4 + 16, SEEK_SET ) && fputc( 96 + 5 * 8, file ) != EOF );
        assert( !fclose( file ) );
        assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_LOW );

        /* e_lfanew past the end of the file, and a header cut short. */
        write_pe_at( path, 0x80, 0, 0x400000, 0, 0, 0, 0x10000 );
        file = fopen( path, "r+b" );
        assert( file && !fseek( file, 0x3c, SEEK_SET ) && fputc( 0xff, file ) != EOF && fputc( 0x7f, file ) != EOF );
        assert( !fclose( file ) );
        assert( launcher_program_header_read( path, &header ) == LAUNCHER_ADDRESS_UNKNOWN && header.problem );
        write_pe_at( path, 0x80, 0, 0x400000, 0, 0, 0, 0x10000 );
        assert( !truncate( path, 0x80 + 24 + 50 ) );
        assert( launcher_program_header_read( path, &header ) == LAUNCHER_ADDRESS_UNKNOWN && header.problem );
    }

    /* Not a program at all. */
    file = fopen( path, "wb" );
    assert( file );
    assert( fprintf( file, "this is not a program" ) > 0 );
    assert( !fclose( file ) );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_UNKNOWN );
    unlink( path );
    assert( launcher_program_address_space( path ) == LAUNCHER_ADDRESS_UNKNOWN );
}

int main(void)
{
    struct launcher_catalog written, read;
    char path[] = "/tmp/wine-nx-catalog-XXXXXX";
    char legacy[] = "/tmp/wine-nx-legacy-XXXXXX";
    FILE *file;
    int fd = mkstemp( path ), index;
    assert( fd >= 0 );
    close( fd );
    unlink( path );

    launcher_catalog_init( &written );
    index = launcher_catalog_add( &written, "sdmc:/Games/A=B/[One]/game.exe", "A %= Game" );
    assert( index == 0 );
    written.entries[index].favorite = 1;
    written.entries[index].launched_order = 8;
    snprintf( written.entries[index].square_art, sizeof(written.entries[index].square_art), "/art/square.png" );
    snprintf( written.entries[index].portrait_art, sizeof(written.entries[index].portrait_art), "/art/portrait.png" );
    snprintf( written.entries[index].hero_art, sizeof(written.entries[index].hero_art), "/art/hero.png" );
    assert( launcher_catalog_add( &written, "SDMC:/games/a=b/[one]/GAME.EXE", "duplicate" ) == 0 );
    assert( launcher_catalog_save( &written, path ) );
    assert( launcher_catalog_load( &read, path ) == LAUNCHER_CATALOG_OK );
    assert( read.count == 1 );
    assert( !strcmp( read.entries[0].path, "sdmc:/Games/A=B/[One]/game.exe" ) );
    assert( !strcmp( read.entries[0].title, "A %= Game" ) );
    assert( read.entries[0].favorite == 1 && read.entries[0].launched_order == 8 );
    assert( !strcmp( read.entries[0].square_art, "/art/square.png" ) );
    assert( !strcmp( read.entries[0].portrait_art, "/art/portrait.png" ) );
    assert( !strcmp( read.entries[0].hero_art, "/art/hero.png" ) );

    launcher_catalog_remove( &read, 0 );
    assert( read.count == 0 );
    assert( launcher_catalog_save( &read, path ) );
    assert( launcher_catalog_load( &written, path ) == LAUNCHER_CATALOG_OK && written.count == 0 );
    assert( written.next_id == 2 );
    assert( launcher_catalog_add( &written, "ums0:/Another/Game.exe", "Another" ) == 0 );
    assert( written.entries[0].id == 2 );

    fd = mkstemp( legacy );
    assert( fd >= 0 );
    close( fd );
    file = fopen( legacy, "w" );
    assert( file );
    assert( fprintf( file, "sdmc:/games/one.exe\nsdmc:/games/ONE.exe\nsdmc:/games/missing.exe\n" ) > 0 );
    assert( !fclose( file ) );
    launcher_catalog_init( &written );
    assert( launcher_catalog_import_legacy( &written, legacy ) );
    assert( written.count == 2 );
    assert( !strcmp( written.entries[1].path, "sdmc:/games/missing.exe" ) );
    unlink( path );
    unlink( legacy );
    check_address_space();
    puts( "launcher catalog: entries, art, ordering, legacy import and address space passed" );
    return 0;
}
