/*
 * Game fixes in memory
 * instructions of a known game's image changed
 * after it is mapped and relocated, before its protections are set and before
 * any of its code has run (virtual.c, map_image_into_view). The file on the
 * card is never touched; FEX translates the changed code from the start, so
 * nothing it cached has to go.
 *
 * Mewgenics grows its arrays to the capacity times 1.5, a double it loads
 * into a callee-saved xmm register once before its loops and multiplies by at
 * each growth: cvtsi2sd, mulsd, cvttsd2si. Under FEX that register comes back
 * now and then as 0 or garbage (the cause still unknown): an array
 * "grown" to 2 that the game then writes past, or a reserve of gigabytes.
 * Where the count is a 32-bit value, zero-extended, 1.5x is exact in a double
 * and far below 2^63, and trunc(1.5x) is (3x) >> 1 for every such x:
 * lea d, [s + s*2]; shr d, 1 gives the same 64-bit result bit for bit
 * without reading the register at all. The reserves' unsigned conversion
 * (test, js, the 2^63 compare) never takes its other paths for such an x, so
 * the whole block becomes the same two instructions, eax = 0 as it left it,
 * and a jmp past the rest. One block writes 4 x 1.0f kept in xmm6 into an
 * object; it takes them from .rdata now.
 *
 * The first version fixed the 22 places of the four functions seen crashing; the next every one
 * of the game's places of that shape that a program proves the same
 * (scripts/mewgenics-gamefix-table.py, which writes the table below): the
 * multiplier holds 1.5 on every path to it, the count is below 2^32 on every
 * path, nothing jumps into a place, no relocation lies in one, no place is in
 * a prolog or in a function that can resume after a catch, and after each
 * place the flags and xmm0, the only state the replacement leaves different,
 * are written before anything reads them. Places where one of these is not
 * proven are left as they are (the program's report says why). Each place is
 * an rva and a pattern: the bytes it holds and the bytes it gets.
 *
 * The game's swf player, MovieClip::update,
 * adds dt to a frame accumulator and then steps one frame while it is at
 * least 1.0, with no bound on the steps; the main thread stood in that loop
 * for minutes. Its 20 bytes at exe+0x9a87bc now clamp the accumulator
 * to 60.0, a second of swf frames and a constant the game already keeps in
 * .rdata (checked too), on its way to memory: minsd in place of an 8-byte nop,
 * the xor moved after the store. Below 60 frames minsd leaves the value as it
 * was, so the game plays as before; past it, or NaN, a call steps 60 frames
 * and drops the rest. The generator runs the whole loop in unicorn, original
 * and fixed.
 *
 * The game keeps 2246 object pools,
 * each set up by an initializer of its own, and each takes its elements from a
 * chunk of addresses it reserves with VirtualAlloc(MEM_RESERVE) and commits a
 * page at a time; when the chunk is full it reserves the next and keeps them in
 * a list. The chunk is 1 GB, the immediate the initializer stores in the pool's
 * first field. On the PC a level holds 119 such reservations, 129 GB of
 * addresses for 5.8 GB of memory; the Switch gives a program 512 GB, and on a
 * level load one reserve of 1 GB was refused and the game, which never checks,
 * wrote at 8. The immediate is 64 MB in every initializer now: an
 * element is at most 11.5 KB, a commit three pages, so a chunk still holds
 * thousands; the growth takes the end of a chunk from the size the reserve
 * returns and nothing else reads that field (the generator proves both, and
 * runs the initializers, the growth past two chunks, a free and the sort of
 * the free lists in unicorn against the original).
 *
 * All or nothing: the image must have the build's TimeDateStamp and
 * SizeOfImage, and every place, and every byte checked only, must hold what
 * the table says it held, or not one byte is changed and the log says why.
 * The places are relative to the image's base, wherever it was mapped.
 */

#ifndef __WINE_HORIZON_GAME_FIX_H
#define __WINE_HORIZON_GAME_FIX_H

#include <stdio.h>
#include <string.h>
#include <strings.h>

struct horizon_game_fix_pattern
{
    unsigned int size;          /* bytes checked */
    unsigned int after_size;    /* bytes written; the rest of the place becomes int3, never reached */
    const char  *before;
    const char  *after;         /* NULL: checked only */
};

struct horizon_game_fix_place
{
    unsigned int rva;           /* from the image's base */
    unsigned int pattern;       /* in the fix's patterns */
};

#define GAME_FIX_PATTERN( before, after ) { sizeof(before) - 1, sizeof(after) - 1, before, after }
#define GAME_FIX_CHECK( before ) { sizeof(before) - 1, 0, before, NULL }

/* Mewgenics.exe: every growth by an xmm register proven the same in integers,
 * the block of 4 x 1.0f, the swf catch-up clamp, the constants they read,
 * checked only, and every pool's chunk */
/* BEGIN generated by scripts/mewgenics-gamefix-table.py from Mewgenics.exe (TimeDateStamp 0x6a9c51e5,
 * SHA-256 4127cd6a792ae528bca6f65a8873dd61789591937d87656c2b586a5e30eb77ea): 3261 places, 108 patterns; do not edit */
static const struct horizon_game_fix_pattern horizon_game_fix_mewgenics_patterns[] =
{
    /* 0: grow: rsi = rax * 1.5 (xmm6); 113 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x40\x48\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 1: grow: rdx = rax * 1.5 (xmm6); 71 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 2: grow: rbx = rax * 1.5 (xmm9); 14 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 3: grow: rbx = rax * 1.5 (xmm6); 99 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 4: grow: r14 = rax * 1.5 (xmm6); 52 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 5: grow: rdi = rax * 1.5 (xmm6); 182 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x40\x48\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 6: grow: r15 = rax * 1.5 (xmm6); 21 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x40\x49\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 7: grow: rdx = rcx * 1.5 (xmm6); 50 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 8: grow: rdx = rcx * 1.5 (xmm8); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 9: grow: r14 = rax * 1.5 (xmm10); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc2\xf2\x4c\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 10: grow: r15 = rax * 1.5 (xmm10); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc2\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x40\x49\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 11: grow: rdx = rcx * 1.5 (xmm9); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\x49\x8b\xce\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x49\x8b\xce\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 12: grow: rdx = rax * 1.5 (xmm6); 42 places */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 13: grow: rdx = rcx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc1\x48\x8b\xcf\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x48\x8d\x14\x49\x48\xd1\xea\x48\x8b\xcf\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 14: grow: rax = rax * 1.5 (xmm6); 5 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xc0",
                      "\x0f\x57\xc0\x48\x8d\x04\x40\x48\xd1\xe8\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 15: grow: rsi = rcx * 1.5 (xmm6); 4 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x49\x48\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 16: grow: rdi = rax * 1.5 (xmm8); 31 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x40\x48\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 17: grow: rdi = rcx * 1.5 (xmm6); 23 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x49\x48\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 18: grow: rbx = rax * 1.5 (xmm10); 7 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc2\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 19: grow: r15 = rax * 1.5 (xmm7); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc7\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x40\x49\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 20: grow: r14 = rax * 1.5 (xmm12); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc4\xf2\x4c\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 21: grow: r12 = rax * 1.5 (xmm6); 10 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xe0",
                      "\x0f\x57\xc0\x4c\x8d\x24\x40\x49\xd1\xec\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 22: grow: rdx = rax * 1.5 (xmm7); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc7\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 23: grow: r13 = rax * 1.5 (xmm6); 6 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xe8",
                      "\x0f\x57\xc0\x4c\x8d\x2c\x40\x49\xd1\xed\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 24: grow: rdi = rax * 1.5 (xmm7); 5 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc7\xf2\x48\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x40\x48\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 25: grow: rdx = r9 * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x49\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x4b\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 26: grow: rdx = r8 * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x49\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x4b\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 27: grow: rdx = rax * 1.5 (xmm6); 7 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xb8\x02\x00\x00\x00\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\xb8\x02\x00\x00\x00\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 28: grow: rdx = rcx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\x48\x8b\xce\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x48\x8b\xce\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 29: grow: rdx = rdx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc2\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x48\x8d\x14\x52\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 30: grow: rdx = r9 * 1.5 (xmm6); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x49\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x4b\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 31: grow: rbp = rax * 1.5 (xmm6); 56 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xe8",
                      "\x0f\x57\xc0\x48\x8d\x2c\x40\x48\xd1\xed\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 32: grow: rbx = rcx * 1.5 (xmm6); 29 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x49\x48\xd1\xeb\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 33: grow: rax = rcx * 1.5 (xmm10); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x41\x0f\x59\xc2\xf2\x48\x0f\x2c\xc0",
                      "\x0f\x57\xc0\x48\x8d\x04\x49\x48\xd1\xe8\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 34: grow: rax = rax * 1.5 (xmm10); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc2\xf2\x48\x0f\x2c\xc0",
                      "\x0f\x57\xc0\x48\x8d\x04\x40\x48\xd1\xe8\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 35: grow: rdx = rcx * 1.5 (xmm6); 8 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\x48\x8b\xcb\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x48\x8b\xcb\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 36: grow: rdx = r14 * 1.5 (xmm11); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x49\x0f\x2a\xc6\xf2\x41\x0f\x59\xc3\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x4b\x8d\x14\x76\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 37: grow: r12 = rax * 1.5 (xmm10); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc2\xf2\x4c\x0f\x2c\xe0",
                      "\x0f\x57\xc0\x4c\x8d\x24\x40\x49\xd1\xec\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 38: grow: rbx = rax * 1.5 (xmm12); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc4\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 39: grow: rsi = rax * 1.5 (xmm12); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc4\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x40\x48\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 40: grow: r15 = rax * 1.5 (xmm8); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x40\x49\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 41: grow: rdx = rax * 1.5 (xmm8); 10 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 42: grow: rdx = r14 * 1.5 (xmm8); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x49\x0f\x2a\xc6\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x4b\x8d\x14\x76\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 43: grow: rdx = r12 * 1.5 (xmm8); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x49\x0f\x2a\xc4\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x4b\x8d\x14\x64\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 44: grow: rdx = r9 * 1.5 (xmm8); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x49\x0f\x2a\xc1\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x4b\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 45: grow: rdx = rcx * 1.5 (xmm13); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x41\x0f\x59\xc5\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 46: grow: rdx = rcx * 1.5 (xmm7); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc7\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 47: grow: rdx = rcx * 1.5 (xmm6); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\x48\x8b\xcf\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x48\x8b\xcf\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 48: grow: rdi = rax * 1.5 (xmm13); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x48\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x40\x48\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 49: grow: r14 = rax * 1.5 (xmm13); 4 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x4c\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 50: grow: rbx = rax * 1.5 (xmm13); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 51: grow: rsi = rax * 1.5 (xmm13); 4 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x40\x48\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 52: grow: rdx = rax * 1.5 (xmm9); 9 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 53: grow: rdx = rdx * 1.5 (xmm9); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc2\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x52\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 54: grow: rdx = rcx * 1.5 (xmm9); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\x48\x8b\xce\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x48\x8b\xce\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 55: grow: rsi = rax * 1.5 (xmm8); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x40\x48\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 56: grow: rdx = rcx * 1.5 (xmm13); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\x48\x8b\xcf\xf2\x41\x0f\x59\xc5\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x48\x8b\xcf\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 57: grow: rdx = rax * 1.5 (xmm13); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc5\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 58: grow: rbx = rax * 1.5 (xmm8); 8 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 59: grow: r15 = rax * 1.5 (xmm9); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x40\x49\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 60: grow: rdx = r14 * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x49\x0f\x2a\xc6\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x4b\x8d\x14\x76\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 61: grow: rax = rax * 1.5 (xmm8); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xc0",
                      "\x0f\x57\xc0\x48\x8d\x04\x40\x48\xd1\xe8\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 62: grow: rdi = rax * 1.5 (xmm9); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x40\x48\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 63: grow: r15 = rdx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc2\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x52\x49\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 64: grow: rax = rax * 1.5 (xmm6); 7 places */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xc0",
                      "\x48\x8d\x04\x40\x48\xd1\xe8\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 65: grow: rax = rax * 1.5 (xmm9); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xc0",
                      "\x0f\x57\xc0\x48\x8d\x04\x40\x48\xd1\xe8\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 66: grow: rdx = rcx * 1.5 (xmm10); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x41\x0f\x59\xc2\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x49\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 67: grow: rdx = rdx * 1.5 (xmm10); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc2\xf2\x41\x0f\x59\xc2\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x52\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 68: grow: rdx = rax * 1.5 (xmm10); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc2\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 69: grow: rbx = rax * 1.5 (xmm6); 3 places */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd8",
                      "\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 70: grow: r14 = rdx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc2\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x52\x49\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 71: grow: rsi = rdx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc2\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x52\x48\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 72: grow: rbx = rax * 1.5 (xmm11); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc3\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 73: grow: rbx = rax * 1.5 (xmm7); 6 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc7\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 74: grow: rsi = rcx * 1.5 (xmm8); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x49\x48\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 75: grow: rdx = rax * 1.5 (xmm8); 2 places */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x48\x0f\x2c\xd0",
                      "\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 76: grow: rsi = rcx * 1.5 (xmm7); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc7\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x49\x48\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 77: grow: r14 = rax * 1.5 (xmm9); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x4c\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 78: grow: rax = rcx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xc0",
                      "\x0f\x57\xc0\x48\x8d\x04\x49\x48\xd1\xe8\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 79: grow: rsi = rax * 1.5 (xmm9); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x40\x48\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 80: grow: r13 = rax * 1.5 (xmm9); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x4c\x0f\x2c\xe8",
                      "\x0f\x57\xc0\x4c\x8d\x2c\x40\x49\xd1\xed\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 81: grow: rcx = rcx * 1.5 (xmm6); 2 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xc8",
                      "\x0f\x57\xc0\x48\x8d\x0c\x49\x48\xd1\xe9\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 82: grow: r15 = rcx * 1.5 (xmm6); 4 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x49\x49\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 83: grow: rcx = rcx * 1.5 (xmm6); 4 places */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xc8",
                      "\x48\x8d\x0c\x49\x48\xd1\xe9\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 84: grow: rdx = rdx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc2\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x52\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 85: grow: rbp = rcx * 1.5 (xmm7); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x0f\x59\xc7\xf2\x48\x0f\x2c\xe8",
                      "\x0f\x57\xc0\x48\x8d\x2c\x49\x48\xd1\xed\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 86: grow: rsi = rax * 1.5 (xmm7); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc7\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x40\x48\xd1\xee\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 87: grow: rdx = r8 * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x49\x0f\x2a\xc0\xb8\x02\x00\x00\x00\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\xb8\x02\x00\x00\x00\x4b\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 88: grow: rdx = rax * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc0\xb8\x02\x00\x00\x00\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x48\x8d\x14\x40\x48\xd1\xea\xb8\x02\x00\x00\x00\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 89: grow: rdx = rax * 1.5 (xmm11); 8 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc3\xf2\x48\x0f\x2c\xd0",
                      "\x0f\x57\xc0\x48\x8d\x14\x40\x48\xd1\xea\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 90: grow: rdx = rcx * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc1\x48\x8b\xce\xf2\x0f\x59\xc6\xf2\x48\x0f\x2c\xd0",
                      "\x48\x8d\x14\x49\x48\xd1\xea\x48\x8b\xce\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 91: grow: r15 = rax * 1.5 (xmm6); 1 place */
    GAME_FIX_PATTERN( "\xf2\x48\x0f\x2a\xc0\xf2\x0f\x59\xc6\xf2\x4c\x0f\x2c\xf8",
                      "\x4c\x8d\x3c\x40\x49\xd1\xef\x0f\x1f\x80\x00\x00\x00\x00" ),
    /* 92: grow: rsi = rax * 1.5 (xmm15); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc7\xf2\x48\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x48\x8d\x34\x40\x48\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 93: grow: rbx = rax * 1.5 (xmm15); 3 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc7\xf2\x48\x0f\x2c\xd8",
                      "\x0f\x57\xc0\x48\x8d\x1c\x40\x48\xd1\xeb\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 94: anim: MovieClip::update catches up at most 60 frames, acc = min(acc + dt, 60.0); 1 place */
    GAME_FIX_PATTERN( "\xf2\x0f\x58\x73\x30\x33\xf6\xf2\x0f\x11\x73\x30\x0f\x1f\x84\x00\x00\x00\x00\x00",
                      "\xf2\x0f\x58\x73\x30\xf2\x0f\x5d\x35\xc7\x75\x79\x00\xf2\x0f\x11\x73\x30\x33\xf6" ),
    /* 95: reserve: r14 = rcx * 1.5 (xmm6), unsigned; 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x0f\x59\xc6\x33\xc0\x66\x41\x0f\x2f\xc6\x72\x0f\xf2\x41\x0f\x5c\xc6\x66\x41\x0f\x2f\xc6\x73\x03\x49\x8b\xc6\xf2\x4c\x0f\x2c\xf0\x4c\x03\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x49\x49\xd1\xee\x33\xc0\xeb\x3a" ),
    /* 96: reserve: rdi = rcx * 1.5 (xmm6), unsigned; 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x0f\x59\xc6\x33\xc0\x66\x41\x0f\x2f\xc6\x72\x19\xf2\x41\x0f\x5c\xc6\x66\x41\x0f\x2f\xc6\x73\x0d\x48\xb9\x00\x00\x00\x00\x00\x00\x00\x80\x48\x8b\xc1\xf2\x48\x0f\x2c\xf8\x48\x03\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x49\x48\xd1\xef\x33\xc0\xeb\x44" ),
    /* 97: reserve: r14 = rcx * 1.5 (xmm13), unsigned; 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x41\x0f\x59\xc5\x33\xc0\x66\x41\x0f\x2f\xc1\x72\x19\xf2\x41\x0f\x5c\xc1\x66\x41\x0f\x2f\xc1\x73\x0d\x48\xb9\x00\x00\x00\x00\x00\x00\x00\x80\x48\x8b\xc1\xf2\x4c\x0f\x2c\xf0\x4c\x03\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x49\x49\xd1\xee\x33\xc0\xeb\x45" ),
    /* 98: reserve: rdi = rcx * 1.5 (xmm13), unsigned, keeps a load; 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\x48\x85\xc9\x78\x07\xf2\x48\x0f\x2a\xc1\xeb\x15\x48\x8b\xc1\x48\xd1\xe8\x83\xe1\x01\x48\x0b\xc1\xf2\x48\x0f\x2a\xc0\xf2\x0f\x58\xc0\xf2\x41\x0f\x59\xc5\x33\xc0\xf2\x44\x0f\x10\x0d\x65\xf7\x70\x00\x66\x41\x0f\x2f\xc1\x72\x19\xf2\x41\x0f\x5c\xc1\x66\x41\x0f\x2f\xc1\x73\x0d\x48\xb9\x00\x00\x00\x00\x00\x00\x00\x80\x48\x8b\xc1\xf2\x48\x0f\x2c\xf8\x48\x03\xf8",
                      "\x0f\x57\xc0\x48\x8d\x3c\x49\x48\xd1\xef\x33\xc0\xeb\x1d\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xcc\xf2\x44\x0f\x10\x0d\x65\xf7\x70\x00\xeb\x26" ),
    /* 99: grow: r15 = rcx * 1.5 (xmm9); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc1\xf2\x41\x0f\x59\xc1\xf2\x4c\x0f\x2c\xf8",
                      "\x0f\x57\xc0\x4c\x8d\x3c\x49\x49\xd1\xef\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 100: grow: r12 = rax * 1.5 (xmm9); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc1\xf2\x4c\x0f\x2c\xe0",
                      "\x0f\x57\xc0\x4c\x8d\x24\x40\x49\xd1\xec\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 101: grow: r12 = rax * 1.5 (xmm8); 1 place */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xe0",
                      "\x0f\x57\xc0\x4c\x8d\x24\x40\x49\xd1\xec\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 102: grow: r14 = rax * 1.5 (xmm8); 4 places */
    GAME_FIX_PATTERN( "\x0f\x57\xc0\xf2\x48\x0f\x2a\xc0\xf2\x41\x0f\x59\xc0\xf2\x4c\x0f\x2c\xf0",
                      "\x0f\x57\xc0\x4c\x8d\x34\x40\x49\xd1\xee\x0f\x1f\x84\x00\x00\x00\x00\x00" ),
    /* 103: data: [rbp] = 4 x 1.0f from .rdata, not xmm6; 1 place */
    GAME_FIX_PATTERN( "\xc7\x45\xe8\x00\x00\x80\x3f\xc7\x45\xec\x00\x00\x80\x3f\x0f\x57\xc0\x0f\x29\x45\xf0\x0f\x29\x75\x00\x0f\x29\x45\x10",
                      "\x0f\x28\x05\x7e\x1a\x5c\x00\x0f\x29\x45\x00\x66\x0f\xd6\x45\xe8\x0f\x57\xc0\x0f\x29\x45\xf0\x0f\x29\x45\x10\x66\x90" ),
    /* 104: checked only: a constant read by exe+0x9a87bc; 1 place */
    GAME_FIX_CHECK( "\x00\x00\x00\x00\x00\x00\x4e\x40" ),
    /* 105: checked only: a constant read by exe+0xa308cf; 1 place */
    GAME_FIX_CHECK( "\x00\x00\x00\x00\x00\x00\xe0\x43" ),
    /* 106: checked only: a constant read by exe+0xb7ef7b; 1 place */
    GAME_FIX_CHECK( "\x00\x00\x80\x3f\x00\x00\x80\x3f\x00\x00\x80\x3f\x00\x00\x80\x3f" ),
    /* 107: pool: a chunk of 64 MB reserved at a time, not 1 GB; 2246 places */
    GAME_FIX_PATTERN( "\x00\x00\x00\x40",
                      "\x00\x00\x00\x04" ),
};

