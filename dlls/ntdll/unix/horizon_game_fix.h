/*
 * Game fixes in memory: a few
 * instructions of a known game's image changed after it is mapped and
 * relocated, before its protections are set and before any of its code has
 * run (virtual.c, map_image_into_view). The file on the card is never
 * touched; FEX translates the changed code from the start, so nothing it
 * cached has to go.
 *
 * Mewgenics grows its arrays to the capacity times 1.5, a double it loads
 * into a callee-saved xmm register once before its loops (xmm6, xmm8, xmm9 or
 * xmm13) and multiplies by at each growth: cvtsi2sd, mulsd, cvttsd2si. Under
 * FEX that register comes back now and then as 0 or garbage (the
 * cause still unknown): an array "grown" to 2 that the game then writes past,
 * or a reserve of gigabytes. The capacity is a 32-bit count, zero-extended,
 * so 1.5x is exact in a double and far below 2^63, and trunc(1.5x) is
 * (3x) >> 1 for every such x: lea d, [s + s*2]; shr d, 1 gives the same
 * 64-bit result bit for bit without reading the register at all. The
 * reserves' unsigned conversion (test, js, the 2^63 compare) never takes its
 * other paths for such an x, so the whole block becomes the same two
 * instructions, eax = 0 as it left it, and a jmp past the rest. One block
 * writes 4 x 1.0f kept in xmm6 into an object; it takes them from .rdata now.
 * What follows each place writes the flags before it reads them, nothing
 * jumps into a place, no relocation lies in one.
 *
 * All or nothing: the image must have the build's TimeDateStamp and
 * SizeOfImage, and every place, and every byte checked only, must hold what
 * the table says it held, or not one byte is changed and the log says why.
 * The places are relative to the image's base, wherever it was mapped. The
 * table was made from the game's file with each place's pattern, registers,
 * jump targets and relocations checked, and the changed copy read back by a
 * disassembler.
 */

#ifndef __WINE_HORIZON_GAME_FIX_H
#define __WINE_HORIZON_GAME_FIX_H

#include <stdio.h>
#include <string.h>
#include <strings.h>

struct horizon_game_fix_place
{
    unsigned int rva;           /* from the image's base */
    unsigned int size;          /* bytes checked */
    unsigned int after_size;    /* bytes written; the rest of the place becomes int3, never reached */
    const char  *before;
    const char  *after;         /* NULL: checked only */
};

#define GAME_FIX_PLACE( rva, before, after ) { rva, sizeof(before) - 1, sizeof(after) - 1, before, after }
#define GAME_FIX_CHECK( rva, before ) { rva, sizeof(before) - 1, 0, before, NULL }

/* Mewgenics.exe, SHA-256 4127cd6a...77ea: in 0x140a2f900 (meshes, both
 * branches), 0x140a57720, 0x140a57a50 and 0x140b7ea60 */
