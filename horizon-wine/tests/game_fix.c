/* Host test for the game fixes in memory (dlls/ntdll/unix/horizon_game_fix.h,
 *
 *
 * (a) The arithmetic: for every 32-bit x the multiply the game does,
 * cvttsd2si(cvtsi2sd(x) * 1.5), and its unsigned reserve give (3x) >> 1.
 * (b) The table: every place's original bytes and its replacement are run by
 * a small interpreter of the instructions they are made of, from the same
 * state: x at the edges and at random in every general register (all below
 * 2^32, as the generator proves), the multiplier 1.5, the reserve's 2^63,
 * the rest random. Both must leave at the place's end, never at an int3, with
 * every general register and xmm1-xmm15 the same; xmm0, dead after a growth
 * (proven by the generator), is 0 after a replacement that keeps the xorps and
 * untouched after one that has none; the block of 4 x 1.0f must leave the
 * frame and xmm0 as the original; the swf catch-up clamp the same up to
 * 60 frames and 60.0 past it. Every earlier place is still in the table. The
 * pools' chunk: each of the 2246 places is the
 * immediate 1 GB, and becomes 64 MB -- a multiple of the 64 KB granularity,
 * below 1 GB, room for any pool's commit.
 * (c) Applying it: on an image of the build's size, all places or none -- one
 * byte changed in any place, another TimeDateStamp or SizeOfImage, the switch
 * off, a view too short -- and nothing outside the places touched.
 * (d) With the game's file (WINE_NX_MEWGENICS_EXE, or the usual place), its
 * sections laid out as the loader maps them: applied, N/N, no relocation
 * inside a place; and each pool's place, read again from the file: the
 * immediate of mov qword [pool], imm32 in an initializer that calls the pools'
 * constructor with rcx = pool and stores the element's size, the chunk and 1,
 * the element small enough for a 64 MB chunk -- every initializer of the
 * file, none left out. */
#define _GNU_SOURCE
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "horizon_game_fix.h"

static const struct horizon_game_fix *fix = &horizon_game_fixes[0];
static int quick;

static const struct horizon_game_fix_pattern *pattern_of( unsigned int i )
{
    assert( fix->places[i].pattern < fix->pattern_count );
    return &fix->patterns[fix->places[i].pattern];
}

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
    uint64_t x, step = quick ? 65521 : 1;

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

#define FRAME 0x10000   /* rbp in the runs: memory at [rbp - 128, rbp + 128) is the frame */

struct cpu
{
    uint64_t r[16];
    uint64_t x[16][2];          /* xmm: low, high */
    int cf, zf, sf, of, pf;
    const unsigned char *image; /* the code and the rip-relative reads */
    unsigned char frame[256];
    int mul_src, cmp_src;       /* the registers mulsd and comisd read, -1 if none */
};

static double dbl( uint64_t v ) { double d; memcpy( &d, &v, 8 ); return d; }
static uint64_t bits( double d ) { uint64_t v; memcpy( &v, &d, 8 ); return v; }
static int parity( uint64_t v ) { return !__builtin_parity( (unsigned int)(v & 0xff) ); }

static void logic( struct cpu *cpu, uint64_t res, int wide )
{
    if (!wide) res = (uint32_t)res;
    cpu->zf = !res;
    cpu->sf = (int)(res >> (wide ? 63 : 31)) & 1;
    cpu->pf = parity( res );
    cpu->cf = cpu->of = 0;
}

static unsigned char *frame_at( struct cpu *cpu, uint64_t addr, unsigned int size )
{
    if (addr < FRAME - 128 || addr + size > FRAME + 128) return NULL;
    return cpu->frame + (addr - (FRAME - 128));
}

/* Runs the bytes at image + rva until they leave [rva, rva + size): the
 * offset left at, or -1 for an instruction it does not know, an int3, or a
 * memory access outside the frame and the image's rip-relative constants. */
