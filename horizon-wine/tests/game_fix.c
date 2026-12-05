/* Host test for the game fixes in memory (dlls/ntdll/unix/horizon_game_fix.h,
 *
 *
 * (a) The arithmetic: for every 32-bit x the multiply the game does,
 * cvttsd2si(cvtsi2sd(x) * 1.5), and its unsigned reserve give (3x) >> 1.
 * (b) The table: each replacement is run by a small interpreter of the few
 * instructions it is made of, on x at the edges and at random, other
 * registers random, and must leave the destination as the game's multiply
 * would and nothing else changed (eax 0 after a reserve, xmm0 0), ending
 * exactly at the end of its place, never at an int3. The block of 4 x 1.0f
 * must write the frame as the original did, from the constant the table
 * checks. (c) Applying it: on an image of the build's size, all 22 places or
 * none -- one byte changed anywhere, another TimeDateStamp or SizeOfImage,
 * the switch off, a view too short -- and nothing outside the places
 * touched. (d) With the game's file (WINE_NX_MEWGENICS_EXE, or the usual
 * place), its sections laid out as the loader maps them: applied, no
 * relocation inside a place. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_game_fix.h"

static const struct horizon_game_fix *fix = &horizon_game_fixes[0];
static const unsigned char two63[8] = { 0, 0, 0, 0, 0, 0, 0xe0, 0x43 };  /* the double 2^63 */
#define TWO63_RVA 0x1140068  /* where the game keeps it: a reserve still loads it */

/* ---- (a) the arithmetic ---- */

/* the game's growth: cvtsi2sd xmm0, r64; mulsd xmm0, 1.5; cvttsd2si r64, xmm0 */
static uint64_t grow_game( uint64_t x )
{
    double d = (double)(int64_t)x * 1.5;
    return (uint64_t)(int64_t)d;
}

/* the reserve's unsigned conversion, as the game's code does it */
static uint64_t reserve_game( uint64_t x )
{
    const double limit = 9223372036854775808.0;
    uint64_t add = 0;
    double d;

    if ((int64_t)x < 0) d = (double)(int64_t)((x >> 1) | (x & 1)) * 2.0;
    else d = (double)(int64_t)x;
    d *= 1.5;
    if (!(d < limit))
    {
        d -= limit;
        if (d < limit) add = UINT64_C(1) << 63;
    }
    return (uint64_t)(int64_t)d + add;
}

static uint64_t grow_fixed( uint64_t x ) { return (x * 3) >> 1; }

static void test_arithmetic( void )
{
    /* WINE_NX_GAME_FIX_QUICK=1 (the mutants): one x in 65521 */
    const char *quick = getenv( "WINE_NX_GAME_FIX_QUICK" );
    uint64_t x, step = quick && quick[0] == '1' ? 65521 : 1;

    for (x = 0; x <= UINT32_MAX; x += step)
        if (grow_game( x ) != grow_fixed( x ) || reserve_game( x ) != grow_fixed( x ))
        {
            printf( "x=%#llx: game %#llx reserve %#llx fixed %#llx\n", (unsigned long long)x,
                    (unsigned long long)grow_game( x ), (unsigned long long)reserve_game( x ),
                    (unsigned long long)grow_fixed( x ) );
            abort();
        }
    /* the 32-bit source is what makes it exact: past 2^53 the double rounds */
    x = (UINT64_C(1) << 54) + 1;
    assert( grow_game( x ) != grow_fixed( x ) );
    printf( "arithmetic: (3x)>>1 is the game's multiply and its reserve for %s x < 2^32\n",
            step == 1 ? "every" : "a sample of" );
}

/* ---- (b) the table, run ---- */

struct cpu
{
    uint64_t r[16];
    uint64_t xmm0[2], xmm9[2];
    unsigned char *image;       /* rip-relative loads read here */
    unsigned char *frame;       /* rbp */
};

/* Runs the bytes at image + rva until they leave [rva, rva + size): the
 * offset left at, or -1 for an instruction it does not know or an int3. */