static const struct horizon_game_fix_place horizon_game_fix_mewgenics[] =
{
    /* 0xa2fb42: grow: r14 = rax * 1.5 (xmm6) */
    GAME_FIX_PLACE( 0xa2fb42,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 0xa2fbba: grow: r14 = rax * 1.5 (xmm6) */
    GAME_FIX_PLACE( 0xa2fbba,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 0xa2fd0a: reserve: r14 = rcx * 1.5 (xmm6), unsigned */
    GAME_FIX_PLACE( 0xa2fd0a,
        "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01"
        "\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x0f\x59\xc6\x33\xc0\x66\x41\x0f\x2f\xc6\x72"
        "\x0f\xf2\x41\x0f\x5c\xc6\x66\x41\x0f\x2f\xc6\x73\x03\x49\x8b\xc6\xf2\x4c\x0f\x2c\xf0\x4c\x03\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x49\x49\xd1\xee\x33\xc0\xeb\x3a" ),
    /* 0xa2fe45: grow: r14 = rax * 1.5 (xmm6) */
    GAME_FIX_PLACE( 0xa2fe45,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 0xa2ff23: reserve: rdi = rcx * 1.5 (xmm6), unsigned */
    GAME_FIX_PLACE( 0xa2ff23,
        "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01"
        "\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x0f\x59\xc6\x33\xc0\x66\x41\x0f\x2f\xc6\x72"
        "\x19\xf2\x41\x0f\x5c\xc6\x66\x41\x0f\x2f\xc6\x73\x0d\x48\xb9\x00\x00\x00\x00\x00\x00\x00\x80\x48"
        "\x8b\xc1\xf2\x48\x0f\x2c\xf8\x48\x03\xf8",
        "\x0f\x57\xc0\x48\x8d\x3c\x49\x48\xd1\xef\x33\xc0\xeb\x44" ),
    /* 0xa2ffe0: grow: rdi = rax * 1.5 (xmm6) */
    GAME_FIX_PLACE( 0xa2ffe0,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xf8",
        "\x0f\x57\xc0\x48\x8d\x3c\x40\x48\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 0xa30492: grow: r14 = rax * 1.5 (xmm13) */
    GAME_FIX_PLACE( 0xa30492,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xa3050b: grow: r14 = rax * 1.5 (xmm13) */
    GAME_FIX_PLACE( 0xa3050b,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xa30644: reserve: r14 = rcx * 1.5 (xmm13), unsigned */
    GAME_FIX_PLACE( 0xa30644,
        "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01"
        "\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x41\x0f\x59\xc5\x33\xc0\x66\x41\x0f\x2f\xc1"
        "\x72\x19\xf2\x41\x0f\x5c\xc1\x66\x41\x0f\x2f\xc1\x73\x0d\x48\xb9\x00\x00\x00\x00\x00\x00\x00\x80"
        "\x48\x8b\xc1\xf2\x4c\x0f\x2c\xf0\x4c\x03\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x49\x49\xd1\xee\x33\xc0\xeb\x45" ),
    /* 0xa308cf: reserve: rdi = rcx * 1.5 (xmm13), unsigned */
    GAME_FIX_PLACE( 0xa308cf,
        "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01"
        "\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x41\x0f\x59\xc5\x33\xc0\xf2\x44\x0f\x10\x0d"
        "\x65\xf7\x70\x00\x66\x41\x0f\x2f\xc1\x72\x19\xf2\x41\x0f\x5c\xc1\x66\x41\x0f\x2f\xc1\x73\x0d\x48"
        "\xb9\x00\x00\x00\x00\x00\x00\x00\x80\x48\x8b\xc1\xf2\x48\x0f\x2c\xf8\x48\x03\xf8",
        "\x0f\x57\xc0\x48\x8d\x3c\x49\x48\xd1\xef\x33\xc0\xeb\x1d\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc"
        "\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xf2\x44\x0f\x10\x0d"
        "\x65\xf7\x70\x00\xeb\x26" ),
    /* 0xa30991: grow: rdi = rax * 1.5 (xmm13) */
    GAME_FIX_PLACE( 0xa30991,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x48\x0f\x2c\xf8",
        "\x0f\x57\xc0\x48\x8d\x3c\x40\x48\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xa5782d: grow: rbx = rax * 1.5 (xmm6) */
    GAME_FIX_PLACE( 0xa5782d,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd8",
        "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 0xa57aef: grow: rbx = rax * 1.5 (xmm9) */
    GAME_FIX_PLACE( 0xa57aef,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xd8",
        "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xa57ceb: grow: r15 = rcx * 1.5 (xmm9) */
    GAME_FIX_PLACE( 0xa57ceb,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x41\x0f\x59\xc1\xf2\x4c\x0f\x2c\xf8",
        "\x0f\x57\xc0\x4c\x8d\x3c\x49\x49\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xa580bd: grow: r12 = rax * 1.5 (xmm9) */
    GAME_FIX_PLACE( 0xa580bd,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x4c\x0f\x2c\xe0",
        "\x0f\x57\xc0\x4c\x8d\x24\x40\x49\xd1\xec\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xa58176: grow: rbx = rax * 1.5 (xmm9) */
    GAME_FIX_PLACE( 0xa58176,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xd8",
        "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xb7eb7a: grow: r12 = rax * 1.5 (xmm8) */
    GAME_FIX_PLACE( 0xb7eb7a,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xe0",
        "\x0f\x57\xc0\x4c\x8d\x24\x40\x49\xd1\xec\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xb7ec05: grow: r14 = rax * 1.5 (xmm8) */
    GAME_FIX_PLACE( 0xb7ec05,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xb7ecad: grow: r14 = rax * 1.5 (xmm8) */
    GAME_FIX_PLACE( 0xb7ecad,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xb7ed59: grow: r14 = rax * 1.5 (xmm8) */
    GAME_FIX_PLACE( 0xb7ed59,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xb7ee24: grow: r14 = rax * 1.5 (xmm8) */
    GAME_FIX_PLACE( 0xb7ee24,
        "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xf0",
        "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 0xb7ef7b: data: [rbp] = 4 x 1.0f from .rdata, not xmm6 */
    GAME_FIX_PLACE( 0xb7ef7b,
        "\xc7\x45\xe8\x00\x00\x80\x3f\xc7\x45\xec\x00\x00\x80\x3f\x0f\x57\xc0\x0f\x29\x45\xf0\x0f\x29\x75"
        "\x00\x0f\x29\x45\x10",
        "\x0f\x28\x05\x7e\x1a\x5c\x00\x0f\x29\x45\x00\x66\x0f\xd6\x45\xe8\x0f\x57\xc0\x0f\x29\x45\xf0\x0f"
        "\x29\x45\x10\x66\x90" ),
    /* 0x1140a00: 4 x 1.0f read by 0xb7ef7b, checked only */
    GAME_FIX_CHECK( 0x1140a00, "\x00\x00\x80\x3f\x00\x00\x80\x3f\x00\x00\x80\x3f\x00\x00\x80\x3f" ),
};

struct horizon_game_fix
{
    const char  *game;          /* as the log says it */
    const char  *exe;           /* the file's name, to say another build was not fixed */
    unsigned int time_date_stamp;
    unsigned int size_of_image;
    const char  *what;
    const struct horizon_game_fix_place *places;
    unsigned int count;
};

static const struct horizon_game_fix horizon_game_fixes[] =
{
    { "Mewgenics", "Mewgenics.exe", 0x6a9c51e5, 0x1574000,
      "arrays grow by 1.5 counted in integers, not by an xmm register",
      horizon_game_fix_mewgenics, sizeof(horizon_game_fix_mewgenics) / sizeof(horizon_game_fix_mewgenics[0]) },
};

enum horizon_game_fix_result
{
    HORIZON_GAME_FIX_NONE,      /* no game of the table: nothing said */
    HORIZON_GAME_FIX_APPLIED,
    HORIZON_GAME_FIX_REFUSED,   /* the game, not changed: line says why */
};

/* Fixes the image at base (size bytes mapped) if it is a game of the table:
 * name is its file's name (NULL when unknown), off the switch
 * (game-fix=0, game-fix-off.txt). line gets the [GAMEFIX] line to log. */
static inline enum horizon_game_fix_result horizon_game_fix_apply( unsigned char *base, size_t size, const char *name,
                                                                   unsigned int time_date_stamp,
                                                                   unsigned int size_of_image, int off,
                                                                   char *line, size_t line_size )
{
    unsigned int i, f, patched;

    for (f = 0; f < sizeof(horizon_game_fixes) / sizeof(horizon_game_fixes[0]); f++)
    {
        const struct horizon_game_fix *fix = &horizon_game_fixes[f];
        int known = time_date_stamp == fix->time_date_stamp && size_of_image == fix->size_of_image;

        if (!known && !(name && !strcasecmp( name, fix->exe ))) continue;
        if (!known)
        {
            snprintf( line, line_size, "[GAMEFIX] %s: not applied: another build of %s (TimeDateStamp %#x, "
                      "SizeOfImage %#x; the fix is for %#x, %#x)", fix->game, fix->exe, time_date_stamp,
                      size_of_image, fix->time_date_stamp, fix->size_of_image );
            return HORIZON_GAME_FIX_REFUSED;
        }
        if (off)
        {
            snprintf( line, line_size, "[GAMEFIX] %s: not applied: turned off (game-fix=0 in its settings or "
                      "game-fix-off.txt in its folder)", fix->game );
            return HORIZON_GAME_FIX_REFUSED;
        }
        /* every place first: one that differs leaves them all as they are */
        for (i = patched = 0; i < fix->count; i++)
        {
            const struct horizon_game_fix_place *place = &fix->places[i];

            if (place->rva > size || place->size > size - place->rva ||
                memcmp( base + place->rva, place->before, place->size ))
            {
                snprintf( line, line_size, "[GAMEFIX] %s: not applied: exe+%#x is not what the fix expects "
                          "(place %u of %u); nothing changed", fix->game, place->rva, i + 1, fix->count );
                return HORIZON_GAME_FIX_REFUSED;
            }
            if (place->after) patched++;
        }
        for (i = 0; i < fix->count; i++)
        {
            const struct horizon_game_fix_place *place = &fix->places[i];

            if (!place->after) continue;
            memcpy( base + place->rva, place->after, place->after_size );
            memset( base + place->rva + place->after_size, 0xcc, place->size - place->after_size );
        }
        snprintf( line, line_size, "[GAMEFIX] %s: %u/%u places patched (%s; game-fix=0 or game-fix-off.txt "
                  "turns it off)", fix->game, patched, patched, fix->what );
        return HORIZON_GAME_FIX_APPLIED;
    }
    return HORIZON_GAME_FIX_NONE;
}

#endif /* __WINE_HORIZON_GAME_FIX_H */