static long run( struct cpu *cpu, unsigned int rva, unsigned int size )
{
    unsigned int ip = rva, steps = 0;

    cpu->mul_src = cpu->cmp_src = -1;
    while (ip >= rva && ip < rva + size && steps++ < 64)
    {
        const unsigned char *c = cpu->image + ip, *start = c;
        int p66 = 0, pf2 = 0, w, rr = 0, rx = 0, rb = 0, op, mod = 3, reg = 0, rm = 0, rip_rel = 0, len;
        unsigned int rex = 0;
        int64_t disp = 0, imm = 0;
        uint64_t addr = 0;

        for (;; c++)
        {
            if (*c == 0x66) p66 = 1;
            else if (*c == 0xf2) pf2 = 1;
            else break;
        }
        if ((*c & 0xf0) == 0x40) rex = *c++;
        w = !!(rex & 8);
        rr = rex & 4 ? 8 : 0;
        rx = rex & 2 ? 8 : 0;
        rb = rex & 1 ? 8 : 0;
        op = *c++;
        if (op == 0x0f) op = 0x100 | *c++;
        switch (op)
        {
        case 0x01: case 0x03: case 0x09: case 0x0b: case 0x31: case 0x33: case 0x83: case 0x85: case 0x89:
        case 0x8b: case 0x8d: case 0xc7: case 0xd1: case 0x11f: case 0x110: case 0x128: case 0x129: case 0x12a:
        case 0x12c: case 0x12f: case 0x157: case 0x158: case 0x159: case 0x15c: case 0x15d: case 0x1d6: case 0x111:
        {
            int base = -1, index = -1, scale = 0;

            mod = *c >> 6;
            reg = ((*c >> 3) & 7) | rr;
            rm = (*c & 7) | rb;
            c++;
            if (mod != 3)
            {
                if ((rm & 7) == 4)
                {
                    scale = *c >> 6;
                    index = ((*c >> 3) & 7) | rx;
                    base = (*c & 7) | rb;
                    c++;
                    if (index == 4) index = -1;
                    if (mod == 0 && (base & 7) == 5) base = -1, mod = 2 | 4;  /* disp32, no base */
                }
                else if (mod == 0 && (rm & 7) == 5) rip_rel = 1;
                else base = rm;
                if ((mod & 3) == 1) disp = (int8_t)*c++;
                else if ((mod & 3) == 2 || rip_rel)
                {
                    int32_t d;
                    memcpy( &d, c, 4 );
                    disp = d;
                    c += 4;
                }
                mod &= 3;
                if (!rip_rel)
                    addr = (base >= 0 ? cpu->r[base] : 0) + (index >= 0 ? cpu->r[index] << scale : 0) + disp;
            }
            break;
        }
        }
        if (op == 0x83) imm = (int8_t)*c++;
        else if (op == 0xc7) { int32_t i32; memcpy( &i32, c, 4 ); imm = i32; c += 4; }
        else if (op >= 0xb8 && op <= 0xbf)
        {
            if (w) { memcpy( &imm, c, 8 ); c += 8; }
            else { uint32_t u; memcpy( &u, c, 4 ); imm = u; c += 4; }
        }
        else if (op == 0xeb || op == 0x72 || op == 0x73 || op == 0x78) imm = (int8_t)*c++;
        len = (int)(c - start);
        if (rip_rel) addr = ip + len + disp;

        switch (op)
        {
        case 0x90: break;                                       /* nop */
        case 0x11f: if (reg & 7) return -1; break;              /* nop r/m */
        case 0xcc: return -1;                                   /* int3: never reached */
        case 0xeb: ip += len + (long)imm; continue;
        case 0x72: ip += len + (cpu->cf ? (long)imm : 0); continue;
        case 0x73: ip += len + (!cpu->cf ? (long)imm : 0); continue;
        case 0x78: ip += len + (cpu->sf ? (long)imm : 0); continue;
        case 0x157:                                             /* xorps */
            if (mod != 3 || p66 || pf2) return -1;
            cpu->x[reg][0] ^= cpu->x[rm][0];
            cpu->x[reg][1] ^= cpu->x[rm][1];
            break;
        case 0x12a:                                             /* cvtsi2sd xmm, r64 */
            if (!pf2 || !w || mod != 3) return -1;
            cpu->x[reg][0] = bits( (double)(int64_t)cpu->r[rm] );
            break;
        case 0x12c:                                             /* cvttsd2si r64, xmm */
        {
            double d;
            if (!pf2 || !w || mod != 3) return -1;
            d = dbl( cpu->x[rm][0] );
            cpu->r[reg] = d >= -9223372036854775808.0 && d < 9223372036854775808.0 ? (uint64_t)(int64_t)d
                                                                                  : UINT64_C(1) << 63;
            break;
        }
        case 0x158: case 0x159: case 0x15c: case 0x15d:         /* addsd, mulsd, subsd, minsd */
        {
            uint64_t v;
            double a, b;
            if (!pf2 || (mod != 3 && op != 0x158 && op != 0x15d)) return -1;
            if (mod == 3) v = cpu->x[rm][0];
            else if (rip_rel) memcpy( &v, cpu->image + addr, 8 );          /* minsd xmm, [rip + d] */
            else                                                            /* addsd xmm, [frame] */
            {
                const unsigned char *m = frame_at( cpu, addr, 8 );
                if (!m) return -1;
                memcpy( &v, m, 8 );
            }
            a = dbl( cpu->x[reg][0] );
            b = dbl( v );
            if (op == 0x159) cpu->mul_src = rm;
            /* minsd as the CPU does it: the source unless the destination is below it (NaN: the source) */
            cpu->x[reg][0] = bits( op == 0x158 ? a + b : op == 0x159 ? a * b : op == 0x15c ? a - b : a < b ? a : b );
            break;
        }
        case 0x12f:                                             /* comisd */
        {
            double a, b;
            if (!p66 || mod != 3) return -1;
            a = dbl( cpu->x[reg][0] );
            b = dbl( cpu->x[rm][0] );
            cpu->cmp_src = rm;
            cpu->of = cpu->sf = 0;
            if (isnan( a ) || isnan( b )) cpu->zf = cpu->pf = cpu->cf = 1;
            else { cpu->zf = a == b; cpu->cf = a < b; cpu->pf = 0; }
            break;
        }
        case 0x110:                                             /* movsd xmm, [rip + d] */
            if (!pf2 || !rip_rel) return -1;
            memcpy( &cpu->x[reg][0], cpu->image + addr, 8 );
            cpu->x[reg][1] = 0;
            break;
        case 0x111:                                             /* movsd [frame], xmm */
        {
            unsigned char *m = frame_at( cpu, addr, 8 );
            if (!pf2 || mod == 3 || rip_rel || !m) return -1;
            memcpy( m, &cpu->x[reg][0], 8 );
            break;
        }
        case 0x128:                                             /* movaps xmm, [rip + d] */
            if (p66 || pf2 || !rip_rel || (addr & 15)) return -1;
            memcpy( cpu->x[reg], cpu->image + addr, 16 );
            break;
        case 0x129:                                             /* movaps [frame], xmm */
        {
            unsigned char *m = frame_at( cpu, addr, 16 );
            if (p66 || pf2 || mod == 3 || rip_rel || !m || (addr & 15)) return -1;
            memcpy( m, cpu->x[reg], 16 );
            break;
        }
        case 0x1d6:                                             /* movq [frame], xmm */
        {
            unsigned char *m = frame_at( cpu, addr, 8 );
            if (!p66 || mod == 3 || rip_rel || !m) return -1;
            memcpy( m, cpu->x[reg], 8 );
            break;
        }
        case 0xc7:                                              /* mov dword [frame], imm32 */
        {
            unsigned char *m = frame_at( cpu, addr, 4 );
            uint32_t v = (uint32_t)imm;
            if (w || mod == 3 || rip_rel || (reg & 7) || !m) return -1;
            memcpy( m, &v, 4 );
            break;
        }
        case 0x85:                                              /* test r, r */
            if (mod != 3) return -1;
            logic( cpu, cpu->r[rm] & cpu->r[reg], w );
            break;
        case 0x8b: case 0x89:                                   /* mov r, r */
        {
            int d = op == 0x8b ? reg : rm, s = op == 0x8b ? rm : reg;
            if (mod != 3) return -1;
            cpu->r[d] = w ? cpu->r[s] : (uint32_t)cpu->r[s];
            break;
        }
        case 0x0b: case 0x09: case 0x33: case 0x31: case 0x03: case 0x01:  /* or, xor, add r, r */
        {
            int d = op & 2 ? reg : rm, s = op & 2 ? rm : reg;
            uint64_t a = cpu->r[d], b = cpu->r[s], res;
            if (mod != 3) return -1;
            if (op == 0x03 || op == 0x01)
            {
                res = a + b;
                if (!w)
                {
                    cpu->cf = (uint32_t)res < (uint32_t)a;
                    cpu->of = (int)(((~((uint32_t)a ^ (uint32_t)b) & ((uint32_t)a ^ (uint32_t)res)) >> 31) & 1);
                }
                else
                {
                    cpu->cf = res < a;
                    cpu->of = (int)(((~(a ^ b) & (a ^ res)) >> 63) & 1);
                }
                if (!w) res = (uint32_t)res;
                cpu->zf = !res;
                cpu->sf = (int)(res >> (w ? 63 : 31)) & 1;
                cpu->pf = parity( res );
            }
            else
            {
                res = op == 0x0b || op == 0x09 ? a | b : a ^ b;
                logic( cpu, res, w );
                if (!w) res = (uint32_t)res;
            }
            cpu->r[d] = res;
            break;
        }
        case 0x83:                                              /* and r, imm8 */
        {
            uint64_t res;
            if (mod != 3 || (reg & 7) != 4) return -1;
            res = cpu->r[rm] & (uint64_t)imm;
            logic( cpu, res, w );
            cpu->r[rm] = w ? res : (uint32_t)res;
            break;
        }
        case 0xd1:                                              /* shr r, 1 */
        {
            uint64_t a = w ? cpu->r[rm] : (uint32_t)cpu->r[rm];
            if (mod != 3 || (reg & 7) != 5) return -1;
            cpu->r[rm] = a >> 1;
            logic( cpu, a >> 1, w );
            cpu->cf = (int)(a & 1);
            cpu->of = (int)(a >> (w ? 63 : 31)) & 1;
            break;
        }
        case 0x8d:                                              /* lea r64, [base + index*scale + disp] */
            if (!w || mod == 3 || rip_rel) return -1;
            cpu->r[reg] = addr;
            break;
        default:
            if (op >= 0xb8 && op <= 0xbf)                      /* mov r, imm */
            {
                cpu->r[(op & 7) | rb] = (uint64_t)imm;
                break;
            }
            return -1;
        }
        ip += len;
    }
    return ip;
}