static long run( struct cpu *cpu, unsigned int rva, unsigned int size )
{
    unsigned int ip = rva, steps = 0;

    while (ip >= rva && ip < rva + size && steps++ < 64)
    {
        const unsigned char *c = cpu->image + ip;
        unsigned int rex = 0;

        if ((c[0] & 0xf0) == 0x40) rex = *c++;
        if (!rex && c[0] == 0x0f && c[1] == 0x57 && c[2] == 0xc0)  /* xorps xmm0, xmm0 */
        {
            cpu->xmm0[0] = cpu->xmm0[1] = 0;
            ip += 3;
        }
        else if ((rex & 0xf8) == 0x48 && c[0] == 0x8d && (c[1] & 0xc7) == 0x04 && (c[2] & 0x07) != 5)
        {
            /* lea r64, [base + index*scale] */
            unsigned int d = ((c[1] >> 3) & 7) | (rex & 4 ? 8 : 0);
            unsigned int index = ((c[2] >> 3) & 7) | (rex & 2 ? 8 : 0), base = (c[2] & 7) | (rex & 1 ? 8 : 0);

            if (index == 4) return -1;
            cpu->r[d] = cpu->r[base] + (cpu->r[index] << (c[2] >> 6));
            ip += 4;
        }
        else if ((rex & 0xfe) == 0x48 && c[0] == 0xd1 && (c[1] & 0xf8) == 0xe8)  /* shr r64, 1 */
        {
            cpu->r[(c[1] & 7) | (rex & 1 ? 8 : 0)] >>= 1;
            ip += 3;
        }
        else if (!rex && c[0] == 0x33 && c[1] == 0xc0)  /* xor eax, eax */
        {
            cpu->r[0] = 0;
            ip += 2;
        }
        else if (!rex && c[0] == 0xeb) ip += 2 + (signed char)c[1];  /* jmp rel8 */
        else if (!rex && c[0] == 0x0f && c[1] == 0x1f && c[2] == 0x80 && !memcmp( c + 3, "\0\0\0\0", 4 )) ip += 7;
        else if (!rex && c[0] == 0x0f && c[1] == 0x1f && c[2] == 0x84 && !memcmp( c + 3, "\0\0\0\0\0", 5 )) ip += 8;
        else if (!rex && c[0] == 0x66 && c[1] == 0x90) ip += 2;  /* nop */
        else if (!rex && c[0] == 0x0f && c[1] == 0x28 && c[2] == 0x05)  /* movaps xmm0, [rip + d32] */
        {
            int32_t d;

            memcpy( &d, c + 3, 4 );
            if ((ip + 7 + d) & 15) return -1;
            memcpy( cpu->xmm0, cpu->image + ip + 7 + d, 16 );
            ip += 7;
        }
        else if (!rex && c[0] == 0x0f && c[1] == 0x29 && c[2] == 0x45)  /* movaps [rbp + d8], xmm0 */
        {
            if ((uintptr_t)(cpu->frame + (signed char)c[3]) & 15) return -1;
            memcpy( cpu->frame + (signed char)c[3], cpu->xmm0, 16 );
            ip += 4;
        }
        else if (!rex && c[0] == 0x66 && c[1] == 0x0f && c[2] == 0xd6 && c[3] == 0x45)  /* movq [rbp + d8], xmm0 */
        {
            memcpy( cpu->frame + (signed char)c[4], cpu->xmm0, 8 );
            ip += 5;
        }
        else if (!rex && c[0] == 0xf2 && c[1] == 0x44 && c[2] == 0x0f && c[3] == 0x10 && c[4] == 0x0d)
        {
            /* movsd xmm9, [rip + d32] */
            int32_t d;

            memcpy( &d, c + 5, 4 );
            memcpy( cpu->xmm9, cpu->image + ip + 9 + d, 8 );
            cpu->xmm9[1] = 0;
            ip += 9;
        }
        else return -1;  /* int3 and anything else */
    }
    return ip;
}

static uint64_t rand64( void )
{
    return ((uint64_t)rand() << 42) ^ ((uint64_t)rand() << 21) ^ (uint64_t)rand();
}

/* The registers of a growth's place, from its original bytes: the source of
 * cvtsi2sd, the destination of cvttsd2si, the multiplier's xmm register. */
static void place_registers( const struct horizon_game_fix_place *place, unsigned int *src, unsigned int *dst,
                             unsigned int *xmm )
{
    const unsigned char *b = (const unsigned char *)place->before, *t = b + place->size;

    if (place->size <= 18)
    {
        /* 0f 57 c0 | f2 48 0f 2a /r | f2 [41] 0f 59 /r | f2 REX 0f 2c /r */
        assert( !memcmp( b, "\x0f\x57\xc0\xf2\x48\x0f\x2a", 7 ) && (b[7] & 0xf8) == 0xc0 );
        *src = b[7] & 7;
        *xmm = place->size == 18 ? 8 + (b[12] & 7) : b[11] & 7;
    }
    else
    {
        /* the reserve: test rcx, rcx; js; cvtsi2sd xmm0, rcx ... cvttsd2si d, xmm0; add d, rax */
        assert( !memcmp( b, "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1", 13 ) );
        *src = 1;
        *xmm = memmem( b, place->size, "\xf2\x0f\x59\xc6", 4 ) ? 6 : 13;
        assert( *xmm == 6 || memmem( b, place->size, "\xf2\x41\x0f\x59\xc5", 5 ) );
        assert( t[-2] == 0x03 && (t[-1] & 0xc7) == 0xc0 );
        t -= 3;
    }
    assert( t[-5] == 0xf2 && (t[-4] & 0xfb) == 0x48 && t[-3] == 0x0f && t[-2] == 0x2c && (t[-1] & 0xc7) == 0xc0 );
    *dst = ((t[-1] >> 3) & 7) | (t[-4] & 4 ? 8 : 0);
}