static const struct horizon_game_fix_place horizon_game_fix_mewgenics[] =
{
    { 0x1022, 107 }, { 0x1062, 107 }, { 0x10a2, 107 }, { 0x10e2, 107 }, { 0x1122, 107 }, { 0x1162, 107 },
    { 0x11a2, 107 }, { 0x11e2, 107 }, { 0x1222, 107 }, { 0x1262, 107 }, { 0x12a2, 107 }, { 0x12e2, 107 },
    { 0x1322, 107 }, { 0x1362, 107 }, { 0x13a2, 107 }, { 0x13e2, 107 }, { 0x1422, 107 }, { 0x1462, 107 },
    { 0x14a2, 107 }, { 0x14e2, 107 }, { 0x1522, 107 }, { 0x1562, 107 }, { 0x15a2, 107 }, { 0x15e2, 107 },
    { 0x1622, 107 }, { 0x1662, 107 }, { 0x16a2, 107 }, { 0x16e2, 107 }, { 0x1722, 107 }, { 0x1762, 107 },
    { 0x17a2, 107 }, { 0x17e2, 107 }, { 0x1822, 107 }, { 0x1862, 107 }, { 0x18a2, 107 }, { 0x18e2, 107 },
    { 0x1922, 107 }, { 0x1962, 107 }, { 0x19a2, 107 }, { 0x19e2, 107 }, { 0x1a22, 107 }, { 0x1a62, 107 },
    { 0x1aa2, 107 }, { 0x1ae2, 107 }, { 0x1b22, 107 }, { 0x1b62, 107 }, { 0x1ba2, 107 }, { 0x1be2, 107 },
    { 0x1c22, 107 }, { 0x1c62, 107 }, { 0x1ca2, 107 }, { 0x1ce2, 107 }, { 0x1d22, 107 }, { 0x1d62, 107 },
    { 0x1da2, 107 }, { 0x1de2, 107 }, { 0x1e22, 107 }, { 0x1e62, 107 }, { 0x1ea2, 107 }, { 0x1ee2, 107 },
    { 0x1f22, 107 }, { 0x1f62, 107 }, { 0x1fa2, 107 }, { 0x1fe2, 107 }, { 0x2022, 107 }, { 0x2062, 107 },
    { 0x20a2, 107 }, { 0x20e2, 107 }, { 0x2122, 107 }, { 0x2162, 107 }, { 0x21a2, 107 }, { 0x21e2, 107 },
    { 0x2222, 107 }, { 0x2262, 107 }, { 0x22a2, 107 }, { 0x22e2, 107 }, { 0x2322, 107 }, { 0x2362, 107 },
    { 0x23a2, 107 }, { 0x23e2, 107 }, { 0x2422, 107 }, { 0x2462, 107 }, { 0x24a2, 107 }, { 0x24e2, 107 },
    { 0x2522, 107 }, { 0x2562, 107 }, { 0x25a2, 107 }, { 0x25e2, 107 }, { 0x2622, 107 }, { 0x2662, 107 },
    { 0x26a2, 107 }, { 0x26e2, 107 }, { 0x2722, 107 }, { 0x2762, 107 }, { 0x27a2, 107 }, { 0x27e2, 107 },
    { 0x2822, 107 }, { 0x2862, 107 }, { 0x28a2, 107 }, { 0x28e2, 107 }, { 0x2922, 107 }, { 0x2962, 107 },
    { 0x29a2, 107 }, { 0x29e2, 107 }, { 0x2a22, 107 }, { 0x2a62, 107 }, { 0x2aa2, 107 }, { 0x2ae2, 107 },
    { 0x2b22, 107 }, { 0x2b62, 107 }, { 0x2ba2, 107 }, { 0x2be2, 107 }, { 0x2c22, 107 }, { 0x2c62, 107 },
    { 0x2ca2, 107 }, { 0x2ce2, 107 }, { 0x2d22, 107 }, { 0x2d62, 107 }, { 0x2da2, 107 }, { 0x2de2, 107 },
    { 0x2e22, 107 }, { 0x2e62, 107 }, { 0x2ea2, 107 }, { 0x2ee2, 107 }, { 0x2f22, 107 }, { 0x2f62, 107 },
    { 0x2fa2, 107 }, { 0x2fe2, 107 }, { 0x3022, 107 }, { 0x3062, 107 }, { 0x30a2, 107 }, { 0x30e2, 107 },
    { 0x3122, 107 }, { 0x3162, 107 }, { 0x31a2, 107 }, { 0x31e2, 107 }, { 0x3222, 107 }, { 0x3262, 107 },
    { 0x32a2, 107 }, { 0x32e2, 107 }, { 0x3322, 107 }, { 0x3362, 107 }, { 0x33a2, 107 }, { 0x33e2, 107 },
    { 0x3422, 107 }, { 0x3462, 107 }, { 0x34a2, 107 }, { 0x34e2, 107 }, { 0x3522, 107 }, { 0x3562, 107 },
    { 0x35a2, 107 }, { 0x35e2, 107 }, { 0x3622, 107 }, { 0x3662, 107 }, { 0x36a2, 107 }, { 0x36e2, 107 },
    { 0x3722, 107 }, { 0x3762, 107 }, { 0x37a2, 107 }, { 0x37e2, 107 }, { 0x3822, 107 }, { 0x3862, 107 },
    { 0x38a2, 107 }, { 0x38e2, 107 }, { 0x3922, 107 }, { 0x3962, 107 }, { 0x39a2, 107 }, { 0x39e2, 107 },
    { 0x3a22, 107 }, { 0x3a62, 107 }, { 0x3aa2, 107 }, { 0x3ae2, 107 }, { 0x3b22, 107 }, { 0x3b62, 107 },
    { 0x3ba2, 107 }, { 0x3be2, 107 }, { 0x3c22, 107 }, { 0x3c62, 107 }, { 0x3ca2, 107 }, { 0x3ce2, 107 },
    { 0x3d22, 107 }, { 0x3d62, 107 }, { 0x3da2, 107 }, { 0x3de2, 107 }, { 0x3e22, 107 }, { 0x3e62, 107 },
    { 0x3ea2, 107 }, { 0x3ee2, 107 }, { 0x3f22, 107 }, { 0x3f62, 107 }, { 0x3fa2, 107 }, { 0x3fe2, 107 },
    { 0x4022, 107 }, { 0x4062, 107 }, { 0x40a2, 107 }, { 0x40e2, 107 }, { 0x4122, 107 }, { 0x4162, 107 },
    { 0x41a2, 107 }, { 0x41e2, 107 }, { 0x4222, 107 }, { 0x4262, 107 }, { 0x42a2, 107 }, { 0x42e2, 107 },
    { 0x4322, 107 }, { 0x4362, 107 }, { 0x43a2, 107 }, { 0x43e2, 107 }, { 0x4422, 107 }, { 0x4462, 107 },
    { 0x44a2, 107 }, { 0x44e2, 107 }, { 0x4522, 107 }, { 0x4562, 107 }, { 0x45a2, 107 }, { 0x45e2, 107 },
    { 0x4622, 107 }, { 0x4662, 107 }, { 0x46a2, 107 }, { 0x46e2, 107 }, { 0x4722, 107 }, { 0x4762, 107 },
    { 0x47a2, 107 }, { 0x47e2, 107 }, { 0x4822, 107 }, { 0x4862, 107 }, { 0x48a2, 107 }, { 0x48e2, 107 },
    { 0x4922, 107 }, { 0x4962, 107 }, { 0x49a2, 107 }, { 0x49e2, 107 }, { 0x4a22, 107 }, { 0x4a62, 107 },
    { 0x4aa2, 107 }, { 0x4ae2, 107 }, { 0x4b22, 107 }, { 0x4b62, 107 }, { 0x4ba2, 107 }, { 0x4be2, 107 },
    { 0x4c22, 107 }, { 0x4c62, 107 }, { 0x4ca2, 107 }, { 0x4ce2, 107 }, { 0x4d22, 107 }, { 0x4d62, 107 },
    { 0x4da2, 107 }, { 0x4de2, 107 }, { 0x4e22, 107 }, { 0x4e62, 107 }, { 0x4ea2, 107 }, { 0x4ee2, 107 },
    { 0x4f22, 107 }, { 0x4f62, 107 }, { 0x4fa2, 107 }, { 0x4fe2, 107 }, { 0x5022, 107 }, { 0x5062, 107 },
    { 0x50a2, 107 }, { 0x50e2, 107 }, { 0x5122, 107 }, { 0x5162, 107 }, { 0x51a2, 107 }, { 0x51e2, 107 },
    { 0x5222, 107 }, { 0x5262, 107 }, { 0x52a2, 107 }, { 0x52e2, 107 }, { 0x5322, 107 }, { 0x5362, 107 },
    { 0x53a2, 107 }, { 0x53e2, 107 }, { 0x5422, 107 }, { 0x5462, 107 }, { 0x54a2, 107 }, { 0x54e2, 107 },
    { 0x5522, 107 }, { 0x5562, 107 }, { 0x55a2, 107 }, { 0x55e2, 107 }, { 0x5622, 107 }, { 0x5662, 107 },
    { 0x56a2, 107 }, { 0x56e2, 107 }, { 0x5722, 107 }, { 0x5762, 107 }, { 0x57a2, 107 }, { 0x57e2, 107 },
    { 0x5822, 107 }, { 0x5862, 107 }, { 0x58a2, 107 }, { 0x58e2, 107 }, { 0x5922, 107 }, { 0x5962, 107 },
    { 0x59a2, 107 }, { 0x59e2, 107 }, { 0x5a22, 107 }, { 0x5a62, 107 }, { 0x5aa2, 107 }, { 0x5ae2, 107 },
    { 0x5b22, 107 }, { 0x5b62, 107 }, { 0x5ba2, 107 }, { 0x5be2, 107 }, { 0x5c22, 107 }, { 0x5c62, 107 },
    { 0x5ca2, 107 }, { 0x5ce2, 107 }, { 0x5d22, 107 }, { 0x5d62, 107 }, { 0x5da2, 107 }, { 0x5de2, 107 },
    { 0x5e22, 107 }, { 0x5e62, 107 }, { 0x5ea2, 107 }, { 0x5ee2, 107 }, { 0x5f22, 107 }, { 0x5f62, 107 },
    { 0x5fa2, 107 }, { 0x5fe2, 107 }, { 0x6022, 107 }, { 0x6062, 107 }, { 0x60a2, 107 }, { 0x60e2, 107 },
    { 0x6122, 107 }, { 0x6162, 107 }, { 0x61a2, 107 }, { 0x61e2, 107 }, { 0x6222, 107 }, { 0x6262, 107 },
    { 0x62a2, 107 }, { 0x62e2, 107 }, { 0x6322, 107 }, { 0x6362, 107 }, { 0x63a2, 107 }, { 0x63e2, 107 },
    { 0x6422, 107 }, { 0x6462, 107 }, { 0x64a2, 107 }, { 0x64e2, 107 }, { 0x6522, 107 }, { 0x6562, 107 },
    { 0x65a2, 107 }, { 0x65e2, 107 }, { 0x6622, 107 }, { 0x6662, 107 }, { 0x66a2, 107 }, { 0x66e2, 107 },
    { 0x6722, 107 }, { 0x6762, 107 }, { 0x67a2, 107 }, { 0x67e2, 107 }, { 0x6822, 107 }, { 0x6862, 107 },
    { 0x68a2, 107 }, { 0x68e2, 107 }, { 0x6922, 107 }, { 0x6962, 107 }, { 0x69a2, 107 }, { 0x69e2, 107 },
    { 0x6a22, 107 }, { 0x6a62, 107 }, { 0x6aa2, 107 }, { 0x6ae2, 107 }, { 0x6b22, 107 }, { 0x6b62, 107 },
    { 0x6ba2, 107 }, { 0x6be2, 107 }, { 0x6c22, 107 }, { 0x6c62, 107 }, { 0x6ca2, 107 }, { 0x6ce2, 107 },
    { 0x6d22, 107 }, { 0x6d62, 107 }, { 0x6da2, 107 }, { 0x6de2, 107 }, { 0x6e22, 107 }, { 0x6e62, 107 },
    { 0x6ea2, 107 }, { 0x6ee2, 107 }, { 0x6f22, 107 }, { 0x6f62, 107 }, { 0x6fa2, 107 }, { 0x6fe2, 107 },
    { 0x7022, 107 }, { 0x7062, 107 }, { 0x70a2, 107 }, { 0x70e2, 107 }, { 0x7122, 107 }, { 0x7162, 107 },
    { 0x71a2, 107 }, { 0x71e2, 107 }, { 0x7222, 107 }, { 0x7262, 107 }, { 0x72a2, 107 }, { 0x72e2, 107 },
    { 0x7322, 107 }, { 0x7362, 107 }, { 0x73a2, 107 }, { 0x73e2, 107 }, { 0x7422, 107 }, { 0x7462, 107 },
    { 0x74a2, 107 }, { 0x74e2, 107 }, { 0x7522, 107 }, { 0x7562, 107 }, { 0x75a2, 107 }, { 0x75e2, 107 },
    { 0x7622, 107 }, { 0x7662, 107 }, { 0x76a2, 107 }, { 0x76e2, 107 }, { 0x7722, 107 }, { 0x7762, 107 },
    { 0x77a2, 107 }, { 0x77e2, 107 }, { 0x7822, 107 }, { 0x7862, 107 }, { 0x78a2, 107 }, { 0x78e2, 107 },
    { 0x7922, 107 }, { 0x7962, 107 }, { 0x79a2, 107 }, { 0x79e2, 107 }, { 0x7a22, 107 }, { 0x7a62, 107 },
    { 0x7aa2, 107 }, { 0x7ae2, 107 }, { 0x7b22, 107 }, { 0x7b62, 107 }, { 0x7ba2, 107 }, { 0x7be2, 107 },
    { 0x7c22, 107 }, { 0x7c62, 107 }, { 0x7ca2, 107 }, { 0x7ce2, 107 }, { 0x7d22, 107 }, { 0x7d62, 107 },
    { 0x7da2, 107 }, { 0x7de2, 107 }, { 0x7e22, 107 }, { 0x7e62, 107 }, { 0x7ea2, 107 }, { 0x7ee2, 107 },
    { 0x7f22, 107 }, { 0x7f62, 107 }, { 0x7fa2, 107 }, { 0x7fe2, 107 }, { 0x8022, 107 }, { 0x8062, 107 },
    { 0x80a2, 107 }, { 0x80e2, 107 }, { 0x8122, 107 }, { 0x8162, 107 }, { 0x81a2, 107 }, { 0x81e2, 107 },
    { 0x8222, 107 }, { 0x8262, 107 }, { 0x82a2, 107 }, { 0x82e2, 107 }, { 0x8322, 107 }, { 0x8362, 107 },
    { 0x83a2, 107 }, { 0x83e2, 107 }, { 0x8422, 107 }, { 0x8462, 107 }, { 0x84a2, 107 }, { 0x84e2, 107 },
    { 0x8522, 107 }, { 0x8562, 107 }, { 0x85a2, 107 }, { 0x85e2, 107 }, { 0x8622, 107 }, { 0x8662, 107 },
    { 0x86a2, 107 }, { 0x86e2, 107 }, { 0x8722, 107 }, { 0x8762, 107 }, { 0x87a2, 107 }, { 0x87e2, 107 },
    { 0x8822, 107 }, { 0x8862, 107 }, { 0x88a2, 107 }, { 0x88e2, 107 }, { 0x8922, 107 }, { 0x8962, 107 },
    { 0x89a2, 107 }, { 0x89e2, 107 }, { 0x8a22, 107 }, { 0x8a62, 107 }, { 0x8aa2, 107 }, { 0x8ae2, 107 },
    { 0x8b22, 107 }, { 0x8b62, 107 }, { 0x8ba2, 107 }, { 0x8be2, 107 }, { 0x8c22, 107 }, { 0x8c62, 107 },
    { 0x8ca2, 107 }, { 0x8ce2, 107 }, { 0x8d22, 107 }, { 0x8d62, 107 }, { 0x8da2, 107 }, { 0x8de2, 107 },
    { 0x8e22, 107 }, { 0x8e62, 107 }, { 0x8ea2, 107 }, { 0x8ee2, 107 }, { 0x8f22, 107 }, { 0x8f62, 107 },
    { 0x8fa2, 107 }, { 0x8fe2, 107 }, { 0x9022, 107 }, { 0x9062, 107 }, { 0x90a2, 107 }, { 0x90e2, 107 },
    { 0x9122, 107 }, { 0x9162, 107 }, { 0x91a2, 107 }, { 0x91e2, 107 }, { 0x9222, 107 }, { 0x9262, 107 },
    { 0x92a2, 107 }, { 0x92e2, 107 }, { 0x9322, 107 }, { 0x9362, 107 }, { 0x93a2, 107 }, { 0x93e2, 107 },
    { 0x9422, 107 }, { 0x9462, 107 }, { 0x94a2, 107 }, { 0x94e2, 107 }, { 0x9522, 107 }, { 0x9562, 107 },
    { 0x95a2, 107 }, { 0x95e2, 107 }, { 0x9622, 107 }, { 0x9662, 107 }, { 0x96a2, 107 }, { 0x96e2, 107 },
    { 0x9722, 107 }, { 0x9762, 107 }, { 0x97a2, 107 }, { 0x97e2, 107 }, { 0x9822, 107 }, { 0x9862, 107 },
    { 0x98a2, 107 }, { 0x98e2, 107 }, { 0x9922, 107 }, { 0x9962, 107 }, { 0x99a2, 107 }, { 0x99e2, 107 },
    { 0x9a22, 107 }, { 0x9a62, 107 }, { 0x9aa2, 107 }, { 0x9ae2, 107 }, { 0x9b22, 107 }, { 0x9b62, 107 },
    { 0x9ba2, 107 }, { 0x9be2, 107 }, { 0x9c22, 107 }, { 0x9c62, 107 }, { 0x9ca2, 107 }, { 0x9ce2, 107 },
    { 0x9d22, 107 }, { 0x9d62, 107 }, { 0x9da2, 107 }, { 0x9de2, 107 }, { 0x9e22, 107 }, { 0x9e62, 107 },
    { 0x9ea2, 107 }, { 0x9ee2, 107 }, { 0x9f22, 107 }, { 0x9f62, 107 }, { 0x9fa2, 107 }, { 0x9fe2, 107 },
    { 0xa022, 107 }, { 0xa062, 107 }, { 0xa0a2, 107 }, { 0xa0e2, 107 }, { 0xa122, 107 }, { 0xa162, 107 },
    { 0xa1a2, 107 }, { 0xa1e2, 107 }, { 0xa222, 107 }, { 0xa262, 107 }, { 0xa2a2, 107 }, { 0xa2e2, 107 },
    { 0xa322, 107 }, { 0xa362, 107 }, { 0xa3a2, 107 }, { 0xa3e2, 107 }, { 0xa422, 107 }, { 0xa462, 107 },
    { 0xa4a2, 107 }, { 0xa4e2, 107 }, { 0xa522, 107 }, { 0xa562, 107 }, { 0xa5a2, 107 }, { 0xa5e2, 107 },
    { 0xa622, 107 }, { 0xa662, 107 }, { 0xa6a2, 107 }, { 0xa6e2, 107 }, { 0xa722, 107 }, { 0xa762, 107 },
    { 0xa7a2, 107 }, { 0xa7e2, 107 }, { 0xa822, 107 }, { 0xa862, 107 }, { 0xa8a2, 107 }, { 0xa8e2, 107 },
    { 0xa922, 107 }, { 0xa962, 107 }, { 0xa9a2, 107 }, { 0xa9e2, 107 }, { 0xaa22, 107 }, { 0xaa62, 107 },
    { 0xaaa2, 107 }, { 0xaae2, 107 }, { 0xab22, 107 }, { 0xab62, 107 }, { 0xaba2, 107 }, { 0xabe2, 107 },
    { 0xac22, 107 }, { 0xac62, 107 }, { 0xaca2, 107 }, { 0xace2, 107 }, { 0xad22, 107 }, { 0xad62, 107 },
    { 0xada2, 107 }, { 0xade2, 107 }, { 0xae22, 107 }, { 0xae62, 107 }, { 0xaea2, 107 }, { 0xaee2, 107 },
    { 0xaf22, 107 }, { 0xaf62, 107 }, { 0xafa2, 107 }, { 0xafe2, 107 }, { 0xb022, 107 }, { 0xb062, 107 },
    { 0xb0a2, 107 }, { 0xb0e2, 107 }, { 0xb122, 107 }, { 0xb162, 107 }, { 0xb1a2, 107 }, { 0xb1e2, 107 },
    { 0xb222, 107 }, { 0xb262, 107 }, { 0xb2a2, 107 }, { 0xb2e2, 107 }, { 0xb322, 107 }, { 0xb362, 107 },
    { 0xb3a2, 107 }, { 0xb3e2, 107 }, { 0xb422, 107 }, { 0xb462, 107 }, { 0xb4a2, 107 }, { 0xb4e2, 107 },
    { 0xb522, 107 }, { 0xb562, 107 }, { 0xb5a2, 107 }, { 0xb5e2, 107 }, { 0xb622, 107 }, { 0xb662, 107 },
    { 0xb6a2, 107 }, { 0xb6e2, 107 }, { 0xb722, 107 }, { 0xb762, 107 }, { 0xb7a2, 107 }, { 0xb7e2, 107 },
    { 0xb822, 107 }, { 0xb862, 107 }, { 0xb8a2, 107 }, { 0xb8e2, 107 }, { 0xb922, 107 }, { 0xb962, 107 },
    { 0xb9a2, 107 }, { 0xb9e2, 107 }, { 0xba22, 107 }, { 0xba62, 107 }, { 0xbaa2, 107 }, { 0xbae2, 107 },
    { 0xbb22, 107 }, { 0xbb62, 107 }, { 0xbba2, 107 }, { 0xbbe2, 107 }, { 0xbc22, 107 }, { 0xbc62, 107 },
    { 0xbca2, 107 }, { 0xbce2, 107 }, { 0xbd22, 107 }, { 0xbd62, 107 }, { 0xbda2, 107 }, { 0xbde2, 107 },
    { 0xbe22, 107 }, { 0xbe62, 107 }, { 0xbea2, 107 }, { 0xbee2, 107 }, { 0xbf22, 107 }, { 0xbf62, 107 },
    { 0xbfa2, 107 }, { 0xbfe2, 107 }, { 0xc022, 107 }, { 0xc062, 107 }, { 0xc0a2, 107 }, { 0xc0e2, 107 },
    { 0xc122, 107 }, { 0xc162, 107 }, { 0xc1a2, 107 }, { 0xc1e2, 107 }, { 0xc222, 107 }, { 0xc262, 107 },
    { 0xc2a2, 107 }, { 0xc2e2, 107 }, { 0xc322, 107 }, { 0xc362, 107 }, { 0xc3a2, 107 }, { 0xc3e2, 107 },
    { 0xc422, 107 }, { 0xc462, 107 }, { 0xc4a2, 107 }, { 0xc4e2, 107 }, { 0xc522, 107 }, { 0xc562, 107 },
    { 0xc5a2, 107 }, { 0xc5e2, 107 }, { 0xc622, 107 }, { 0xc662, 107 }, { 0xc6a2, 107 }, { 0xc6e2, 107 },
    { 0xc722, 107 }, { 0xc762, 107 }, { 0xc7a2, 107 }, { 0xc7e2, 107 }, { 0xc822, 107 }, { 0xc862, 107 },
    { 0xc8a2, 107 }, { 0xc8e2, 107 }, { 0xc922, 107 }, { 0xc962, 107 }, { 0xc9a2, 107 }, { 0xc9e2, 107 },
    { 0xca22, 107 }, { 0xca62, 107 }, { 0xcaa2, 107 }, { 0xcae2, 107 }, { 0xcb22, 107 }, { 0xcb62, 107 },
    { 0xcba2, 107 }, { 0xcbe2, 107 }, { 0xcc22, 107 }, { 0xcc62, 107 }, { 0xcca2, 107 }, { 0xcce2, 107 },
    { 0xcd22, 107 }, { 0xcd62, 107 }, { 0xcda2, 107 }, { 0xcde2, 107 }, { 0xce22, 107 }, { 0xce62, 107 },
    { 0xcea2, 107 }, { 0xcee2, 107 }, { 0xcf22, 107 }, { 0xcf62, 107 }, { 0xcfa2, 107 }, { 0xcfe2, 107 },
    { 0xd022, 107 }, { 0xd062, 107 }, { 0xd0a2, 107 }, { 0xd0e2, 107 }, { 0xd122, 107 }, { 0xd162, 107 },
    { 0xd1a2, 107 }, { 0xd1e2, 107 }, { 0xd222, 107 }, { 0xd262, 107 }, { 0xd2a2, 107 }, { 0xd2e2, 107 },
    { 0xd322, 107 }, { 0xd362, 107 }, { 0xd3a2, 107 }, { 0xd3e2, 107 }, { 0xd422, 107 }, { 0xd462, 107 },
    { 0xd4a2, 107 }, { 0xd4e2, 107 }, { 0xd522, 107 }, { 0xd562, 107 }, { 0xd5a2, 107 }, { 0xd5e2, 107 },
    { 0xd622, 107 }, { 0xd662, 107 }, { 0xd6a2, 107 }, { 0xd6e2, 107 }, { 0xd722, 107 }, { 0xd762, 107 },
    { 0xd7a2, 107 }, { 0xd7e2, 107 }, { 0xd822, 107 }, { 0xd862, 107 }, { 0xd8a2, 107 }, { 0xd8e2, 107 },
    { 0xd922, 107 }, { 0xd962, 107 }, { 0xd9a2, 107 }, { 0xd9e2, 107 }, { 0xda22, 107 }, { 0xda62, 107 },
    { 0xdaa2, 107 }, { 0xdae2, 107 }, { 0xdb22, 107 }, { 0xdb62, 107 }, { 0xdba2, 107 }, { 0xdbe2, 107 },
    { 0xdc22, 107 }, { 0xdc62, 107 }, { 0xdca2, 107 }, { 0xdce2, 107 }, { 0xdd22, 107 }, { 0xdd62, 107 },
    { 0xdda2, 107 }, { 0xdde2, 107 }, { 0xde22, 107 }, { 0xde62, 107 }, { 0xdea2, 107 }, { 0xdee2, 107 },
    { 0xdf22, 107 }, { 0xdf62, 107 }, { 0xdfa2, 107 }, { 0xdfe2, 107 }, { 0xe022, 107 }, { 0xe062, 107 },
    { 0xe0a2, 107 }, { 0xe0e2, 107 }, { 0xe122, 107 }, { 0xe162, 107 }, { 0xe1a2, 107 }, { 0xe1e2, 107 },
    { 0xe222, 107 }, { 0xe262, 107 }, { 0xe2a2, 107 }, { 0xe2e2, 107 }, { 0xe322, 107 }, { 0xe362, 107 },
    { 0xe3a2, 107 }, { 0xe3e2, 107 }, { 0xe422, 107 }, { 0xe462, 107 }, { 0xe4a2, 107 }, { 0xe4e2, 107 },
    { 0xe522, 107 }, { 0xe562, 107 }, { 0xe5a2, 107 }, { 0xe5e2, 107 }, { 0xe622, 107 }, { 0xe662, 107 },
    { 0xe6a2, 107 }, { 0xe6e2, 107 }, { 0xe722, 107 }, { 0xe762, 107 }, { 0xe7a2, 107 }, { 0xe7e2, 107 },
    { 0xe822, 107 }, { 0xe862, 107 }, { 0xe8a2, 107 }, { 0xe8e2, 107 }, { 0xe922, 107 }, { 0xe962, 107 },
    { 0xe9a2, 107 }, { 0xe9e2, 107 }, { 0xea22, 107 }, { 0xea62, 107 }, { 0xeaa2, 107 }, { 0xeae2, 107 },
    { 0xeb22, 107 }, { 0xeb62, 107 }, { 0xeba2, 107 }, { 0xebe2, 107 }, { 0xec22, 107 }, { 0xec62, 107 },
    { 0xeca2, 107 }, { 0xece2, 107 }, { 0xed22, 107 }, { 0xed62, 107 }, { 0xeda2, 107 }, { 0xede2, 107 },
    { 0xee22, 107 }, { 0xee62, 107 }, { 0xeea2, 107 }, { 0xeee2, 107 }, { 0xef22, 107 }, { 0xef62, 107 },
    { 0xefa2, 107 }, { 0xefe2, 107 }, { 0xf022, 107 }, { 0xf062, 107 }, { 0xf0a2, 107 }, { 0xf0e2, 107 },
    { 0xf122, 107 }, { 0xf162, 107 }, { 0xf1a2, 107 }, { 0xf1e2, 107 }, { 0xf222, 107 }, { 0xf262, 107 },
    { 0xf2a2, 107 }, { 0xf2e2, 107 }, { 0xf322, 107 }, { 0xf362, 107 }, { 0xf3a2, 107 }, { 0xf3e2, 107 },
    { 0xf422, 107 }, { 0xf462, 107 }, { 0xf4a2, 107 }, { 0xf4e2, 107 }, { 0xf522, 107 }, { 0xf562, 107 },
    { 0xf5a2, 107 }, { 0xf5e2, 107 }, { 0xf622, 107 }, { 0xf662, 107 }, { 0xf6a2, 107 }, { 0xf6e2, 107 },
    { 0xf722, 107 }, { 0xf762, 107 }, { 0xf7a2, 107 }, { 0xf7e2, 107 }, { 0xf822, 107 }, { 0xf862, 107 },
    { 0xf8a2, 107 }, { 0xf8e2, 107 }, { 0xf922, 107 }, { 0xf962, 107 }, { 0xf9a2, 107 }, { 0xf9e2, 107 },
    { 0xfa22, 107 }, { 0xfa62, 107 }, { 0xfaa2, 107 }, { 0xfae2, 107 }, { 0xfb22, 107 }, { 0xfb62, 107 },
    { 0xfba2, 107 }, { 0xfbe2, 107 }, { 0xfc22, 107 }, { 0xfc62, 107 }, { 0xfca2, 107 }, { 0xfce2, 107 },
    { 0xfd22, 107 }, { 0xfd62, 107 }, { 0xfda2, 107 }, { 0xfde2, 107 }, { 0xfe22, 107 }, { 0xfe62, 107 },
    { 0xfea2, 107 }, { 0xfee2, 107 }, { 0xff22, 107 }, { 0xff62, 107 }, { 0xffa2, 107 }, { 0xffe2, 107 },
    { 0x10022, 107 }, { 0x10062, 107 }, { 0x100a2, 107 }, { 0x100e2, 107 }, { 0x10122, 107 }, { 0x10162, 107 },
    { 0x101a2, 107 }, { 0x101e2, 107 }, { 0x10222, 107 }, { 0x10262, 107 }, { 0x102a2, 107 }, { 0x102e2, 107 },
    { 0x10322, 107 }, { 0x10362, 107 }, { 0x103a2, 107 }, { 0x103e2, 107 }, { 0x10422, 107 }, { 0x10462, 107 },
    { 0x104a2, 107 }, { 0x104e2, 107 }, { 0x10522, 107 }, { 0x10562, 107 }, { 0x105a2, 107 }, { 0x105e2, 107 },
    { 0x10622, 107 }, { 0x10662, 107 }, { 0x106a2, 107 }, { 0x106e2, 107 }, { 0x10722, 107 }, { 0x10762, 107 },
    { 0x107a2, 107 }, { 0x107e2, 107 }, { 0x10822, 107 }, { 0x10862, 107 }, { 0x108a2, 107 }, { 0x108e2, 107 },
    { 0x10922, 107 }, { 0x10962, 107 }, { 0x109a2, 107 }, { 0x109e2, 107 }, { 0x10a22, 107 }, { 0x10a62, 107 },
    { 0x10aa2, 107 }, { 0x10be2, 107 }, { 0x10c22, 107 }, { 0x10c62, 107 }, { 0x10ca2, 107 }, { 0x10ce2, 107 },
    { 0x10d22, 107 }, { 0x10d62, 107 }, { 0x10da2, 107 }, { 0x10de2, 107 }, { 0x10e22, 107 }, { 0x10e62, 107 },
    { 0x10ea2, 107 }, { 0x10ee2, 107 }, { 0x10f22, 107 }, { 0x10f62, 107 }, { 0x10fa2, 107 }, { 0x10fe2, 107 },
    { 0x11022, 107 }, { 0x11062, 107 }, { 0x110a2, 107 }, { 0x110e2, 107 }, { 0x11122, 107 }, { 0x11162, 107 },
    { 0x111a2, 107 }, { 0x111e2, 107 }, { 0x11222, 107 }, { 0x11262, 107 }, { 0x112a2, 107 }, { 0x112e2, 107 },
    { 0x11322, 107 }, { 0x11362, 107 }, { 0x113a2, 107 }, { 0x113e2, 107 }, { 0x11422, 107 }, { 0x11462, 107 },
    { 0x114a2, 107 }, { 0x114e2, 107 }, { 0x11522, 107 }, { 0x11562, 107 }, { 0x115a2, 107 }, { 0x115e2, 107 },
    { 0x11622, 107 }, { 0x11662, 107 }, { 0x116a2, 107 }, { 0x116e2, 107 }, { 0x11722, 107 }, { 0x11762, 107 },
    { 0x117a2, 107 }, { 0x117e2, 107 }, { 0x11822, 107 }, { 0x11862, 107 }, { 0x118a2, 107 }, { 0x118e2, 107 },
    { 0x11922, 107 }, { 0x11962, 107 }, { 0x119a2, 107 }, { 0x119e2, 107 }, { 0x11a22, 107 }, { 0x11a62, 107 },
    { 0x11aa2, 107 }, { 0x11ae2, 107 }, { 0x11b22, 107 }, { 0x11b62, 107 }, { 0x11ba2, 107 }, { 0x11be2, 107 },
    { 0x11c22, 107 }, { 0x11c62, 107 }, { 0x11ca2, 107 }, { 0x11ce2, 107 }, { 0x11d22, 107 }, { 0x11d62, 107 },
    { 0x11da2, 107 }, { 0x11de2, 107 }, { 0x11e22, 107 }, { 0x11e62, 107 }, { 0x11ea2, 107 }, { 0x11ee2, 107 },
    { 0x11f22, 107 }, { 0x11f62, 107 }, { 0x11fa2, 107 }, { 0x11fe2, 107 }, { 0x12022, 107 }, { 0x12062, 107 },
    { 0x120a2, 107 }, { 0x120e2, 107 }, { 0x12122, 107 }, { 0x12162, 107 }, { 0x121a2, 107 }, { 0x121e2, 107 },
    { 0x12222, 107 }, { 0x12262, 107 }, { 0x122a2, 107 }, { 0x122e2, 107 }, { 0x12322, 107 }, { 0x12362, 107 },
    { 0x123a2, 107 }, { 0x123e2, 107 }, { 0x12422, 107 }, { 0x12462, 107 }, { 0x124a2, 107 }, { 0x124e2, 107 },
    { 0x12522, 107 }, { 0x12562, 107 }, { 0x125a2, 107 }, { 0x125e2, 107 }, { 0x12622, 107 }, { 0x12662, 107 },
    { 0x126a2, 107 }, { 0x126e2, 107 }, { 0x12722, 107 }, { 0x12762, 107 }, { 0x127a2, 107 }, { 0x127e2, 107 },
    { 0x12822, 107 }, { 0x12862, 107 }, { 0x128a2, 107 }, { 0x128e2, 107 }, { 0x12922, 107 }, { 0x12962, 107 },
    { 0x129a2, 107 }, { 0x129e2, 107 }, { 0x12a22, 107 }, { 0x12a62, 107 }, { 0x12aa2, 107 }, { 0x12ae2, 107 },
    { 0x12b22, 107 }, { 0x12b62, 107 }, { 0x12ba2, 107 }, { 0x12be2, 107 }, { 0x12c22, 107 }, { 0x12c62, 107 },
    { 0x12ca2, 107 }, { 0x12ce2, 107 }, { 0x12d22, 107 }, { 0x12d62, 107 }, { 0x12da2, 107 }, { 0x12de2, 107 },
    { 0x12e22, 107 }, { 0x12e62, 107 }, { 0x12ea2, 107 }, { 0x12ee2, 107 }, { 0x12f22, 107 }, { 0x12f62, 107 },
    { 0x12fa2, 107 }, { 0x12fe2, 107 }, { 0x13022, 107 }, { 0x13062, 107 }, { 0x130a2, 107 }, { 0x130e2, 107 },
    { 0x13122, 107 }, { 0x13162, 107 }, { 0x131a2, 107 }, { 0x131e2, 107 }, { 0x13222, 107 }, { 0x13262, 107 },
    { 0x132a2, 107 }, { 0x132e2, 107 }, { 0x13322, 107 }, { 0x13362, 107 }, { 0x133a2, 107 }, { 0x133e2, 107 },
    { 0x13422, 107 }, { 0x13462, 107 }, { 0x134a2, 107 }, { 0x134e2, 107 }, { 0x13522, 107 }, { 0x13562, 107 },
    { 0x135a2, 107 }, { 0x135e2, 107 }, { 0x13622, 107 }, { 0x13662, 107 }, { 0x136a2, 107 }, { 0x136e2, 107 },
    { 0x13722, 107 }, { 0x13762, 107 }, { 0x137a2, 107 }, { 0x137e2, 107 }, { 0x13822, 107 }, { 0x13862, 107 },
    { 0x138a2, 107 }, { 0x138e2, 107 }, { 0x13922, 107 }, { 0x13962, 107 }, { 0x139a2, 107 }, { 0x139e2, 107 },
    { 0x13a22, 107 }, { 0x13a62, 107 }, { 0x13aa2, 107 }, { 0x13ae2, 107 }, { 0x13b22, 107 }, { 0x13b62, 107 },
    { 0x13ba2, 107 }, { 0x13be2, 107 }, { 0x13c22, 107 }, { 0x13c62, 107 }, { 0x13ca2, 107 }, { 0x13ce2, 107 },
    { 0x13d22, 107 }, { 0x13d62, 107 }, { 0x13da2, 107 }, { 0x13de2, 107 }, { 0x13e22, 107 }, { 0x13e62, 107 },
    { 0x13ea2, 107 }, { 0x13ee2, 107 }, { 0x13f22, 107 }, { 0x13f62, 107 }, { 0x13fa2, 107 }, { 0x13fe2, 107 },
    { 0x14022, 107 }, { 0x14062, 107 }, { 0x140a2, 107 }, { 0x140e2, 107 }, { 0x14122, 107 }, { 0x14162, 107 },
    { 0x141a2, 107 }, { 0x141e2, 107 }, { 0x14222, 107 }, { 0x14262, 107 }, { 0x142a2, 107 }, { 0x142e2, 107 },
    { 0x14322, 107 }, { 0x14362, 107 }, { 0x143a2, 107 }, { 0x143e2, 107 }, { 0x14422, 107 }, { 0x14462, 107 },
    { 0x144a2, 107 }, { 0x144e2, 107 }, { 0x14522, 107 }, { 0x14562, 107 }, { 0x145a2, 107 }, { 0x145e2, 107 },
    { 0x14622, 107 }, { 0x14662, 107 }, { 0x146a2, 107 }, { 0x146e2, 107 }, { 0x14722, 107 }, { 0x14762, 107 },
    { 0x147a2, 107 }, { 0x147e2, 107 }, { 0x14822, 107 }, { 0x14862, 107 }, { 0x148a2, 107 }, { 0x148e2, 107 },
    { 0x14922, 107 }, { 0x14962, 107 }, { 0x149a2, 107 }, { 0x149e2, 107 }, { 0x14a22, 107 }, { 0x14a62, 107 },
    { 0x14aa2, 107 }, { 0x14ae2, 107 }, { 0x14b22, 107 }, { 0x14b62, 107 }, { 0x14ba2, 107 }, { 0x14be2, 107 },
    { 0x14c22, 107 }, { 0x14c62, 107 }, { 0x14ca2, 107 }, { 0x14ce2, 107 }, { 0x14d22, 107 }, { 0x14d62, 107 },
    { 0x14da2, 107 }, { 0x14de2, 107 }, { 0x14e22, 107 }, { 0x14e62, 107 }, { 0x14ea2, 107 }, { 0x14ee2, 107 },
    { 0x14f22, 107 }, { 0x14f62, 107 }, { 0x14fa2, 107 }, { 0x14fe2, 107 }, { 0x15022, 107 }, { 0x15062, 107 },
    { 0x150a2, 107 }, { 0x150e2, 107 }, { 0x15122, 107 }, { 0x15162, 107 }, { 0x151a2, 107 }, { 0x151e2, 107 },
    { 0x15222, 107 }, { 0x15262, 107 }, { 0x152a2, 107 }, { 0x152e2, 107 }, { 0x15322, 107 }, { 0x15362, 107 },
    { 0x153a2, 107 }, { 0x153e2, 107 }, { 0x15422, 107 }, { 0x15462, 107 }, { 0x154a2, 107 }, { 0x154e2, 107 },
    { 0x15522, 107 }, { 0x15562, 107 }, { 0x155a2, 107 }, { 0x155e2, 107 }, { 0x15622, 107 }, { 0x15662, 107 },
    { 0x156a2, 107 }, { 0x156e2, 107 }, { 0x15722, 107 }, { 0x15762, 107 }, { 0x157a2, 107 }, { 0x157e2, 107 },
    { 0x15822, 107 }, { 0x15862, 107 }, { 0x158a2, 107 }, { 0x158e2, 107 }, { 0x15922, 107 }, { 0x15962, 107 },
    { 0x159a2, 107 }, { 0x159e2, 107 }, { 0x15a22, 107 }, { 0x15a62, 107 }, { 0x15aa2, 107 }, { 0x15ae2, 107 },
    { 0x15b22, 107 }, { 0x15b62, 107 }, { 0x15ba2, 107 }, { 0x15be2, 107 }, { 0x15c22, 107 }, { 0x15c62, 107 },
    { 0x15ca2, 107 }, { 0x15ce2, 107 }, { 0x15d22, 107 }, { 0x15d62, 107 }, { 0x15da2, 107 }, { 0x15de2, 107 },
    { 0x15e22, 107 }, { 0x15e62, 107 }, { 0x15ea2, 107 }, { 0x15ee2, 107 }, { 0x15f22, 107 }, { 0x15f62, 107 },
    { 0x15fa2, 107 }, { 0x15fe2, 107 }, { 0x16022, 107 }, { 0x16062, 107 }, { 0x160a2, 107 }, { 0x160e2, 107 },
    { 0x16122, 107 }, { 0x16162, 107 }, { 0x161a2, 107 }, { 0x161e2, 107 }, { 0x16222, 107 }, { 0x16262, 107 },
    { 0x162a2, 107 }, { 0x162e2, 107 }, { 0x16322, 107 }, { 0x16362, 107 }, { 0x163a2, 107 }, { 0x163e2, 107 },
    { 0x16422, 107 }, { 0x16462, 107 }, { 0x164a2, 107 }, { 0x164e2, 107 }, { 0x16522, 107 }, { 0x16562, 107 },
    { 0x165a2, 107 }, { 0x165e2, 107 }, { 0x16622, 107 }, { 0x16662, 107 }, { 0x166a2, 107 }, { 0x166e2, 107 },
    { 0x16722, 107 }, { 0x16762, 107 }, { 0x167a2, 107 }, { 0x167e2, 107 }, { 0x16822, 107 }, { 0x16862, 107 },
    { 0x168a2, 107 }, { 0x168e2, 107 }, { 0x16922, 107 }, { 0x16962, 107 }, { 0x169a2, 107 }, { 0x169e2, 107 },
    { 0x16a22, 107 }, { 0x16a62, 107 }, { 0x16aa2, 107 }, { 0x16ae2, 107 }, { 0x16b22, 107 }, { 0x16b62, 107 },
    { 0x16ba2, 107 }, { 0x16be2, 107 }, { 0x16c22, 107 }, { 0x16c62, 107 }, { 0x16ca2, 107 }, { 0x16ce2, 107 },
    { 0x16d22, 107 }, { 0x16d62, 107 }, { 0x16da2, 107 }, { 0x16de2, 107 }, { 0x16e22, 107 }, { 0x16e62, 107 },
    { 0x16ea2, 107 }, { 0x16ee2, 107 }, { 0x16f22, 107 }, { 0x16f62, 107 }, { 0x16fa2, 107 }, { 0x16fe2, 107 },
    { 0x17022, 107 }, { 0x17062, 107 }, { 0x170a2, 107 }, { 0x170e2, 107 }, { 0x17122, 107 }, { 0x17162, 107 },
    { 0x171a2, 107 }, { 0x171e2, 107 }, { 0x17222, 107 }, { 0x17262, 107 }, { 0x172a2, 107 }, { 0x172e2, 107 },
    { 0x17322, 107 }, { 0x17362, 107 }, { 0x173a2, 107 }, { 0x173e2, 107 }, { 0x17422, 107 }, { 0x17462, 107 },
    { 0x174a2, 107 }, { 0x174e2, 107 }, { 0x17522, 107 }, { 0x17562, 107 }, { 0x175a2, 107 }, { 0x175e2, 107 },
    { 0x17622, 107 }, { 0x17662, 107 }, { 0x176a2, 107 }, { 0x176e2, 107 }, { 0x17722, 107 }, { 0x17762, 107 },
    { 0x177a2, 107 }, { 0x177e2, 107 }, { 0x17822, 107 }, { 0x17862, 107 }, { 0x178a2, 107 }, { 0x178e2, 107 },
    { 0x17922, 107 }, { 0x17962, 107 }, { 0x179a2, 107 }, { 0x179e2, 107 }, { 0x17a22, 107 }, { 0x17a62, 107 },
    { 0x17aa2, 107 }, { 0x17ae2, 107 }, { 0x17b22, 107 }, { 0x17b62, 107 }, { 0x17ba2, 107 }, { 0x17be2, 107 },
    { 0x17c22, 107 }, { 0x17c62, 107 }, { 0x17ca2, 107 }, { 0x17ce2, 107 }, { 0x17d22, 107 }, { 0x17d62, 107 },
    { 0x17da2, 107 }, { 0x17de2, 107 }, { 0x17e22, 107 }, { 0x17e62, 107 }, { 0x17ea2, 107 }, { 0x17ee2, 107 },
    { 0x17f22, 107 }, { 0x17f62, 107 }, { 0x17fa2, 107 }, { 0x17fe2, 107 }, { 0x18022, 107 }, { 0x18062, 107 },
    { 0x180a2, 107 }, { 0x180e2, 107 }, { 0x18122, 107 }, { 0x18162, 107 }, { 0x181a2, 107 }, { 0x181e2, 107 },
    { 0x18222, 107 }, { 0x18262, 107 }, { 0x182a2, 107 }, { 0x182e2, 107 }, { 0x18322, 107 }, { 0x18362, 107 },
    { 0x183a2, 107 }, { 0x183e2, 107 }, { 0x18422, 107 }, { 0x18462, 107 }, { 0x184a2, 107 }, { 0x184e2, 107 },
    { 0x18522, 107 }, { 0x18562, 107 }, { 0x185a2, 107 }, { 0x185e2, 107 }, { 0x18622, 107 }, { 0x18662, 107 },
    { 0x186a2, 107 }, { 0x186e2, 107 }, { 0x18722, 107 }, { 0x18762, 107 }, { 0x187a2, 107 }, { 0x187e2, 107 },
    { 0x18822, 107 }, { 0x18862, 107 }, { 0x188a2, 107 }, { 0x188e2, 107 }, { 0x18922, 107 }, { 0x18962, 107 },
    { 0x189a2, 107 }, { 0x189e2, 107 }, { 0x18a22, 107 }, { 0x18a62, 107 }, { 0x18aa2, 107 }, { 0x18ae2, 107 },
    { 0x18b22, 107 }, { 0x18b62, 107 }, { 0x18ba2, 107 }, { 0x18be2, 107 }, { 0x18c22, 107 }, { 0x18c62, 107 },
    { 0x18ca2, 107 }, { 0x18ce2, 107 }, { 0x18d22, 107 }, { 0x18d62, 107 }, { 0x18da2, 107 }, { 0x18de2, 107 },
    { 0x18e22, 107 }, { 0x18e62, 107 }, { 0x18ea2, 107 }, { 0x18ee2, 107 }, { 0x18f22, 107 }, { 0x18f62, 107 },
    { 0x18fa2, 107 }, { 0x18fe2, 107 }, { 0x19022, 107 }, { 0x19062, 107 }, { 0x190a2, 107 }, { 0x190e2, 107 },
    { 0x19122, 107 }, { 0x19162, 107 }, { 0x191a2, 107 }, { 0x191e2, 107 }, { 0x19222, 107 }, { 0x19262, 107 },
    { 0x192a2, 107 }, { 0x192e2, 107 }, { 0x19322, 107 }, { 0x19362, 107 }, { 0x193a2, 107 }, { 0x193e2, 107 },
    { 0x19422, 107 }, { 0x19462, 107 }, { 0x194a2, 107 }, { 0x194e2, 107 }, { 0x19522, 107 }, { 0x19562, 107 },
    { 0x195a2, 107 }, { 0x195e2, 107 }, { 0x19622, 107 }, { 0x19662, 107 }, { 0x196a2, 107 }, { 0x196e2, 107 },
    { 0x19722, 107 }, { 0x19762, 107 }, { 0x197a2, 107 }, { 0x197e2, 107 }, { 0x19822, 107 }, { 0x19862, 107 },
    { 0x198a2, 107 }, { 0x198e2, 107 }, { 0x19922, 107 }, { 0x19962, 107 }, { 0x199a2, 107 }, { 0x199e2, 107 },
    { 0x19a22, 107 }, { 0x19a62, 107 }, { 0x19aa2, 107 }, { 0x19ae2, 107 }, { 0x19b22, 107 }, { 0x19b62, 107 },
    { 0x19ba2, 107 }, { 0x19be2, 107 }, { 0x19c22, 107 }, { 0x19c62, 107 }, { 0x19ca2, 107 }, { 0x19ce2, 107 },
    { 0x19d22, 107 }, { 0x19d62, 107 }, { 0x19da2, 107 }, { 0x19de2, 107 }, { 0x19e22, 107 }, { 0x19e62, 107 },
    { 0x19ea2, 107 }, { 0x19ee2, 107 }, { 0x19f22, 107 }, { 0x19f62, 107 }, { 0x19fa2, 107 }, { 0x19fe2, 107 },
    { 0x1a022, 107 }, { 0x1a062, 107 }, { 0x1a0a2, 107 }, { 0x1a0e2, 107 }, { 0x1a122, 107 }, { 0x1a162, 107 },
    { 0x1a1a2, 107 }, { 0x1a1e2, 107 }, { 0x1a222, 107 }, { 0x1a262, 107 }, { 0x1a2a2, 107 }, { 0x1a2e2, 107 },
    { 0x1a322, 107 }, { 0x1a362, 107 }, { 0x1a3a2, 107 }, { 0x1a3e2, 107 }, { 0x1a422, 107 }, { 0x1a462, 107 },
    { 0x1a4a2, 107 }, { 0x1a4e2, 107 }, { 0x1a522, 107 }, { 0x1a562, 107 }, { 0x1a5a2, 107 }, { 0x1a5e2, 107 },
    { 0x1a622, 107 }, { 0x1a662, 107 }, { 0x1a6a2, 107 }, { 0x1a6e2, 107 }, { 0x1a722, 107 }, { 0x1a762, 107 },
    { 0x1a7a2, 107 }, { 0x1a7e2, 107 }, { 0x1a822, 107 }, { 0x1a862, 107 }, { 0x1a8a2, 107 }, { 0x1a8e2, 107 },
    { 0x1a922, 107 }, { 0x1a962, 107 }, { 0x1a9a2, 107 }, { 0x1a9e2, 107 }, { 0x1aa22, 107 }, { 0x1aa62, 107 },
    { 0x1aaa2, 107 }, { 0x1aae2, 107 }, { 0x1ab22, 107 }, { 0x1ab62, 107 }, { 0x1aba2, 107 }, { 0x1abe2, 107 },
    { 0x1ac22, 107 }, { 0x1ac62, 107 }, { 0x1aca2, 107 }, { 0x1ace2, 107 }, { 0x1ad22, 107 }, { 0x1ad62, 107 },
    { 0x1ada2, 107 }, { 0x1ade2, 107 }, { 0x1ae22, 107 }, { 0x1ae62, 107 }, { 0x1aea2, 107 }, { 0x1aee2, 107 },
    { 0x1af22, 107 }, { 0x1af62, 107 }, { 0x1afa2, 107 }, { 0x1afe2, 107 }, { 0x1b022, 107 }, { 0x1b062, 107 },
    { 0x1b0a2, 107 }, { 0x1b0e2, 107 }, { 0x1b122, 107 }, { 0x1b162, 107 }, { 0x1b1a2, 107 }, { 0x1b1e2, 107 },
    { 0x1b222, 107 }, { 0x1b262, 107 }, { 0x1b2a2, 107 }, { 0x1b2e2, 107 }, { 0x1b322, 107 }, { 0x1b362, 107 },
    { 0x1b3a2, 107 }, { 0x1b3e2, 107 }, { 0x1b422, 107 }, { 0x1b462, 107 }, { 0x1b4a2, 107 }, { 0x1b4e2, 107 },
    { 0x1b522, 107 }, { 0x1b562, 107 }, { 0x1b5a2, 107 }, { 0x1b5e2, 107 }, { 0x1b622, 107 }, { 0x1b662, 107 },
    { 0x1b6a2, 107 }, { 0x1b6e2, 107 }, { 0x1b722, 107 }, { 0x1b762, 107 }, { 0x1b7a2, 107 }, { 0x1b7e2, 107 },
    { 0x1b822, 107 }, { 0x1b862, 107 }, { 0x1b8a2, 107 }, { 0x1b8e2, 107 }, { 0x1b922, 107 }, { 0x1b962, 107 },
    { 0x1b9a2, 107 }, { 0x1b9e2, 107 }, { 0x1ba22, 107 }, { 0x1ba62, 107 }, { 0x1baa2, 107 }, { 0x1bae2, 107 },
    { 0x1bb22, 107 }, { 0x1bb62, 107 }, { 0x1bba2, 107 }, { 0x1bbe2, 107 }, { 0x1bc22, 107 }, { 0x1bc62, 107 },
    { 0x1bca2, 107 }, { 0x1bce2, 107 }, { 0x1bd22, 107 }, { 0x1bd62, 107 }, { 0x1bda2, 107 }, { 0x1bde2, 107 },
    { 0x1be22, 107 }, { 0x1be62, 107 }, { 0x1bea2, 107 }, { 0x1bee2, 107 }, { 0x1bf22, 107 }, { 0x1bf62, 107 },
    { 0x1bfa2, 107 }, { 0x1bfe2, 107 }, { 0x1c022, 107 }, { 0x1c0a2, 107 }, { 0x1c122, 107 }, { 0x1c162, 107 },
    { 0x1c1a2, 107 }, { 0x1c1e2, 107 }, { 0x1c222, 107 }, { 0x1c262, 107 }, { 0x1c2a2, 107 }, { 0x1c2e2, 107 },
    { 0x1c322, 107 }, { 0x1c362, 107 }, { 0x1c3a2, 107 }, { 0x1c3e2, 107 }, { 0x1c422, 107 }, { 0x1c462, 107 },
    { 0x1c4a2, 107 }, { 0x1c4e2, 107 }, { 0x1c522, 107 }, { 0x1c562, 107 }, { 0x1c5a2, 107 }, { 0x1c5e2, 107 },
    { 0x1c622, 107 }, { 0x1c662, 107 }, { 0x1c6a2, 107 }, { 0x1c6e2, 107 }, { 0x1c722, 107 }, { 0x1c762, 107 },
    { 0x1c7a2, 107 }, { 0x1c7e2, 107 }, { 0x1c822, 107 }, { 0x1c862, 107 }, { 0x1c8a2, 107 }, { 0x1c8e2, 107 },
    { 0x1c922, 107 }, { 0x1c962, 107 }, { 0x1c9a2, 107 }, { 0x1c9e2, 107 }, { 0x1ca22, 107 }, { 0x1ca62, 107 },
    { 0x1caa2, 107 }, { 0x1cae2, 107 }, { 0x1cb22, 107 }, { 0x1cb62, 107 }, { 0x1cba2, 107 }, { 0x1cbe2, 107 },
    { 0x1cc22, 107 }, { 0x1cc62, 107 }, { 0x1cca2, 107 }, { 0x1cce2, 107 }, { 0x1cd22, 107 }, { 0x1cd62, 107 },
    { 0x1cda2, 107 }, { 0x1cde2, 107 }, { 0x1ce22, 107 }, { 0x1ce62, 107 }, { 0x1cea2, 107 }, { 0x1cee2, 107 },
    { 0x1cf22, 107 }, { 0x1cf62, 107 }, { 0x1cfa2, 107 }, { 0x1cfe2, 107 }, { 0x1d022, 107 }, { 0x1d062, 107 },
    { 0x1d0a2, 107 }, { 0x1d0e2, 107 }, { 0x1d122, 107 }, { 0x1d162, 107 }, { 0x1d1a2, 107 }, { 0x1d1e2, 107 },
    { 0x1d222, 107 }, { 0x1d262, 107 }, { 0x1d2a2, 107 }, { 0x1d2e2, 107 }, { 0x1d322, 107 }, { 0x1d362, 107 },
    { 0x1d3a2, 107 }, { 0x1d3e2, 107 }, { 0x1d422, 107 }, { 0x1d462, 107 }, { 0x1d4a2, 107 }, { 0x1d4e2, 107 },
    { 0x1d522, 107 }, { 0x1d562, 107 }, { 0x1d5a2, 107 }, { 0x1d5e2, 107 }, { 0x1d622, 107 }, { 0x1d662, 107 },
    { 0x1d6a2, 107 }, { 0x1d6e2, 107 }, { 0x1d722, 107 }, { 0x1d762, 107 }, { 0x1d7a2, 107 }, { 0x1d7e2, 107 },
    { 0x1d822, 107 }, { 0x1d862, 107 }, { 0x1d8a2, 107 }, { 0x1d8e2, 107 }, { 0x1d922, 107 }, { 0x1d962, 107 },
    { 0x1d9a2, 107 }, { 0x1d9e2, 107 }, { 0x1da22, 107 }, { 0x1da62, 107 }, { 0x1daa2, 107 }, { 0x1dae2, 107 },
    { 0x1db22, 107 }, { 0x1db62, 107 }, { 0x1dba2, 107 }, { 0x1dbe2, 107 }, { 0x1dc22, 107 }, { 0x1dc62, 107 },
    { 0x1dca2, 107 }, { 0x1dce2, 107 }, { 0x1dd22, 107 }, { 0x1dd62, 107 }, { 0x1dda2, 107 }, { 0x1dde2, 107 },
    { 0x1de22, 107 }, { 0x1de62, 107 }, { 0x1dea2, 107 }, { 0x1dee2, 107 }, { 0x1df22, 107 }, { 0x1df62, 107 },
    { 0x1dfa2, 107 }, { 0x1dfe2, 107 }, { 0x1e022, 107 }, { 0x1e062, 107 }, { 0x1e0a2, 107 }, { 0x1e0e2, 107 },
    { 0x1e122, 107 }, { 0x1e162, 107 }, { 0x1e1a2, 107 }, { 0x1e1e2, 107 }, { 0x1e222, 107 }, { 0x1e262, 107 },
    { 0x1e2a2, 107 }, { 0x1e2e2, 107 }, { 0x1e322, 107 }, { 0x1e362, 107 }, { 0x1e3a2, 107 }, { 0x1e3e2, 107 },
    { 0x1e422, 107 }, { 0x1e462, 107 }, { 0x1e4a2, 107 }, { 0x1e4e2, 107 }, { 0x1e522, 107 }, { 0x1e562, 107 },
    { 0x1e5a2, 107 }, { 0x1e5e2, 107 }, { 0x1e622, 107 }, { 0x1e662, 107 }, { 0x1e6a2, 107 }, { 0x1e6e2, 107 },
    { 0x1e722, 107 }, { 0x1e762, 107 }, { 0x1e7a2, 107 }, { 0x1e7e2, 107 }, { 0x1e822, 107 }, { 0x1e862, 107 },
    { 0x1e8a2, 107 }, { 0x1e8e2, 107 }, { 0x1e922, 107 }, { 0x1e962, 107 }, { 0x1e9a2, 107 }, { 0x1e9e2, 107 },
    { 0x1ea22, 107 }, { 0x1ea62, 107 }, { 0x1eaa2, 107 }, { 0x1eae2, 107 }, { 0x1eb22, 107 }, { 0x1eb62, 107 },
    { 0x1eba2, 107 }, { 0x1ebe2, 107 }, { 0x1ec22, 107 }, { 0x1ec62, 107 }, { 0x1eca2, 107 }, { 0x1ece2, 107 },
    { 0x1ed22, 107 }, { 0x1ed62, 107 }, { 0x1eda2, 107 }, { 0x1ede2, 107 }, { 0x1ee22, 107 }, { 0x1ee62, 107 },
    { 0x1eea2, 107 }, { 0x1eee2, 107 }, { 0x1ef22, 107 }, { 0x1ef62, 107 }, { 0x1efa2, 107 }, { 0x1efe2, 107 },
    { 0x1f022, 107 }, { 0x1f062, 107 }, { 0x1f0a2, 107 }, { 0x1f0e2, 107 }, { 0x1f122, 107 }, { 0x1f162, 107 },
    { 0x1f1a2, 107 }, { 0x1f1e2, 107 }, { 0x1f222, 107 }, { 0x1f262, 107 }, { 0x1f2a2, 107 }, { 0x1f2e2, 107 },
    { 0x1f322, 107 }, { 0x1f362, 107 }, { 0x1f3a2, 107 }, { 0x1f3e2, 107 }, { 0x1f422, 107 }, { 0x1f462, 107 },
    { 0x1f4a2, 107 }, { 0x1f4e2, 107 }, { 0x1f522, 107 }, { 0x1f562, 107 }, { 0x1f5a2, 107 }, { 0x1f5e2, 107 },
    { 0x1f622, 107 }, { 0x1f662, 107 }, { 0x1f6a2, 107 }, { 0x1f6e2, 107 }, { 0x1f722, 107 }, { 0x1f762, 107 },
    { 0x1f7a2, 107 }, { 0x1f7e2, 107 }, { 0x1f822, 107 }, { 0x1f862, 107 }, { 0x1f8a2, 107 }, { 0x1f8e2, 107 },
    { 0x1f922, 107 }, { 0x1f962, 107 }, { 0x1f9a2, 107 }, { 0x1f9e2, 107 }, { 0x1fa22, 107 }, { 0x1fa62, 107 },
    { 0x1faa2, 107 }, { 0x1fae2, 107 }, { 0x1fb22, 107 }, { 0x1fb62, 107 }, { 0x1fba2, 107 }, { 0x1fbe2, 107 },
    { 0x1fc22, 107 }, { 0x1fc62, 107 }, { 0x1fca2, 107 }, { 0x1fce2, 107 }, { 0x1fd22, 107 }, { 0x1fd62, 107 },
    { 0x1fda2, 107 }, { 0x1fde2, 107 }, { 0x1fe22, 107 }, { 0x1fe62, 107 }, { 0x1fea2, 107 }, { 0x1fee2, 107 },
    { 0x1ff22, 107 }, { 0x1ff62, 107 }, { 0x1ffa2, 107 }, { 0x1ffe2, 107 }, { 0x20022, 107 }, { 0x20062, 107 },
    { 0x200a2, 107 }, { 0x200e2, 107 }, { 0x20122, 107 }, { 0x20162, 107 }, { 0x201a2, 107 }, { 0x201e2, 107 },
    { 0x20222, 107 }, { 0x20262, 107 }, { 0x202a2, 107 }, { 0x202e2, 107 }, { 0x20322, 107 }, { 0x20362, 107 },
    { 0x203a2, 107 }, { 0x203e2, 107 }, { 0x20422, 107 }, { 0x20462, 107 }, { 0x204a2, 107 }, { 0x204e2, 107 },
    { 0x20522, 107 }, { 0x20562, 107 }, { 0x205a2, 107 }, { 0x205e2, 107 }, { 0x20622, 107 }, { 0x20662, 107 },
    { 0x206a2, 107 }, { 0x206e2, 107 }, { 0x20722, 107 }, { 0x20762, 107 }, { 0x207a2, 107 }, { 0x207e2, 107 },
    { 0x20822, 107 }, { 0x20862, 107 }, { 0x208a2, 107 }, { 0x208e2, 107 }, { 0x20922, 107 }, { 0x20962, 107 },
    { 0x209a2, 107 }, { 0x209e2, 107 }, { 0x20a22, 107 }, { 0x20a62, 107 }, { 0x20aa2, 107 }, { 0x20ae2, 107 },
    { 0x20b22, 107 }, { 0x20b62, 107 }, { 0x20ba2, 107 }, { 0x20be2, 107 }, { 0x20c22, 107 }, { 0x20c62, 107 },
    { 0x20ca2, 107 }, { 0x20ce2, 107 }, { 0x20d22, 107 }, { 0x20d62, 107 }, { 0x20da2, 107 }, { 0x20de2, 107 },
    { 0x20e22, 107 }, { 0x20e62, 107 }, { 0x20ea2, 107 }, { 0x20ee2, 107 }, { 0x20f22, 107 }, { 0x20f62, 107 },
    { 0x20fa2, 107 }, { 0x20fe2, 107 }, { 0x21022, 107 }, { 0x21062, 107 }, { 0x210a2, 107 }, { 0x210e2, 107 },
    { 0x21122, 107 }, { 0x21162, 107 }, { 0x211a2, 107 }, { 0x211e2, 107 }, { 0x21222, 107 }, { 0x21262, 107 },
    { 0x212a2, 107 }, { 0x212e2, 107 }, { 0x21322, 107 }, { 0x21362, 107 }, { 0x213a2, 107 }, { 0x213e2, 107 },
    { 0x21422, 107 }, { 0x21462, 107 }, { 0x214a2, 107 }, { 0x214e2, 107 }, { 0x21522, 107 }, { 0x21562, 107 },
    { 0x215a2, 107 }, { 0x215e2, 107 }, { 0x21622, 107 }, { 0x21662, 107 }, { 0x216a2, 107 }, { 0x216e2, 107 },
    { 0x21722, 107 }, { 0x21762, 107 }, { 0x217a2, 107 }, { 0x217e2, 107 }, { 0x21822, 107 }, { 0x21862, 107 },
    { 0x218a2, 107 }, { 0x218e2, 107 }, { 0x21922, 107 }, { 0x21962, 107 }, { 0x219a2, 107 }, { 0x219e2, 107 },
    { 0x21a22, 107 }, { 0x21a62, 107 }, { 0x21aa2, 107 }, { 0x21ae2, 107 }, { 0x21b22, 107 }, { 0x21b62, 107 },
    { 0x21ba2, 107 }, { 0x21be2, 107 }, { 0x21c22, 107 }, { 0x21c62, 107 }, { 0x21ca2, 107 }, { 0x21ce2, 107 },
    { 0x21d22, 107 }, { 0x21d62, 107 }, { 0x21da2, 107 }, { 0x21de2, 107 }, { 0x21e22, 107 }, { 0x21e62, 107 },
    { 0x21ea2, 107 }, { 0x21ee2, 107 }, { 0x21f22, 107 }, { 0x21f62, 107 }, { 0x21fa2, 107 }, { 0x21fe2, 107 },
    { 0x22022, 107 }, { 0x22062, 107 }, { 0x220a2, 107 }, { 0x220e2, 107 }, { 0x22122, 107 }, { 0x22162, 107 },
    { 0x221a2, 107 }, { 0x221e2, 107 }, { 0x22222, 107 }, { 0x22262, 107 }, { 0x222a2, 107 }, { 0x222e2, 107 },
    { 0x22322, 107 }, { 0x22362, 107 }, { 0x223a2, 107 }, { 0x223e2, 107 }, { 0x22422, 107 }, { 0x22462, 107 },
    { 0x224a2, 107 }, { 0x224e2, 107 }, { 0x22522, 107 }, { 0x22562, 107 }, { 0x225a2, 107 }, { 0x225e2, 107 },
    { 0x22622, 107 }, { 0x22662, 107 }, { 0x226a2, 107 }, { 0x226e2, 107 }, { 0x22722, 107 }, { 0x22762, 107 },
    { 0x227a2, 107 }, { 0x227e2, 107 }, { 0x22822, 107 }, { 0x22862, 107 }, { 0x228a2, 107 }, { 0x228e2, 107 },
    { 0x22922, 107 }, { 0x22962, 107 }, { 0x229a2, 107 }, { 0x229e2, 107 }, { 0x22a22, 107 }, { 0x22a62, 107 },
    { 0x22aa2, 107 }, { 0x22ae2, 107 }, { 0x22b22, 107 }, { 0x22b62, 107 }, { 0x22ba2, 107 }, { 0x22be2, 107 },
    { 0x22c22, 107 }, { 0x22c62, 107 }, { 0x22ca2, 107 }, { 0x22ce2, 107 }, { 0x22d22, 107 }, { 0x22d62, 107 },
    { 0x22da2, 107 }, { 0x22de2, 107 }, { 0x22e22, 107 }, { 0x22e62, 107 }, { 0x22ea2, 107 }, { 0x22ee2, 107 },
    { 0x22f42, 107 }, { 0x22f82, 107 }, { 0x22fc2, 107 }, { 0x23002, 107 }, { 0x23042, 107 }, { 0x23082, 107 },
    { 0x230c2, 107 }, { 0x23102, 107 }, { 0x23142, 107 }, { 0x23182, 107 }, { 0x231c2, 107 }, { 0x23202, 107 },
    { 0x23242, 107 }, { 0x23282, 107 }, { 0x232c2, 107 }, { 0x23302, 107 }, { 0x23342, 107 }, { 0x23382, 107 },
    { 0x23402, 107 }, { 0x23442, 107 }, { 0x23482, 107 }, { 0x234c2, 107 }, { 0x23502, 107 }, { 0x23542, 107 },
    { 0x23582, 107 }, { 0x235c2, 107 }, { 0x23602, 107 }, { 0x23642, 107 }, { 0x23682, 107 }, { 0x236c2, 107 },
    { 0x23702, 107 }, { 0x23742, 107 }, { 0x23782, 107 }, { 0x237c2, 107 }, { 0x23802, 107 }, { 0x23842, 107 },
    { 0x23932, 107 }, { 0x23a12, 107 }, { 0x23a52, 107 }, { 0x23a92, 107 }, { 0x23ad2, 107 }, { 0x23b12, 107 },
    { 0x23b52, 107 }, { 0x23b92, 107 }, { 0x23bd2, 107 }, { 0x23c12, 107 }, { 0x23c52, 107 }, { 0x23c92, 107 },
    { 0x23cd2, 107 }, { 0x23d12, 107 }, { 0x23d52, 107 }, { 0x23d92, 107 }, { 0x23dd2, 107 }, { 0x23e12, 107 },
    { 0x23e52, 107 }, { 0x23e92, 107 }, { 0x23ed2, 107 }, { 0x23f12, 107 }, { 0x23f52, 107 }, { 0x23f92, 107 },
    { 0x23fd2, 107 }, { 0x24012, 107 }, { 0x24052, 107 }, { 0x24092, 107 }, { 0x240d2, 107 }, { 0x24112, 107 },
    { 0x24152, 107 }, { 0x24192, 107 }, { 0x241d2, 107 }, { 0x24212, 107 }, { 0x24252, 107 }, { 0x24292, 107 },
    { 0x242d2, 107 }, { 0x24312, 107 }, { 0x24352, 107 }, { 0x24392, 107 }, { 0x243d2, 107 }, { 0x24412, 107 },
    { 0x24452, 107 }, { 0x24492, 107 }, { 0x29ee0, 0 }, { 0x29f5c, 0 }, { 0x29fd6, 0 }, { 0x2a092, 0 },
    { 0x2a10f, 0 }, { 0x2a187, 0 }, { 0x2a200, 0 }, { 0x2a27a, 0 }, { 0x2a2fa, 0 }, { 0x2a378, 0 }, { 0x2aa98, 1 },
    { 0x2ac98, 1 }, { 0x340e9, 2 }, { 0x34349, 2 }, { 0x34655, 1 }, { 0x34760, 3 }, { 0x34917, 0 }, { 0x35c72, 4 },
    { 0x35d67, 4 }, { 0x35dde, 4 }, { 0x35e59, 4 }, { 0x3628e, 3 }, { 0x3631f, 3 }, { 0x363c0, 3 }, { 0x3645a, 3 },
    { 0x36610, 4 }, { 0x366f4, 5 }, { 0x3677e, 5 }, { 0x3684a, 5 }, { 0x3690c, 5 }, { 0x36997, 5 }, { 0x36a2e, 5 },
    { 0x36bab, 4 }, { 0x36c23, 4 }, { 0x36c95, 4 }, { 0x36d5b, 4 }, { 0x36dd4, 4 }, { 0x36e48, 4 }, { 0x36f0e, 4 },
    { 0x36f8a, 4 }, { 0x36ff5, 4 }, { 0x370c8, 4 }, { 0x37136, 4 }, { 0x371b0, 4 }, { 0x379c7, 5 }, { 0x37ae7, 5 },
    { 0x37dbf, 3 }, { 0x37f6f, 6 }, { 0x38118, 3 }, { 0x387fd, 6 }, { 0x38972, 3 }, { 0x38c38, 6 }, { 0x38d2f, 6 },
    { 0x38fa0, 6 }, { 0x390e0, 6 }, { 0x392f0, 6 }, { 0x39a66, 0 }, { 0x39c7e, 0 }, { 0x39fd4, 5 }, { 0x3a18d, 0 },
    { 0x3a59e, 7 }, { 0x3a632, 7 }, { 0x3a7a4, 1 }, { 0x3a891, 1 }, { 0x3a9ee, 7 }, { 0x3aacb, 7 }, { 0x3ab5b, 7 },
    { 0x3abb0, 7 }, { 0x3abfe, 7 }, { 0x3ac4d, 7 }, { 0x3ac9c, 7 }, { 0x3aceb, 7 }, { 0x3ad3a, 7 }, { 0x3ad89, 7 },
    { 0x3ae0b, 7 }, { 0x3ae55, 7 }, { 0x3aebc, 7 }, { 0x3af0a, 7 }, { 0x3af9b, 7 }, { 0x3b0bb, 1 }, { 0x3b24e, 7 },
    { 0x3b5a0, 1 }, { 0x3b983, 8 }, { 0x3bb87, 7 }, { 0x3bc2b, 7 }, { 0x3e36d, 9 }, { 0x3e595, 9 }, { 0x3e7e5, 10 },
    { 0x3fae9, 1 }, { 0x3ffc2, 4 }, { 0x40325, 1 }, { 0x40a2f, 1 }, { 0x40f8b, 1 }, { 0x41450, 1 }, { 0x4171e, 1 },
    { 0x41875, 1 }, { 0x41d13, 11 }, { 0x4993f, 12 }, { 0x499e1, 13 }, { 0x4cff0, 12 }, { 0x55567, 0 },
    { 0x555ce, 0 }, { 0x5564a, 0 }, { 0x556bf, 0 }, { 0x5573f, 0 }, { 0x6f89c, 14 }, { 0x72ec1, 5 },
    { 0x758d6, 15 }, { 0x7a842, 16 }, { 0x7a8bf, 16 }, { 0x7ac03, 16 }, { 0x7ac83, 16 }, { 0x822d7, 5 },
    { 0x84b0e, 17 }, { 0x84b7c, 17 }, { 0x84be7, 17 }, { 0x85048, 3 }, { 0x851a3, 3 }, { 0x85a0e, 18 },
    { 0x86072, 18 }, { 0x8c588, 8 }, { 0x8e2e7, 8 }, { 0x930a8, 4 }, { 0x93248, 4 }, { 0x936ac, 19 },
    { 0x93b51, 20 }, { 0x93f5c, 6 }, { 0x946ab, 21 }, { 0xab0c2, 22 }, { 0xab60b, 12 }, { 0xac25a, 23 },
    { 0xad8e7, 24 }, { 0xad965, 24 }, { 0xaf4f0, 18 }, { 0xb33d1, 5 }, { 0xbe3c0, 7 }, { 0xbe465, 7 },
    { 0xbe674, 7 }, { 0xbe9e0, 7 }, { 0xbecc0, 7 }, { 0xbed69, 7 }, { 0xbf020, 7 }, { 0xbf200, 7 }, { 0xbf483, 7 },
    { 0xc25f3, 1 }, { 0xc2933, 1 }, { 0xc80f5, 5 }, { 0xc815c, 5 }, { 0xc81c3, 5 }, { 0xc8227, 14 },
    { 0xcab46, 25 }, { 0xcac04, 12 }, { 0xcacc2, 12 }, { 0xcad80, 12 }, { 0xcae3e, 12 }, { 0xcaefc, 12 },
    { 0xcafba, 12 }, { 0xcb088, 12 }, { 0xcb151, 12 }, { 0xcb21a, 12 }, { 0xcb2e3, 12 }, { 0xcb3ac, 12 },
    { 0xcb470, 12 }, { 0xcb523, 12 }, { 0xcb579, 12 }, { 0xcb71e, 26 }, { 0xcb786, 12 }, { 0xcb7ee, 12 },
    { 0xcb856, 12 }, { 0xcb9a5, 12 }, { 0xcba1c, 12 }, { 0xcbb5c, 27 }, { 0xcbbe3, 27 }, { 0xcbd61, 27 },
    { 0xcbde8, 27 }, { 0xcbf61, 27 }, { 0xcbfe2, 27 }, { 0xcc14d, 27 }, { 0xcc1cb, 12 }, { 0xcc220, 12 },
    { 0xcc291, 28 }, { 0xcc38a, 12 }, { 0xcc4f9, 1 }, { 0xcc76c, 1 }, { 0xcd55c, 29 }, { 0xd3a76, 1 },
    { 0xd3cb9, 30 }, { 0xd3f19, 30 }, { 0xeab7f, 3 }, { 0xead53, 31 }, { 0xfd2b0, 32 }, { 0xfd5b1, 7 },
    { 0x100439, 14 }, { 0x10120f, 14 }, { 0x1094ed, 0 }, { 0x113889, 33 }, { 0x113b93, 33 }, { 0x113f8b, 34 },
    { 0x11411b, 34 }, { 0x117d6c, 5 }, { 0x117f42, 7 }, { 0x118112, 3 }, { 0x118242, 3 }, { 0x1184f8, 5 },
    { 0x118678, 5 }, { 0x118cc9, 12 }, { 0x118d31, 35 }, { 0x118d97, 35 }, { 0x125051, 5 }, { 0x1251c1, 5 },
    { 0x125319, 5 }, { 0x125751, 5 }, { 0x1258a9, 5 }, { 0x125a11, 5 }, { 0x125cd1, 5 }, { 0x13939b, 5 },
    { 0x139981, 5 }, { 0x139b21, 5 }, { 0x139d0a, 5 }, { 0x139eca, 5 }, { 0x13b8ee, 36 }, { 0x13c806, 37 },
    { 0x13d181, 5 }, { 0x13d2f1, 5 }, { 0x13db84, 7 }, { 0x13dfc7, 5 }, { 0x13f15e, 38 }, { 0x13f3f4, 38 },
    { 0x13f523, 39 }, { 0x13f6ae, 20 }, { 0x14844d, 4 }, { 0x159cbb, 15 }, { 0x159d76, 17 }, { 0x159e3e, 17 },
    { 0x159f06, 17 }, { 0x159fce, 17 }, { 0x15a096, 17 }, { 0x15a15e, 17 }, { 0x15ce00, 40 }, { 0x15d4b1, 5 },
    { 0x16167a, 5 }, { 0x162791, 0 }, { 0x162e31, 0 }, { 0x16bf84, 3 }, { 0x16bfdd, 3 }, { 0x16c036, 3 },
    { 0x16c08f, 3 }, { 0x16c0e8, 3 }, { 0x16c141, 3 }, { 0x1712af, 1 }, { 0x1713b6, 7 }, { 0x171fff, 1 },
    { 0x17210a, 1 }, { 0x172931, 5 }, { 0x17c422, 4 }, { 0x17e462, 12 }, { 0x1808f2, 41 }, { 0x180c63, 41 },
    { 0x180d98, 41 }, { 0x180ec8, 41 }, { 0x181499, 42 }, { 0x1815b0, 43 }, { 0x1816ff, 41 }, { 0x18178c, 41 },
    { 0x181a61, 44 }, { 0x18f4d9, 5 }, { 0x196fe9, 0 }, { 0x19704d, 0 }, { 0x1970c2, 0 }, { 0x197142, 0 },
    { 0x1a5fb2, 3 }, { 0x1b1f27, 0 }, { 0x1b1f8b, 0 }, { 0x1b2000, 0 }, { 0x1b2080, 0 }, { 0x1b7cd8, 3 },
    { 0x1ba75f, 3 }, { 0x1baac6, 7 }, { 0x1cf461, 4 }, { 0x1cf54f, 1 }, { 0x1d9502, 0 }, { 0x1e2856, 0 },
    { 0x1e2e3a, 17 }, { 0x1ea220, 45 }, { 0x1ed77b, 45 }, { 0x1ef590, 1 }, { 0x1f2938, 12 }, { 0x1fda03, 46 },
    { 0x1fda60, 46 }, { 0x1fdff0, 47 }, { 0x1fe121, 7 }, { 0x200556, 5 }, { 0x20652c, 5 }, { 0x208f32, 48 },
    { 0x20b3aa, 3 }, { 0x20b5c3, 0 }, { 0x20b65f, 0 }, { 0x20ba57, 0 }, { 0x20c9ab, 32 }, { 0x20cc2b, 32 },
    { 0x20d87b, 32 }, { 0x2104db, 12 }, { 0x210750, 6 }, { 0x21090a, 3 }, { 0x210989, 3 }, { 0x210b73, 6 },
    { 0x210d2b, 3 }, { 0x210da8, 3 }, { 0x211505, 4 }, { 0x21161e, 4 }, { 0x211935, 49 }, { 0x211d88, 50 },
    { 0x212218, 50 }, { 0x21248b, 51 }, { 0x2124f1, 49 }, { 0x213fb4, 4 }, { 0x21bc1c, 3 }, { 0x220173, 52 },
    { 0x220207, 52 }, { 0x22029b, 52 }, { 0x220340, 52 }, { 0x2204e1, 52 }, { 0x2206f2, 53 }, { 0x220d51, 2 },
    { 0x2228db, 46 }, { 0x227b08, 32 }, { 0x227b5f, 3 }, { 0x227bcc, 32 }, { 0x227c20, 3 }, { 0x227c77, 3 },
    { 0x227cd5, 32 }, { 0x227d3e, 3 }, { 0x23212e, 3 }, { 0x236e30, 0 }, { 0x246e03, 6 }, { 0x25ed28, 21 },
    { 0x2600ab, 1 }, { 0x26084a, 54 }, { 0x261a79, 5 }, { 0x262c92, 5 }, { 0x26788f, 6 }, { 0x269b05, 55 },
    { 0x26a245, 56 }, { 0x26a523, 57 }, { 0x26a627, 45 }, { 0x26ab7c, 41 }, { 0x26ac76, 41 }, { 0x26aec4, 58 },
    { 0x26de5b, 1 }, { 0x271115, 12 }, { 0x2711ca, 5 }, { 0x271469, 5 }, { 0x273561, 5 }, { 0x2736d1, 5 },
    { 0x273841, 5 }, { 0x27b6d0, 12 }, { 0x2877f9, 59 }, { 0x289802, 5 }, { 0x28b9b1, 60 }, { 0x28bbf2, 7 },
    { 0x28bd30, 1 }, { 0x28be68, 7 }, { 0x295957, 3 }, { 0x295a9d, 3 }, { 0x2963de, 3 }, { 0x296523, 0 },
    { 0x2966e3, 3 }, { 0x296831, 3 }, { 0x2a1a64, 6 }, { 0x2a1bd0, 1 }, { 0x2a1c55, 3 }, { 0x2a6809, 5 },
    { 0x2bb719, 61 }, { 0x2be7df, 5 }, { 0x2be975, 1 }, { 0x2bf1ab, 1 }, { 0x2c0e6a, 0 }, { 0x2c13ba, 2 },
    { 0x2c2b9a, 2 }, { 0x2c2d6a, 0 }, { 0x2c6dc3, 4 }, { 0x2c80a3, 4 }, { 0x2c9f51, 1 }, { 0x2ca00e, 1 },
    { 0x2ca386, 47 }, { 0x2cc8d0, 17 }, { 0x2ccb83, 31 }, { 0x2cd31b, 3 }, { 0x2ce420, 5 }, { 0x2ce6c7, 31 },
    { 0x2cf875, 0 }, { 0x2cfce8, 31 }, { 0x2cff67, 31 }, { 0x2d27a1, 4 }, { 0x2d2931, 5 }, { 0x2d2e5e, 4 },
    { 0x2d2f8e, 4 }, { 0x2d30af, 4 }, { 0x2d33e6, 3 }, { 0x2d3967, 0 }, { 0x2d3a9b, 3 }, { 0x2d80f0, 31 },
    { 0x2d81d3, 31 }, { 0x2da308, 5 }, { 0x2da382, 5 }, { 0x2da3fc, 5 }, { 0x2da531, 5 }, { 0x2da5b2, 5 },
    { 0x2da632, 5 }, { 0x2da6ac, 5 }, { 0x2e16e4, 31 }, { 0x2e1796, 31 }, { 0x2e1853, 31 }, { 0x2e2161, 0 },
    { 0x2e57d9, 5 }, { 0x2e5929, 5 }, { 0x2e9af1, 50 }, { 0x2ea5a3, 35 }, { 0x2ea745, 12 }, { 0x2ee2f1, 62 },
    { 0x2ee88c, 2 }, { 0x2ef0ae, 5 }, { 0x2ef5ce, 5 }, { 0x2f21a2, 21 }, { 0x2f2724, 5 }, { 0x2f654e, 63 },
    { 0x2fb1f5, 2 }, { 0x2fbb45, 2 }, { 0x2fc035, 1 }, { 0x2fc0bb, 21 }, { 0x2fc68a, 0 }, { 0x2fd1b2, 0 },
    { 0x2fd2e1, 3 }, { 0x2fd5a3, 0 }, { 0x2fddaf, 0 }, { 0x2ff42a, 64 }, { 0x2fff1d, 52 }, { 0x2fff6b, 65 },
    { 0x300302, 52 }, { 0x300350, 65 }, { 0x306445, 0 }, { 0x306645, 5 }, { 0x30c7bd, 7 }, { 0x30d29d, 0 },
    { 0x30d5dc, 4 }, { 0x30d90c, 23 }, { 0x30d9fe, 3 }, { 0x30daae, 3 }, { 0x3101d9, 5 }, { 0x310329, 5 },
    { 0x310479, 5 }, { 0x3105c9, 5 }, { 0x310719, 5 }, { 0x310869, 5 }, { 0x3109d1, 5 }, { 0x335c46, 4 },
    { 0x335f79, 4 }, { 0x336e2b, 3 }, { 0x33947e, 0 }, { 0x3394f3, 0 }, { 0x33956c, 0 }, { 0x3395e8, 0 },
    { 0x33daf1, 5 }, { 0x33ffc6, 0 }, { 0x346d47, 5 }, { 0x346dba, 5 }, { 0x346e33, 5 }, { 0x346ea4, 5 },
    { 0x347a4c, 0 }, { 0x347e16, 5 }, { 0x348343, 0 }, { 0x34a62e, 5 }, { 0x34c247, 38 }, { 0x35501e, 21 },
    { 0x3572f6, 3 }, { 0x35739d, 0 }, { 0x357961, 3 }, { 0x358041, 3 }, { 0x358107, 3 }, { 0x358baa, 7 },
    { 0x35bc62, 4 }, { 0x35be48, 5 }, { 0x35c853, 61 }, { 0x35d1fb, 21 }, { 0x35d283, 23 }, { 0x35db3b, 4 },
    { 0x360645, 66 }, { 0x3607b8, 67 }, { 0x36091c, 68 }, { 0x360a10, 18 }, { 0x360b42, 18 }, { 0x360d69, 68 },
    { 0x360e50, 18 }, { 0x360f31, 18 }, { 0x3625e6, 31 }, { 0x365e0d, 0 }, { 0x365e82, 0 }, { 0x365efb, 0 },
    { 0x365f70, 0 }, { 0x366121, 0 }, { 0x366196, 0 }, { 0x36620f, 0 }, { 0x366284, 0 }, { 0x366405, 0 },
    { 0x36647a, 0 }, { 0x3664f3, 0 }, { 0x366568, 0 }, { 0x3666de, 0 }, { 0x366753, 0 }, { 0x3667cc, 0 },
    { 0x366841, 0 }, { 0x366999, 0 }, { 0x366a0e, 0 }, { 0x366a87, 0 }, { 0x366afc, 0 }, { 0x366c8e, 5 },
    { 0x366d03, 5 }, { 0x366d7c, 5 }, { 0x366df1, 5 }, { 0x38b56a, 69 }, { 0x38ed8d, 31 }, { 0x391814, 5 },
    { 0x393c50, 1 }, { 0x39841c, 1 }, { 0x39898a, 1 }, { 0x398b1b, 1 }, { 0x39f248, 1 }, { 0x3a0997, 5 },
    { 0x3a2b75, 1 }, { 0x3b02fe, 32 }, { 0x3b282b, 5 }, { 0x3b2fab, 17 }, { 0x3b30bb, 17 }, { 0x3b4357, 3 },
    { 0x3b56fb, 7 }, { 0x3b6e93, 0 }, { 0x3b7672, 62 }, { 0x3baf03, 58 }, { 0x3bb12a, 58 }, { 0x3bc2e3, 58 },
    { 0x3bc50a, 58 }, { 0x3c2f32, 0 }, { 0x3c7724, 3 }, { 0x3cd54c, 5 }, { 0x3cfbbf, 0 }, { 0x73dc37, 70 },
    { 0x73de74, 3 }, { 0x73ff61, 71 }, { 0x74018a, 0 }, { 0x74ebdc, 72 }, { 0x750057, 0 }, { 0x7500bb, 0 },
    { 0x750130, 0 }, { 0x7501b0, 0 }, { 0x75db47, 0 }, { 0x75dbab, 0 }, { 0x75dc20, 0 }, { 0x75dca0, 0 },
    { 0x75eff0, 73 }, { 0x75f9d5, 1 }, { 0x75fa74, 1 }, { 0x75fb07, 1 }, { 0x761767, 0 }, { 0x761807, 0 },
    { 0x76188f, 3 }, { 0x76194e, 5 }, { 0x762239, 1 }, { 0x762a1b, 0 }, { 0x763129, 59 }, { 0x766feb, 0 },
    { 0x76714b, 0 }, { 0x7686f2, 0 }, { 0x76880f, 0 }, { 0x768a4a, 0 }, { 0x768bf1, 0 }, { 0x76c715, 5 },
    { 0x76cd48, 2 }, { 0x76f405, 32 }, { 0x76f579, 32 }, { 0x76f6da, 32 }, { 0x76f83a, 32 }, { 0x76f99a, 32 },
    { 0x76fafa, 32 }, { 0x76fc5a, 32 }, { 0x76fdba, 32 }, { 0x76ff1a, 32 }, { 0x77007a, 32 }, { 0x7701da, 32 },
    { 0x772f79, 74 }, { 0x773039, 74 }, { 0x773578, 75 }, { 0x7735ec, 75 }, { 0x77b825, 41 }, { 0x787d56, 0 },
    { 0x7881c8, 0 }, { 0x7915a4, 22 }, { 0x79b4e0, 62 }, { 0x7a5adb, 52 }, { 0x7aca45, 7 }, { 0x7c17f6, 12 },
    { 0x7c26a1, 5 }, { 0x7c2716, 5 }, { 0x7c278f, 5 }, { 0x7c2804, 5 }, { 0x7c4ea2, 76 }, { 0x7c5c78, 77 },
    { 0x7c69fa, 76 }, { 0x7c70e1, 24 }, { 0x7cb8a7, 5 }, { 0x7ce04e, 6 }, { 0x7d619c, 0 }, { 0x7d6a2d, 5 },
    { 0x7d6aa2, 5 }, { 0x7d6b1b, 5 }, { 0x7d6b90, 5 }, { 0x7da5a3, 5 }, { 0x7daead, 6 }, { 0x7dbdae, 32 },
    { 0x7dcf5a, 3 }, { 0x7dcfcc, 3 }, { 0x7dd046, 3 }, { 0x7dd0b7, 3 }, { 0x7de008, 5 }, { 0x7de070, 5 },
    { 0x7de33d, 5 }, { 0x7de3b0, 5 }, { 0x7de429, 5 }, { 0x7de49a, 5 }, { 0x7e0f65, 3 }, { 0x7e0fcd, 3 },
    { 0x7e4b29, 6 }, { 0x7e4ba1, 5 }, { 0x7e4c29, 3 }, { 0x7e6c68, 1 }, { 0x7e6ec3, 1 }, { 0x7e7f5f, 3 },
    { 0x7e8225, 31 }, { 0x7e83a1, 5 }, { 0x7e98f6, 4 }, { 0x7e9b3c, 1 }, { 0x7e9b8d, 1 }, { 0x7ecc00, 1 },
    { 0x7ecf65, 41 }, { 0x7ed62d, 1 }, { 0x7eee95, 5 }, { 0x7ef4fb, 2 }, { 0x7f061f, 1 }, { 0x7f06f7, 78 },
    { 0x7f0b0f, 5 }, { 0x7f2767, 1 }, { 0x7f2924, 5 }, { 0x7f2c89, 7 }, { 0x7f2ea5, 1 }, { 0x7f3073, 1 },
    { 0x7f3237, 1 }, { 0x7f356c, 1 }, { 0x7f365c, 1 }, { 0x7f4333, 3 }, { 0x7f6046, 5 }, { 0x7f62c5, 1 },
    { 0x7f8b5b, 79 }, { 0x7f8c9c, 80 }, { 0x7f8f5d, 79 }, { 0x7fa285, 12 }, { 0x7fa495, 12 }, { 0x7fa751, 5 },
    { 0x805169, 0 }, { 0x805386, 0 }, { 0x8053d5, 3 }, { 0x805476, 3 }, { 0x8054d3, 3 }, { 0x8055e7, 3 },
    { 0x8077c3, 5 }, { 0x807b25, 5 }, { 0x8082d6, 5 }, { 0x808349, 5 }, { 0x8083c2, 5 }, { 0x808433, 5 },
    { 0x808dd9, 3 }, { 0x808e9a, 3 }, { 0x809fc9, 5 }, { 0x80a116, 5 }, { 0x80a269, 5 }, { 0x80a3b9, 5 },
    { 0x80a509, 5 }, { 0x80a671, 5 }, { 0x80a7e1, 5 }, { 0x80a939, 5 }, { 0x80d1ed, 58 }, { 0x80d773, 3 },
    { 0x811def, 5 }, { 0x811f7c, 5 }, { 0x81220e, 3 }, { 0x8125d6, 1 }, { 0x815c31, 73 }, { 0x815e8f, 73 },
    { 0x815f96, 73 }, { 0x81aa71, 0 }, { 0x822593, 5 }, { 0x822daf, 51 }, { 0x823129, 5 }, { 0x823313, 0 },
    { 0x823d2a, 32 }, { 0x827579, 4 }, { 0x827744, 3 }, { 0x82a6c2, 3 }, { 0x82acb9, 5 }, { 0x830487, 5 },
    { 0x830505, 5 }, { 0x83057e, 5 }, { 0x8305f6, 5 }, { 0x830680, 5 }, { 0x830812, 64 }, { 0x83089e, 81 },
    { 0x830ac9, 14 }, { 0x830b75, 82 }, { 0x830d05, 21 }, { 0x830dec, 82 }, { 0x830fe5, 21 }, { 0x8310cc, 82 },
    { 0x8312c5, 21 }, { 0x8313ac, 82 }, { 0x831663, 64 }, { 0x8316eb, 81 }, { 0x8317c0, 64 }, { 0x83185c, 83 },
    { 0x83192b, 64 }, { 0x8319c9, 83 }, { 0x831a9b, 64 }, { 0x831b38, 83 }, { 0x831c0c, 64 }, { 0x831cb1, 83 },
    { 0x832415, 1 }, { 0x833146, 5 }, { 0x88a58d, 5 }, { 0x88ea7b, 3 }, { 0x89a889, 84 }, { 0x8a07ce, 85 },
    { 0x8a098b, 86 }, { 0x8a09ff, 86 }, { 0x8a0dfa, 6 }, { 0x8a1e62, 4 }, { 0x8a4228, 3 }, { 0x8a42c0, 3 },
    { 0x8a4d98, 3 }, { 0x8a5747, 5 }, { 0x8a6c12, 0 }, { 0x8a9cfc, 35 }, { 0x8a9d4e, 35 }, { 0x8a9da7, 35 },
    { 0x8ab7e9, 35 }, { 0x8ab9b9, 35 }, { 0x8ac77d, 87 }, { 0x8ac957, 88 }, { 0x8acabb, 12 }, { 0x8acebc, 1 },
    { 0x8ad3f1, 52 }, { 0x8ae1af, 12 }, { 0x8ae52a, 12 }, { 0x8af555, 3 }, { 0x8afa57, 1 }, { 0x8afe3e, 7 },
    { 0x8b0799, 5 }, { 0x8b4563, 21 }, { 0x8b4f07, 4 }, { 0x8b7381, 5 }, { 0x8b7a42, 4 }, { 0x8b8302, 4 },
    { 0x8bd510, 7 }, { 0x8bd7fc, 7 }, { 0x8bd8c5, 7 }, { 0x8bfa55, 1 }, { 0x8c0965, 7 }, { 0x8c0cdb, 7 },
    { 0x8c0f49, 5 }, { 0x8c3a75, 3 }, { 0x8c7f2d, 5 }, { 0x8c9d3c, 4 }, { 0x8cba9e, 86 }, { 0x8cbaf8, 73 },
    { 0x8cc8be, 3 }, { 0x8d3053, 1 }, { 0x8d3333, 1 }, { 0x8db471, 5 }, { 0x8de262, 1 }, { 0x8e4645, 5 },
    { 0x8e486a, 6 }, { 0x8e4fba, 1 }, { 0x8e501c, 1 }, { 0x8e5db5, 3 }, { 0x8e5e74, 5 }, { 0x8e5edc, 3 },
    { 0x8e5fd4, 5 }, { 0x8e6056, 5 }, { 0x8e6166, 5 }, { 0x8e61de, 5 }, { 0x8e652b, 6 }, { 0x8e65d7, 5 },
    { 0x8e66c0, 5 }, { 0x8e6740, 5 }, { 0x8ec1a9, 23 }, { 0x8ec2ac, 32 }, { 0x8ec430, 0 }, { 0x8ec4fc, 15 },
    { 0x8fcda3, 5 }, { 0x8fd185, 1 }, { 0x90beba, 24 }, { 0x90c0a1, 73 }, { 0x90c354, 12 }, { 0x90cc1a, 89 },
    { 0x90cc72, 89 }, { 0x90ccc4, 89 }, { 0x90cd0e, 89 }, { 0x90cd62, 89 }, { 0x90cdb6, 89 }, { 0x90ce0a, 89 },
    { 0x90ce5e, 89 }, { 0x90de4e, 12 }, { 0x90e35d, 12 }, { 0x90e416, 90 }, { 0x9102f8, 3 }, { 0x910365, 3 },
    { 0x9103d2, 3 }, { 0x910433, 3 }, { 0x910619, 5 }, { 0x9106d8, 23 }, { 0x910747, 3 }, { 0x9107b7, 0 },
    { 0x9108cc, 6 }, { 0x910960, 3 }, { 0x910ab7, 23 }, { 0x910b41, 3 }, { 0x910c76, 4 }, { 0x910d18, 3 },
    { 0x91d8c1, 32 }, { 0x9220c0, 5 }, { 0x92533e, 6 }, { 0x932a7a, 7 }, { 0x935885, 0 }, { 0x93966e, 12 },
    { 0x9505e8, 1 }, { 0x9692b6, 0 }, { 0x96a061, 5 }, { 0x96b580, 69 }, { 0x96b957, 31 }, { 0x96ca4b, 5 },
    { 0x96cc3f, 5 }, { 0x96cf10, 31 }, { 0x96cf72, 31 }, { 0x96d02f, 31 }, { 0x96d0ef, 5 }, { 0x96d300, 31 },
    { 0x96d362, 31 }, { 0x96d41f, 31 }, { 0x96d4df, 5 }, { 0x96d6f0, 31 }, { 0x96d752, 31 }, { 0x96d80f, 31 },
    { 0x96d8cf, 5 }, { 0x96dae0, 31 }, { 0x96db42, 31 }, { 0x96dbff, 31 }, { 0x96dcbf, 5 }, { 0x96ded4, 4 },
    { 0x96df40, 4 }, { 0x96dffb, 4 }, { 0x96e0b9, 5 }, { 0x96e2c0, 31 }, { 0x96e322, 31 }, { 0x96e3df, 31 },
    { 0x96e49f, 5 }, { 0x96e6b0, 31 }, { 0x96e712, 31 }, { 0x96e7cf, 31 }, { 0x96e88f, 5 }, { 0x96eaa0, 31 },
    { 0x96eb02, 31 }, { 0x96ebbf, 31 }, { 0x96ec7f, 5 }, { 0x96ee90, 31 }, { 0x96eef2, 31 }, { 0x96efaf, 31 },
    { 0x96f06f, 5 }, { 0x96f290, 31 }, { 0x96f2f2, 31 }, { 0x96f3af, 31 }, { 0x96f46f, 5 }, { 0x96f690, 31 },
    { 0x96f6f2, 31 }, { 0x96f7af, 31 }, { 0x96f86f, 5 }, { 0x96fa90, 31 }, { 0x96faf2, 31 }, { 0x96fbaf, 31 },
    { 0x96fc6f, 5 }, { 0x96fe90, 31 }, { 0x96fef2, 31 }, { 0x96ffaf, 31 }, { 0x97006f, 5 }, { 0x970290, 31 },
    { 0x9702f2, 31 }, { 0x9703af, 31 }, { 0x97046f, 5 }, { 0x970690, 31 }, { 0x9706f2, 31 }, { 0x9707af, 31 },
    { 0x97086f, 5 }, { 0x9771e1, 32 }, { 0x977261, 32 }, { 0x9772e4, 32 }, { 0x977367, 32 }, { 0x9773e7, 32 },
    { 0x97746a, 32 }, { 0x979b09, 5 }, { 0x979e7f, 7 }, { 0x980d9d, 91 }, { 0x9826e7, 0 }, { 0x98274b, 0 },
    { 0x9827c0, 0 }, { 0x982840, 0 }, { 0x988911, 3 }, { 0x988975, 3 }, { 0x9889ea, 3 }, { 0x988a6a, 3 },
    { 0x9891d4, 5 }, { 0x989235, 5 }, { 0x98f738, 92 }, { 0x98f7ba, 93 }, { 0x9902be, 93 }, { 0x990343, 93 },
    { 0x995984, 16 }, { 0x9959ea, 16 }, { 0x9965d9, 16 }, { 0x996641, 16 }, { 0x996bdf, 16 }, { 0x996c98, 16 },
    { 0x996d00, 16 }, { 0x999506, 3 }, { 0x999a91, 69 }, { 0x9a87bc, 94 }, { 0x9bd05d, 24 }, { 0x9cbdcb, 15 },
    { 0x9cbe86, 17 }, { 0x9cbf4e, 17 }, { 0x9cc016, 17 }, { 0x9cc0de, 17 }, { 0x9d09e6, 5 }, { 0xa00c8d, 16 },
    { 0xa00d4f, 16 }, { 0xa00de2, 16 }, { 0xa00e77, 16 }, { 0xa00f12, 16 }, { 0xa00fda, 16 }, { 0xa0104b, 16 },
    { 0xa010c1, 16 }, { 0xa01137, 16 }, { 0xa011ac, 16 }, { 0xa0121d, 16 }, { 0xa01296, 16 }, { 0xa0130c, 16 },
    { 0xa01381, 16 }, { 0xa013f6, 16 }, { 0xa0146b, 16 }, { 0xa014e0, 16 }, { 0xa01a5d, 58 }, { 0xa01b49, 58 },
    { 0xa1ae34, 5 }, { 0xa24c74, 1 }, { 0xa29726, 17 }, { 0xa297af, 17 }, { 0xa29834, 17 }, { 0xa298b5, 17 },
    { 0xa2993a, 17 }, { 0xa299bb, 17 }, { 0xa2fb42, 4 }, { 0xa2fbba, 4 }, { 0xa2fd0a, 95 }, { 0xa2fe45, 4 },
    { 0xa2ff23, 96 }, { 0xa2ffe0, 5 }, { 0xa30492, 49 }, { 0xa3050b, 49 }, { 0xa30644, 97 }, { 0xa308cf, 98 },
    { 0xa30991, 48 }, { 0xa3215f, 48 }, { 0xa324fd, 51 }, { 0xa3265e, 51 }, { 0xa3c4b8, 1 }, { 0xa54549, 4 },
    { 0xa5782d, 3 }, { 0xa57aef, 2 }, { 0xa57ceb, 99 }, { 0xa580bd, 100 }, { 0xa58176, 2 }, { 0xa58794, 3 },
    { 0xb6f6be, 16 }, { 0xb6f76d, 16 }, { 0xb6f8d4, 16 }, { 0xb70c61, 3 }, { 0xb70e21, 3 }, { 0xb7306c, 57 },
    { 0xb758f7, 2 }, { 0xb75fa7, 2 }, { 0xb7e8f8, 5 }, { 0xb7eb7a, 101 }, { 0xb7ec05, 102 }, { 0xb7ecad, 102 },
    { 0xb7ed59, 102 }, { 0xb7ee24, 102 }, { 0xb7ef7b, 103 }, { 0xb816cf, 5 }, { 0x113fd90, 104 },
    { 0x1140068, 105 }, { 0x1140a00, 106 },
};
/* END generated */