static uint64_t rand64( void )
{
    return ((uint64_t)rand() << 42) ^ ((uint64_t)rand() << 21) ^ (uint64_t)rand();
}

/* the pools' chunk: 1 GB in the file, 64 MB fixed */
#define POOL_CHUNK       0x40000000u
#define POOL_CHUNK_FIXED 0x4000000u
#define POOL_COUNT       2246
#define POOL_ELEMENT_MAX 0x2cf0u     /* the largest element of the build: a commit of three pages */

static int is_pool( const struct horizon_game_fix_pattern *pattern )
{
    uint32_t v;

    if (pattern->size != 4) return 0;
    memcpy( &v, pattern->before, 4 );
    return v == POOL_CHUNK;
}

static void test_pool( const struct horizon_game_fix_pattern *pattern, unsigned int rva )
{
    uint32_t v;

    if (!pattern->after || pattern->after_size != 4)
    {
        printf( "exe+%#x: a pool's chunk not replaced whole\n", rva );
        abort();
    }
    memcpy( &v, pattern->after, 4 );
    if (v != POOL_CHUNK_FIXED || v % 0x10000 || v >= POOL_CHUNK || v < ((POOL_ELEMENT_MAX + 0xfff) & ~0xfffu))
    {
        printf( "exe+%#x: a pool's chunk of %#x\n", rva, v );
        abort();
    }
}