static void test_table( void )
{
    static const uint64_t edges[] = { 0, 1, 2, 3, 4, 5, 0x7fffffff, 0x80000000, 0xaaaaaaaa, 0xfffffffe, 0xffffffff };
    const unsigned int count = sizeof(edges) / sizeof(edges[0]) + 2000;
    unsigned int i, k, grows = 0, reserves = 0, data = 0;
    unsigned char *image = calloc( 1, fix->size_of_image );

    assert( image );
    for (i = 0; i < fix->count; i++)
    {
        const struct horizon_game_fix_place *place = &fix->places[i];

        assert( place->size && place->after_size <= place->size && place->rva + place->size <= fix->size_of_image );
        /* in order, none over another */
        assert( i + 1 == fix->count || place->rva + place->size <= place[1].rva );
        memcpy( image + place->rva, place->before, place->size );
    }
    memcpy( image + TWO63_RVA, two63, sizeof(two63) );
    for (i = 0; i < fix->count; i++)
    {
        const struct horizon_game_fix_place *place = &fix->places[i];
        unsigned int src, dst, xmm;

        if (!place->after) continue;
        memcpy( image + place->rva, place->after, place->after_size );
        memset( image + place->rva + place->after_size, 0xcc, place->size - place->after_size );
        if (place->before[0] == '\xc7')
        {
            /* the frame: [rbp-24] two 1.0f, [rbp-16] 0, [rbp] xmm6 = 4 x 1.0f, [rbp+16] 0 */
            static const float ones[4] = { 1, 1, 1, 1 };
            unsigned char frame_buffer[128] __attribute__((aligned(16)));
            struct cpu cpu;
            float half[2];

            memset( &cpu, 0, sizeof(cpu) );
            memset( frame_buffer, 0x5a, sizeof(frame_buffer) );
            cpu.image = image;
            cpu.frame = frame_buffer + 64;
            cpu.xmm0[0] = cpu.xmm0[1] = 0x1234;
            assert( run( &cpu, place->rva, place->size ) == place->rva + place->size );
            memcpy( half, cpu.frame - 24, 8 );
            assert( half[0] == 1 && half[1] == 1 );
            for (k = 0; k < 16; k++) assert( !cpu.frame[-16 + (int)k] && !cpu.frame[16 + k] );
            assert( !memcmp( cpu.frame, ones, 16 ) );
            assert( !cpu.xmm0[0] && !cpu.xmm0[1] );
            assert( cpu.frame[-25] == 0x5a && cpu.frame[32] == 0x5a );
            data++;
            continue;
        }
        place_registers( place, &src, &dst, &xmm );
        assert( xmm == 6 || xmm == 8 || xmm == 9 || xmm == 13 );
        for (k = 0; k < count; k++)
        {
            uint64_t x = k < count - 2000 ? edges[k] : rand64() & 0xffffffff;
            struct cpu cpu, was;
            unsigned int r;

            memset( &cpu, 0, sizeof(cpu) );
            for (r = 0; r < 16; r++) cpu.r[r] = rand64();
            cpu.r[src] = x;
            cpu.xmm0[0] = cpu.xmm0[1] = rand64();
            cpu.image = image;
            was = cpu;
            if (run( &cpu, place->rva, place->size ) != place->rva + place->size)
            {
                printf( "exe+%#x: does not end at its end\n", place->rva );
                abort();
            }
            if (cpu.r[dst] != (place->size <= 18 ? grow_game( x ) : reserve_game( x )))
            {
                printf( "exe+%#x: x=%#llx gives %#llx\n", place->rva, (unsigned long long)x,
                        (unsigned long long)cpu.r[dst] );
                abort();
            }
            for (r = 0; r < 16; r++)
                if (r != dst && !(r == 0 && place->size > 18)) assert( cpu.r[r] == was.r[r] );
            if (place->size > 18) assert( !cpu.r[0] );  /* eax = 0, as the reserve left it */
            assert( !cpu.xmm0[0] && !cpu.xmm0[1] );
            /* the load the reserve keeps: xmm9 = 2^63 as before */
            if (memmem( place->before, place->size, "\xf2\x44\x0f\x10\x0d", 5 ))
                assert( !memcmp( cpu.xmm9, two63, 8 ) );
        }
        if (place->size <= 18) grows++;
        else reserves++;
    }
    assert( grows == 17 && reserves == 4 && data == 1 );
    free( image );
    printf( "table: 17 growths, 4 reserves and the block of 4 x 1.0f run as the game's code\n" );
}