struct horizon_game_fix
{
    const char  *game;          /* as the log says it */
    const char  *exe;           /* the file's name, to say another build was not fixed */
    unsigned int time_date_stamp;
    unsigned int size_of_image;
    const char  *what;
    const struct horizon_game_fix_pattern *patterns;
    unsigned int pattern_count;
    const struct horizon_game_fix_place *places;
    unsigned int count;
};

static const struct horizon_game_fix horizon_game_fixes[] =
{
    { "Mewgenics", "Mewgenics.exe", 0x6a9c51e5, 0x1574000,
      "arrays grow by 1.5 counted in integers, not by an xmm register; swf catch-up at most 60 frames; "
      "pools reserve 64 MB at a time, not 1 GB",
      horizon_game_fix_mewgenics_patterns,
      sizeof(horizon_game_fix_mewgenics_patterns) / sizeof(horizon_game_fix_mewgenics_patterns[0]),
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
            const struct horizon_game_fix_pattern *pattern;

            pattern = place->pattern < fix->pattern_count ? &fix->patterns[place->pattern] : NULL;
            if (!pattern || place->rva > size || pattern->size > size - place->rva ||
                memcmp( base + place->rva, pattern->before, pattern->size ))
            {
                snprintf( line, line_size, "[GAMEFIX] %s: not applied: exe+%#x is not what the fix expects "
                          "(place %u of %u); nothing changed", fix->game, place->rva, i + 1, fix->count );
                return HORIZON_GAME_FIX_REFUSED;
            }
            if (pattern->after) patched++;
        }
        for (i = 0; i < fix->count; i++)
        {
            const struct horizon_game_fix_pattern *pattern = &fix->patterns[fix->places[i].pattern];
            unsigned char *at = base + fix->places[i].rva;

            if (!pattern->after) continue;
            memcpy( at, pattern->after, pattern->after_size );
            memset( at + pattern->after_size, 0xcc, pattern->size - pattern->after_size );
        }
        snprintf( line, line_size, "[GAMEFIX] %s: %u/%u places patched (%s; game-fix=0 or game-fix-off.txt "
                  "turns it off)", fix->game, patched, patched, fix->what );
        return HORIZON_GAME_FIX_APPLIED;
    }
    return HORIZON_GAME_FIX_NONE;
}

#endif /* __WINE_HORIZON_GAME_FIX_H */