/* the places fixed by hand: still fixed */
static const unsigned int old_sites[] =
{
    0xa2fb42, 0xa2fbba, 0xa2fd0a, 0xa2fe45, 0xa2ff23, 0xa2ffe0, 0xa30492, 0xa3050b, 0xa30644, 0xa308cf, 0xa30991,
    0xa5782d, 0xa57aef, 0xa57ceb, 0xa580bd, 0xa58176, 0xb7eb7a, 0xb7ec05, 0xb7ecad, 0xb7ed59, 0xb7ee24, 0xb7ef7b,
};

static unsigned int patched_count( void )
{
    unsigned int i, n = 0;
    for (i = 0; i < fix->count; i++) n += !!pattern_of( i )->after;
    return n;
}

/* MovieClip::update's swf catch-up: acc = [rbx+0x30] + xmm6, clamped to 60.0 on
 * its way to memory, rsi = 0. Up to 60 the fix ends as the original in every register, xmm6 and the frame; past it,
 * and for NaN, with 60.0 in both and the rest the same. The original's sum is checked against C's addition, so the
 * interpreter's doubles are not what makes both agree. (The loop after it is run by the generator, in unicorn.) */
#define ANIM_RVA 0x9a87bc

static void test_anim( unsigned char *orig, unsigned char *fixed, unsigned int rva, unsigned int size )
{
    static const double accs[] = { 0, 0.25, 0.999, 59, -3 };
    static const double dts[] = { 0, 1e-300, 0.5, 1, 1.5, 59, 59.5, 59.75, 60, 60.5, 61, 1e6, 0x1p60,
                                  INFINITY, NAN, -5, -INFINITY };
    const unsigned int at = 128 + 0x30;    /* [rbx + 0x30] in the frame, rbx = FRAME */
    unsigned int i, j, k, r, runs = 0;

    for (i = 0; i < sizeof(accs) / sizeof(accs[0]); i++)
        for (j = 0; j < sizeof(dts) / sizeof(dts[0]); j++)
            for (k = 0; k < 4; k++)
            {
                struct cpu start, a, b;
                double sum = accs[i] + dts[j], got;

                memset( &start, 0, sizeof(start) );
                for (r = 0; r < 16; r++)
                {
                    start.r[r] = rand64();
                    start.x[r][0] = rand64();
                    start.x[r][1] = rand64();
                }
                start.r[3] = start.r[5] = FRAME;
                start.x[6][0] = bits( dts[j] );
                memset( start.frame, 0x5a, sizeof(start.frame) );
                memcpy( start.frame + at, &accs[i], 8 );
                a = b = start;
                a.image = orig;
                b.image = fixed;
                if (run( &a, rva, size ) != rva + size || run( &b, rva, size ) != rva + size)
                {
                    printf( "exe+%#x: does not end at its end\n", rva );
                    abort();
                }
                memcpy( &got, a.frame + at, 8 );
                assert( isnan( sum ) ? isnan( got ) : got == sum );
                for (r = 0; r < 16; r++)
                    assert( a.r[r] == b.r[r] && (r == 6 || !memcmp( a.x[r], b.x[r], 16 )) );
                assert( !a.r[6] && a.x[6][1] == b.x[6][1] );
                if (sum <= 60)
                    assert( a.x[6][0] == b.x[6][0] && !memcmp( a.frame, b.frame, sizeof(a.frame) ) );
                else
                {
                    memcpy( &got, b.frame + at, 8 );
                    assert( got == 60 && dbl( b.x[6][0] ) == 60 );
                    memcpy( b.frame + at, a.frame + at, 8 );
                    assert( !memcmp( a.frame, b.frame, sizeof(a.frame) ) );
                }
                runs++;
            }
    printf( "swf catch-up: clamped to 60 frames, the same below, on %u runs\n", runs );
}