/* ---- (c) applying it ---- */

static unsigned char *image, *model;
static char line[400];

/* an image of the build: noise, the places as the file has them */
static void make_image( void )
{
    unsigned int i;

    srand( 7 );
    for (i = 0; i < fix->size_of_image; i++) image[i] = (unsigned char)rand();
    for (i = 0; i < fix->count; i++) memcpy( image + fix->places[i].rva, fix->places[i].before, fix->places[i].size );
    memcpy( model, image, fix->size_of_image );
}

static int apply( const char *name, unsigned int stamp, unsigned int size, int off, size_t view )
{
    line[0] = 0;
    return horizon_game_fix_apply( image, view, name, stamp, size, off, line, sizeof(line) );
}

static void untouched( void ) { assert( !memcmp( image, model, fix->size_of_image ) ); }

static void test_apply( void )
{
    unsigned int i, changed = 0;
    int result;

    image = malloc( fix->size_of_image );
    model = malloc( fix->size_of_image );
    assert( image && model );

    /* the build: all 22, and outside them nothing */
    make_image();
    result = apply( "Mewgenics.exe", 0x6a9c51e5, 0x1574000, 0, fix->size_of_image );
    printf( "%s\n", line );
    assert( result == HORIZON_GAME_FIX_APPLIED );
    assert( !strncmp( line, "[GAMEFIX] Mewgenics: 22/22 places patched", 41 ) );
    for (i = 0; i < fix->size_of_image; i++)
    {
        unsigned int p;

        for (p = 0; p < fix->count; p++)
            if (fix->places[p].after && i >= fix->places[p].rva && i < fix->places[p].rva + fix->places[p].size) break;
        if (p == fix->count) assert( image[i] == model[i] );
        else
        {
            const struct horizon_game_fix_place *place = &fix->places[p];
            unsigned int at = i - place->rva;
            unsigned char want = at < place->after_size ? (unsigned char)place->after[at] : 0xcc;

            assert( image[i] == want );
            changed += image[i] != model[i];
        }
    }
    assert( changed > 22 * 6 );

    /* the name does not matter, the build does: renamed, still fixed */
    make_image();
    assert( apply( "mewgenics_renamed.exe", 0x6a9c51e5, 0x1574000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_APPLIED );
    assert( memcmp( image, model, fix->size_of_image ) );

    /* one byte of any place changed, its first or its last: not one place fixed */
    for (i = 0; i < fix->count; i++)
    {
        const struct horizon_game_fix_place *place = &fix->places[i];
        unsigned int at[2] = { 0, place->size - 1 }, k;

        for (k = 0; k < 2; k++)
        {
            char expect[128];

            make_image();
            image[place->rva + at[k]] ^= 0x01;
            model[place->rva + at[k]] ^= 0x01;
            assert( apply( "Mewgenics.exe", 0x6a9c51e5, 0x1574000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_REFUSED );
            untouched();
            snprintf( expect, sizeof(expect), "[GAMEFIX] Mewgenics: not applied: exe+%#x is not what the fix expects",
                      place->rva );
            assert( !strncmp( line, expect, strlen( expect ) ) );
        }
    }
    printf( "%s\n", line );

    /* another build: by its name it is said, by anything else nothing */
    make_image();
    assert( apply( "Mewgenics.exe", 0x6a9c51e6, 0x1574000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_REFUSED );
    untouched();
    printf( "%s\n", line );
    assert( strstr( line, "not applied: another build of Mewgenics.exe (TimeDateStamp 0x6a9c51e6" ) );
    assert( apply( "MEWGENICS.EXE", 0x6a9c51e5, 0x1575000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_REFUSED );
    untouched();
    assert( apply( "other.exe", 0x6a9c51e6, 0x1574000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_NONE );
    untouched();
    assert( !line[0] );
    assert( apply( NULL, 0x6a9c51e5, 0x1573000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_NONE );
    untouched();

    /* the switch: game-fix=0, game-fix-off.txt */
    assert( apply( "Mewgenics.exe", 0x6a9c51e5, 0x1574000, 1, fix->size_of_image ) == HORIZON_GAME_FIX_REFUSED );
    untouched();
    printf( "%s\n", line );
    assert( strstr( line, "[GAMEFIX] Mewgenics: not applied: turned off" ) );

    /* a view too short for the last places: nothing read past it, nothing fixed */
    assert( apply( "Mewgenics.exe", 0x6a9c51e5, 0x1574000, 0, 0xb7ef90 ) == HORIZON_GAME_FIX_REFUSED );
    untouched();

    free( image );
    free( model );
    printf( "apply: all or nothing, by the build, off by the switch\n" );
}

/* ---- (d) the game's own file ---- */

static void test_file( void )
{
    const char *path = getenv( "WINE_NX_MEWGENICS_EXE" );
    unsigned char *file, *mapped, *copy;
    unsigned int pe, sections, optional, i, stamp, size, reloc_rva, reloc_size, relocs = 0;
    FILE *f;
    long length;

    if (!path) path = "Mewgenics/Mewgenics.exe";
    if (!(f = fopen( path, "rb" )))
    {
        printf( "the game's file: not here (%s), skipped\n", path );
        return;
    }
    fseek( f, 0, SEEK_END );
    length = ftell( f );
    fseek( f, 0, SEEK_SET );
    file = malloc( length );
    assert( file && fread( file, 1, length, f ) == (size_t)length );
    fclose( f );
    memcpy( &pe, file + 0x3c, 4 );
    sections = file[pe + 6] | file[pe + 7] << 8;
    optional = file[pe + 20] | file[pe + 21] << 8;
    memcpy( &stamp, file + pe + 8, 4 );
    memcpy( &size, file + pe + 24 + 56, 4 );
    memcpy( &reloc_rva, file + pe + 24 + 112 + 5 * 8, 4 );
    memcpy( &reloc_size, file + pe + 24 + 112 + 5 * 8 + 4, 4 );
    mapped = calloc( 1, size );
    copy = malloc( size );
    assert( mapped && copy );
    for (i = 0; i < sections; i++)
    {
        const unsigned char *s = file + pe + 24 + optional + 40 * i;
        unsigned int va, raw, raw_size;

        memcpy( &va, s + 12, 4 );
        memcpy( &raw_size, s + 16, 4 );
        memcpy( &raw, s + 20, 4 );
        if (raw_size > size - va) raw_size = size - va;
        memcpy( mapped + va, file + raw, raw_size );
    }
    /* no relocation inside a place: what the table compares is the same at any base */
    for (i = 0; i + 8 <= reloc_size;)
    {
        unsigned int page, block, k, p;

        memcpy( &page, mapped + reloc_rva + i, 4 );
        memcpy( &block, mapped + reloc_rva + i + 4, 4 );
        if (block < 8) break;
        for (k = 8; k + 2 <= block; k += 2)
        {
            unsigned int entry = mapped[reloc_rva + i + k] | mapped[reloc_rva + i + k + 1] << 8;
            unsigned int at = page + (entry & 0xfff);

            if (!(entry >> 12)) continue;
            relocs++;
            for (p = 0; p < fix->count; p++)
                assert( at + 8 <= fix->places[p].rva || at >= fix->places[p].rva + fix->places[p].size );
        }
        i += block;
    }
    assert( relocs > 1000 );
    memcpy( copy, mapped, size );
    assert( horizon_game_fix_apply( mapped, size, "Mewgenics.exe", stamp, size, 0, line, sizeof(line) ) ==
            HORIZON_GAME_FIX_APPLIED );
    printf( "the game's file: %s\n", line );
    for (i = 0; i < fix->count; i++)
        if (fix->places[i].after)
        {
            memcpy( copy + fix->places[i].rva, fix->places[i].after, fix->places[i].after_size );
            memset( copy + fix->places[i].rva + fix->places[i].after_size, 0xcc,
                    fix->places[i].size - fix->places[i].after_size );
        }
    assert( !memcmp( copy, mapped, size ) );
    assert( !memcmp( mapped + TWO63_RVA, two63, sizeof(two63) ) );
    printf( "the game's file: %u relocations, none in a place\n", relocs );
    free( file );
    free( mapped );
    free( copy );
}

int main( void )
{
    test_arithmetic();
    test_table();
    test_apply();
    test_file();
    printf( "game fixes: ok\n" );
    return 0;
}