static void test_table( void )
{
    static const uint64_t edges[] = { 0, 1, 2, 3, 4, 5, 0x7fffffff, 0x80000000, 0xaaaaaaaa, 0xfffffffe, 0xffffffff };
    const unsigned int n_edges = sizeof(edges) / sizeof(edges[0]), count = n_edges + (quick ? 40 : 1000);
    unsigned int i, k, grows = 0, reserves = 0, data = 0, anim = 0, checks = 0, pools = 0;
    unsigned char *orig = calloc( 1, fix->size_of_image ), *fixed = calloc( 1, fix->size_of_image );
    static const float ones[4] = { 1, 1, 1, 1 };

    assert( orig && fixed );
    for (i = 0; i < fix->count; i++)
    {
        const struct horizon_game_fix_pattern *pattern = pattern_of( i );
        unsigned int rva = fix->places[i].rva;

        assert( pattern->size && pattern->after_size <= pattern->size && rva + pattern->size <= fix->size_of_image );
        /* in order, none over another */
        assert( i + 1 == fix->count || rva + pattern->size <= fix->places[i + 1].rva );
        memcpy( orig + rva, pattern->before, pattern->size );
        memcpy( fixed + rva, pattern->before, pattern->size );
        if (!pattern->after) continue;
        memcpy( fixed + rva, pattern->after, pattern->after_size );
        memset( fixed + rva + pattern->after_size, 0xcc, pattern->size - pattern->after_size );
    }
    for (i = 0; i < sizeof(old_sites) / sizeof(old_sites[0]); i++)
    {
        for (k = 0; k < fix->count; k++) if (fix->places[k].rva == old_sites[i]) break;
        assert( k < fix->count && pattern_of( k )->after );
    }
    for (i = 0; i < fix->count; i++)
    {
        const struct horizon_game_fix_pattern *pattern = pattern_of( i );
        unsigned int rva = fix->places[i].rva, r;
        struct cpu dry, a, b, start;
        int mul, cmp;

        if (!pattern->after)
        {
            checks++;
            continue;
        }
        if (rva == ANIM_RVA)
        {
            test_anim( orig, fixed, rva, pattern->size );
            anim++;
            continue;
        }
        if (is_pool( pattern ))
        {
            test_pool( pattern, rva );
            pools++;
            continue;
        }
        /* the registers it reads as constants: the multiplier, the reserve's 2^63 */
        memset( &dry, 0, sizeof(dry) );
        dry.image = orig;
        dry.r[5] = FRAME;
        if (run( &dry, rva, pattern->size ) != rva + pattern->size)
        {
            printf( "exe+%#x: the original does not run to its end\n", rva );
            abort();
        }
        mul = dry.mul_src;
        cmp = dry.cmp_src;
        if (mul < 0) data++;
        else if (cmp < 0) grows++;
        else reserves++;
        for (k = 0; k < count; k++)
        {
            memset( &start, 0, sizeof(start) );
            for (r = 0; r < 16; r++)
            {
                start.r[r] = k < n_edges ? edges[k] : rand64() & 0xffffffff;
                start.x[r][0] = rand64();
                start.x[r][1] = rand64();
            }
            start.r[5] = FRAME;
            if (mul >= 0) start.x[mul][0] = bits( 1.5 );
            if (cmp >= 0) start.x[cmp][0] = bits( 9223372036854775808.0 );
            if (mul < 0) memcpy( start.x[6], ones, 16 );
            memset( start.frame, 0x5a, sizeof(start.frame) );
            a = b = start;
            a.image = orig;
            b.image = fixed;
            if (run( &a, rva, pattern->size ) != rva + pattern->size ||
                run( &b, rva, pattern->size ) != rva + pattern->size)
            {
                printf( "exe+%#x: does not end at its end\n", rva );
                abort();
            }
            for (r = 0; r < 16; r++)
                if (a.r[r] != b.r[r] || (r && memcmp( a.x[r], b.x[r], 16 )))
                {
                    printf( "exe+%#x: %s%u differs, x=%#llx: %#llx, fixed %#llx\n", rva, r < 16 && a.r[r] != b.r[r] ?
                            "r" : "xmm", r, (unsigned long long)start.r[0],
                            (unsigned long long)(a.r[r] != b.r[r] ? a.r[r] : a.x[r][0]),
                            (unsigned long long)(a.r[r] != b.r[r] ? b.r[r] : b.x[r][0]) );
                    abort();
                }
            if (mul < 0)
                assert( !memcmp( a.frame, b.frame, sizeof(a.frame) ) && !memcmp( a.x[0], b.x[0], 16 ) );
            else if ((unsigned char)pattern->after[0] == 0x0f && pattern->after[1] == 0x57)
                assert( !b.x[0][0] && !b.x[0][1] );
            else
                assert( !memcmp( b.x[0], start.x[0], 16 ) );
            /* every register x: the original's result is the game's formula in C, so the interpreter's doubles
             * are not what makes both agree */
            if (mul >= 0 && k < n_edges && edges[k] >= 2)
            {
                /* the count is x, or rbp's FRAME when the game counts in rbp */
                uint64_t (*game)( uint64_t ) = cmp < 0 ? grow_game : reserve_game;
                for (r = 0; r < 16; r++)
                    if (a.r[r] != start.r[r] && (a.r[r] == game( edges[k] ) || a.r[r] == game( FRAME ))) break;
                if (r == 16)
                {
                    printf( "exe+%#x: x=%#llx, no register holds the game's formula\n", rva,
                            (unsigned long long)edges[k] );
                    abort();
                }
            }
        }
    }
    assert( grows + reserves + data + anim + pools == patched_count() && data == 1 && anim == 1 && reserves >= 4 &&
            grows >= 17 && pools == POOL_COUNT );
    free( orig );
    free( fixed );
    printf( "table: %u growths, %u reserves, the block of 4 x 1.0f and %u constants: original and fix run the same "
            "on %u counts each; %u pools' chunks of 64 MB\n", grows, reserves, checks, count, pools );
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
    for (i = 0; i < fix->count; i++) memcpy( image + fix->places[i].rva, pattern_of( i )->before, pattern_of( i )->size );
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
    unsigned int i, p, changed = 0, n = patched_count(), last = fix->places[fix->count - 1].rva;
    unsigned char *owner;
    char expect[128];
    int result;

    image = malloc( fix->size_of_image );
    model = malloc( fix->size_of_image );
    owner = calloc( 1, fix->size_of_image );
    assert( image && model && owner );

    /* the build: all, and outside them nothing */
    make_image();
    result = apply( "Mewgenics.exe", 0x6a9c51e5, 0x1574000, 0, fix->size_of_image );
    printf( "%s\n", line );
    assert( result == HORIZON_GAME_FIX_APPLIED );
    snprintf( expect, sizeof(expect), "[GAMEFIX] Mewgenics: %u/%u places patched", n, n );
    assert( !strncmp( line, expect, strlen( expect ) ) );
    for (p = 0; p < fix->count; p++)
        if (pattern_of( p )->after) memset( owner + fix->places[p].rva, 1, pattern_of( p )->size );
    for (p = 0; p < fix->count; p++)
    {
        const struct horizon_game_fix_pattern *pattern = pattern_of( p );
        unsigned int rva = fix->places[p].rva;

        if (!pattern->after) continue;
        for (i = 0; i < pattern->size; i++)
        {
            unsigned char want = i < pattern->after_size ? (unsigned char)pattern->after[i] : 0xcc;
            assert( image[rva + i] == want );
            changed += image[rva + i] != model[rva + i];
        }
    }
    for (i = 0; i < fix->size_of_image; i++) if (!owner[i]) assert( image[i] == model[i] );
    assert( changed > n * 3 );

    /* the name does not matter, the build does: renamed, still fixed */
    make_image();
    assert( apply( "mewgenics_renamed.exe", 0x6a9c51e5, 0x1574000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_APPLIED );
    assert( memcmp( image, model, fix->size_of_image ) );

    /* one byte of any place changed, its first or its last: not one place fixed */
    make_image();
    for (i = 0; i < fix->count; i += quick ? 13 : 1)
    {
        const struct horizon_game_fix_pattern *pattern = pattern_of( i );
        unsigned int at[2] = { 0, pattern->size - 1 }, k;

        for (k = 0; k < 2; k++)
        {
            unsigned int byte = fix->places[i].rva + at[k];

            image[byte] ^= 0x01;
            model[byte] ^= 0x01;
            assert( apply( "Mewgenics.exe", 0x6a9c51e5, 0x1574000, 0, fix->size_of_image ) == HORIZON_GAME_FIX_REFUSED );
            snprintf( expect, sizeof(expect), "[GAMEFIX] Mewgenics: not applied: exe+%#x is not what the fix expects",
                      fix->places[i].rva );
            assert( !strncmp( line, expect, strlen( expect ) ) );
            untouched();
            image[byte] ^= 0x01;
            model[byte] ^= 0x01;
        }
    }
    printf( "%s\n", line );

    /* another build: by its name it is said, by anything else nothing */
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

    /* a view too short for the last place: nothing read past it, nothing fixed */
    assert( apply( "Mewgenics.exe", 0x6a9c51e5, 0x1574000, 0, last + 1 ) == HORIZON_GAME_FIX_REFUSED );
    untouched();

    free( image );
    free( model );
    free( owner );
    printf( "apply: all or nothing, by the build, off by the switch\n" );
}

/* ---- (d) the game's own file ---- */

static int32_t s32( const unsigned char *p ) { int32_t v; memcpy( &v, p, 4 ); return v; }

/* lea rcx, [rip + d] (7); call rel32 (5); then 11 bytes each: mov qword ptr [rip + d], imm32 */
static int is_rip_store( const unsigned char *image, unsigned int at, unsigned int target, uint32_t *imm )
{
    if (memcmp( image + at, "\x48\xc7\x05", 3 ) || at + 11 + s32( image + at + 3 ) != target) return 0;
    memcpy( imm, image + at + 7, 4 );
    return 1;
}

/* every pool's place, from the image the loader mapped (the fix applied): the immediate of the chunk's store in
 * an initializer that calls the pools' constructor with rcx = pool and stores the element, the chunk and 1;
 * and every call of the constructor in .text is one of the table's initializers */
static void test_file_pools( const unsigned char *image, unsigned int size )
{
    const unsigned int ctor = 0x9693d0;
    unsigned int i, at, pools = 0, calls = 0;

    for (i = 0; i < fix->count; i++)
    {
        unsigned int rva = fix->places[i].rva, pool, store = rva - 7;
        uint32_t element, chunk, count;

        if (!is_pool( pattern_of( i ) )) continue;
        assert( store >= 30 && rva + 4 + 11 <= size );
        assert( !memcmp( image + store - 23, "\x48\x8d\x0d", 3 ) && image[store - 16] == 0xe8 );
        pool = store - 16 + s32( image + store - 20 );
        assert( store - 11 + s32( image + store - 15 ) == ctor );
        assert( is_rip_store( image, store - 11, pool + 0x10, &element ) );
        assert( is_rip_store( image, store, pool, &chunk ) && chunk == POOL_CHUNK_FIXED );
        assert( is_rip_store( image, store + 11, pool + 8, &count ) && count == 1 );
        assert( element && element <= POOL_ELEMENT_MAX && ((element + 0xfff) & ~0xfffu) <= chunk );
        pools++;
    }
    for (at = 0x1000; at + 5 <= size && at < 0xe3e684; at++)   /* .text */
        if (image[at] == 0xe8 && at + 5 + s32( image + at + 1 ) == ctor && at >= 7 &&
            !memcmp( image + at - 7, "\x48\x8d\x0d", 3 ))
        {
            for (i = 0; i < fix->count; i++) if (fix->places[i].rva == at + 5 + 11 + 7) break;
            assert( i < fix->count && is_pool( pattern_of( i ) ) );
            calls++;
        }
    assert( pools == POOL_COUNT && calls == POOL_COUNT );
    printf( "the game's file: %u pools, each made by an initializer of the table, chunk 64 MB\n", pools );
}

static void test_file( void )
{
    const char *path = getenv( "WINE_NX_MEWGENICS_EXE" );
    unsigned char *file, *mapped, *copy;
    unsigned int pe, sections, optional, i, stamp, size, reloc_rva, reloc_size, relocs = 0, n = patched_count();
    char expect[128];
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
                assert( at + 8 <= fix->places[p].rva || at >= fix->places[p].rva + pattern_of( p )->size );
        }
        i += block;
    }
    assert( relocs > 1000 );
    memcpy( copy, mapped, size );
    assert( horizon_game_fix_apply( mapped, size, "Mewgenics.exe", stamp, size, 0, line, sizeof(line) ) ==
            HORIZON_GAME_FIX_APPLIED );
    printf( "the game's file: %s\n", line );
    snprintf( expect, sizeof(expect), "[GAMEFIX] Mewgenics: %u/%u places patched", n, n );
    assert( !strncmp( line, expect, strlen( expect ) ) );
    for (i = 0; i < fix->count; i++)
        if (pattern_of( i )->after)
        {
            memcpy( copy + fix->places[i].rva, pattern_of( i )->after, pattern_of( i )->after_size );
            memset( copy + fix->places[i].rva + pattern_of( i )->after_size, 0xcc,
                    pattern_of( i )->size - pattern_of( i )->after_size );
        }
    assert( !memcmp( copy, mapped, size ) );
    printf( "the game's file: %u relocations, none in a place\n", relocs );
    test_file_pools( mapped, size );
    free( file );
    free( mapped );
    free( copy );
}

int main( void )
{
    const char *q = getenv( "WINE_NX_GAME_FIX_QUICK" );

    quick = q && q[0] == '1';
    test_arithmetic();
    test_table();
    test_apply();
    test_file();
    printf( "game fixes: ok\n" );
    return 0;
}
