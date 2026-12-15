/* QueryPerformanceCounter without a system call (fast-qpc): the unix
 * side's usd_init_qpc (dlls/ntdll/unix/virtual.c) and kernelbase's reader
 * (dlls/kernelbase/sync.c) cut out by tests/check_fast_qpc.py, on the host,
 * with the system counter, FEX's RDTSC and CPUID played here.
 *
 * QPC_ARM: the same built for aarch64 (run under qemu-aarch64) and for
 * ARM64EC (built only), where kernelbase reads CNTPCT_EL0 itself; the counter
 * is played by fake_cntpct, as qemu's user mode traps CNTPCT_EL0 the way
 * Linux does. QPC_EXPECT_MACHINE is what the [QPC] line must name. */
#ifndef QPC_EXPECT_MACHINE
#define QPC_EXPECT_MACHINE "x86_64, FEX's RDTSC"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

typedef int BOOL;
typedef unsigned char UCHAR;
typedef unsigned int ULONG;
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
#ifdef _WIN64
typedef unsigned long long ULONG_PTR;  /* LLP64: ARM64EC */
#else
typedef unsigned long ULONG_PTR;
#endif
typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define WINAPI
#define DECLSPEC_HOTPATCH
#define TICKSPERSEC 10000000
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define SHARED_GLOBAL_FLAGS_QPC_BYPASS_ENABLED 0x01
#define SHARED_GLOBAL_FLAGS_QPC_BYPASS_DISABLE_32BIT 0x04

/* The fields of KUSER_SHARED_DATA the two sides use; the page is the real
 * size, and the check script holds ddk/wdm.h to 0x738 bytes. */
typedef struct
{
    LONGLONG QpcFrequency;
    volatile ULONGLONG QpcBias;
    UCHAR volatile QpcBypassEnabled;
    UCHAR QpcShift;
} KUSER_SHARED_DATA;

#include "wine/horizon_qpc.h"

_Static_assert( HORIZON_QPC_OFFSET >= 0x738 && HORIZON_QPC_OFFSET + sizeof(struct horizon_qpc) <= 0x1000,
                "our fields after KUSER_SHARED_DATA, in its page" );
_Static_assert( sizeof(struct horizon_qpc) == 24, "the same layout for i386 and 64-bit readers" );

/* libnx's armTicksToNs, as horizon.c's horizon_ticks_to_interrupt_time uses it: tick * 625
 * wraps past 2^54.7 ticks, 48 years from power-on, so the cases stay under 2^54. */
static unsigned long long horizon_ticks_to_interrupt_time( unsigned long long ticks )
{
    return ticks * 625 / 12 / 100;
}

/* ---- the unix side ---- */
static unsigned long long test_frequency = 19200000, test_now = 123456789012ull;

USD_INIT

/* ---- the machine kernelbase sees under FEX ---- */
static unsigned long long cntpct = 5000000000ull, cntpct_step = 1;
static unsigned int tsc_scale = 6;
static unsigned long long tsc_offset;
static unsigned int cpu_max = 0x16, ext_max = 0x8000001f, invariant = 1;
static unsigned int leaf15[3] = { 1, 64, 19200000 };
static int test_32bit = 1, rtl_calls;

static void fake_rdtsc( ULONG *low, ULONG *high )
{
    unsigned long long tsc = (cntpct << tsc_scale) + tsc_offset;

    cntpct += cntpct_step;
    *low = (ULONG)tsc;
    *high = (ULONG)(tsc >> 32);
}

static void fake_cpuid( unsigned int leaf, unsigned int regs[4] )
{
    memset( regs, 0, 4 * sizeof(*regs) );
    if (leaf == 0) regs[0] = cpu_max;
    else if (leaf == 0x80000000) regs[0] = ext_max;
    else if (leaf == 0x80000007 && ext_max >= 0x80000007) regs[3] = invariant << 8;
    /* Past the highest leaf Intel answers with another leaf's values: these, here. */
    else if (leaf == 0x15) memcpy( regs, leaf15, sizeof(leaf15) );
}

/* CNTPCT_EL0 as an ARM64 kernelbase reads it; tsc_offset plays a counter
 * that is not the unix side's. */
static unsigned long long fake_cntpct(void)
{
    unsigned long long value = cntpct + tsc_offset;

    cntpct += cntpct_step;
    return value;
}

/* ntdll's, through the system call: the unix side's counter. */
static BOOL WINAPI RtlQueryPerformanceCounter( LARGE_INTEGER *counter )
{
    rtl_calls++;
    counter->QuadPart = horizon_ticks_to_interrupt_time( cntpct );
    cntpct += cntpct_step;
    return TRUE;
}

static const KUSER_SHARED_DATA *user_shared_data;

/* ntdll's, to the runtime's log: kernelbase's one [QPC] line, kept here. */
static char qpc_line[512];
static int qpc_lines;

static int WINAPI __wine_dbg_write( const char *str, unsigned int len )
{
    assert( len && len < sizeof(qpc_line) && str[len - 1] == '\n' && !memchr( str, '\n', len - 1 ) );
    memcpy( qpc_line, str, len );
    qpc_line[len] = 0;
    qpc_lines++;
    return len;
}

KERNELBASE

#ifdef QPC_ARM
/* Kept whatever main comes to: the binaries are looked at for the reader as
 * built (its reads of CNTPCT_EL0, its line), and a mutant that main proves
 * fails early must not take them away. */
void qpc_built_init(void);
void qpc_built_init(void) { init_qpc(); }
#endif

/* ---- the cases ---- */
static unsigned char page[4096] __attribute__((aligned(4096)));
static unsigned char other[4096] __attribute__((aligned(4096)));

static void unix_init( int fast, int x86, unsigned long long frequency )
{
    memset( page, 0, sizeof(page) );
    wine_nx_fast_qpc = fast;
    wine_nx_fast_qpc_x86 = x86;
    test_frequency = frequency;
    wine_nx_fast_qpc_note[0] = 0;
    usd_init_qpc( (KUSER_SHARED_DATA *)page );
}

static void reset_machine(void)
{
    cntpct = 5000000000ull;
    cntpct_step = 1;
    tsc_scale = 6;
    tsc_offset = 0;
    cpu_max = 0x16;
    ext_max = 0x8000001f;
    invariant = 1;
    leaf15[0] = 1;
    leaf15[1] = 64;
    leaf15[2] = 19200000;
    test_32bit = 1;
}

static int attach( const void *where )
{
    user_shared_data = where;
    qpc_in_process = FALSE;
    qpc_multiplier = 0;
#ifndef QPC_ARM
    qpc_shift = 0;
#endif
    rtl_calls = 0;
    qpc_lines = 0;
    qpc_line[0] = 0;
    init_qpc();
    /* one line, which says what was decided */
    assert( qpc_lines == 1 );
    assert( !strncmp( qpc_line, "[QPC] kernelbase (" QPC_EXPECT_MACHINE "): QueryPerformanceCounter ",
                      strlen( "[QPC] kernelbase (" QPC_EXPECT_MACHINE "): QueryPerformanceCounter " ) ) );
    assert( !!strstr( qpc_line, qpc_in_process ? " is read in the process, no system call (counter "
                                               : " keeps the system call: " ) );
    return qpc_in_process;
}

/* Every answer is the unix side's for the counter at that moment, in order. */
static void reads_match( int in_process )
{
    unsigned long long last = 0, starts[] = { 0, 1, 47, 48, 5000000000ull, 0x0123456789ull,
                                              (1ull << 40) + 47, (1ull << 50) - 1, (1ull << 54) + 12345 };
    LARGE_INTEGER value;
    unsigned int i, j;
    int calls = rtl_calls;

    for (i = 0; i < ARRAY_SIZE(starts); i++)
    {
        cntpct = starts[i];
        last = 0;
        for (j = 0; j < 3000; j++)
        {
            unsigned long long expect = horizon_ticks_to_interrupt_time( cntpct );

            cntpct_step = 1 + (j % 7);
            assert( QueryPerformanceCounter( &value ) );
            assert( (unsigned long long)value.QuadPart == expect );
            assert( (unsigned long long)value.QuadPart >= last );
            last = value.QuadPart;
        }
    }
    for (i = 0; i < 200000; i++)
    {
        unsigned long long expect;

        cntpct = ((unsigned long long)rand() << 31 ^ (unsigned long long)rand() << 11 ^ rand()) & ((1ull << 54) - 1);
        expect = horizon_ticks_to_interrupt_time( cntpct );
        assert( QueryPerformanceCounter( &value ) );
        assert( (unsigned long long)value.QuadPart == expect );
    }
    if (in_process) assert( rtl_calls == calls );
    else assert( rtl_calls == calls + 9 * 3000 + 200000 );
}

/* said says why in the line */
static void refused( const char *why, const char *said )
{
    assert( !attach( page ) );
    assert( strstr( qpc_line, said ) );
    reads_match( 0 );
    printf( "kernelbase keeps the system call: %s\n", why );
    reset_machine();
}

int main(void)
{
    const struct horizon_qpc *qpc = (const struct horizon_qpc *)(page + HORIZON_QPC_OFFSET);
    const KUSER_SHARED_DATA *usd = (const KUSER_SHARED_DATA *)page;

    /* The header's sums: the high half in 32-bit halves as with __int128,
     * and ticks to 100 ns as libnx's armTicksToNs over the range. */
    {
        unsigned long long edges[] = { 0, 1, 0xffffffffull, 0x100000000ull, 0xffffffffffffffffull,
                                       0x8000000000000000ull, 0xfffffffeffffffffull, 0x7fffffff80000001ull };
        unsigned long long m = horizon_qpc_multiplier( 19200000 ), t;
        unsigned int i, j;

        assert( m == (unsigned long long)((((unsigned __int128)10000000 << 64) + 19200000 - 1) / 19200000) );
        assert( !horizon_qpc_multiplier( 10000000 ) && !horizon_qpc_multiplier( 0x100000000ull ) );
        for (i = 0; i < ARRAY_SIZE(edges); i++)
            for (j = 0; j < ARRAY_SIZE(edges); j++)
                assert( horizon_qpc_mulhi( edges[i], edges[j] ) ==
                        (unsigned long long)(((unsigned __int128)edges[i] * edges[j]) >> 64) );
        for (i = 0; i < 1000000; i++)
        {
            unsigned long long a = (unsigned long long)rand() << 33 ^ (unsigned long long)rand() << 17 ^ rand();
            unsigned long long b = (unsigned long long)rand() << 34 ^ (unsigned long long)rand() << 3 ^ rand();

            assert( horizon_qpc_mulhi( a, b ) == (unsigned long long)(((unsigned __int128)a * b) >> 64) );
        }
        for (t = 0; t < 200000; t++) assert( horizon_qpc_100ns( t, m ) == horizon_ticks_to_interrupt_time( t ) );
        for (i = 0; i < 1000000; i++)
        {
            t = ((unsigned long long)rand() << 31 ^ (unsigned long long)rand() << 7 ^ rand()) & ((1ull << 54) - 1);
            t -= t % 48;  /* a whole number of 100 ns: rounding down shows here */
            assert( horizon_qpc_100ns( t, m ) == horizon_ticks_to_interrupt_time( t ) );
            assert( horizon_qpc_100ns( t + 47, m ) == horizon_ticks_to_interrupt_time( t + 47 ) );
        }
        puts( "header: high half exact in halves, ticks in 100 ns as armTicksToNs up to 2^54" );
    }

    /* The unix side. */
    unix_init( 1, 1, 19200000 );
    assert( usd->QpcBypassEnabled == HORIZON_QPC_BYPASS && !(usd->QpcBypassEnabled & SHARED_GLOBAL_FLAGS_QPC_BYPASS_ENABLED) );
    assert( usd->QpcFrequency == TICKSPERSEC && !usd->QpcShift && !usd->QpcBias );
    assert( qpc->magic == HORIZON_QPC_MAGIC && qpc->frequency == 19200000 && qpc->page == (ULONG_PTR)page );
    assert( qpc->multiplier == horizon_qpc_multiplier( 19200000 ) );
    assert( strstr( wine_nx_fast_qpc_note, "19200000 Hz" ) && strstr( wine_nx_fast_qpc_note, "by FEX's RDTSC" ) );
    unix_init( 1, 0, 19200000 );
    assert( usd->QpcBypassEnabled == (HORIZON_QPC_BYPASS | SHARED_GLOBAL_FLAGS_QPC_BYPASS_DISABLE_32BIT) );
    assert( strstr( wine_nx_fast_qpc_note, "(Box64)" ) );
    unix_init( 0, 1, 19200000 );
    assert( !usd->QpcBypassEnabled && !qpc->magic && usd->QpcFrequency == TICKSPERSEC );
    assert( strstr( wine_nx_fast_qpc_note, "as before" ) );
    unix_init( 1, 1, 24000000 );
    assert( !usd->QpcBypassEnabled && !qpc->magic && usd->QpcFrequency == TICKSPERSEC );
    assert( strstr( wine_nx_fast_qpc_note, "24000000 Hz" ) );
    unix_init( 1, 1, 10000000 );
    assert( !usd->QpcBypassEnabled && !qpc->magic );
    puts( "unix side: on with the 32-bit bit per translator, off by fast-qpc, off for a counter armTicksToNs does not know" );

#ifndef QPC_ARM
    /* kernelbase on that page. */
    reset_machine();
    unix_init( 1, 1, 19200000 );
    assert( attach( page ) && rtl_calls == 1 && qpc_shift == 6 );
    assert( strstr( qpc_line, "(counter 19200000 Hz, TSC shift 6)\n" ) );
    reads_match( 1 );
    tsc_scale = 0;  /* FEX_SMALLTSCSCALE=0 */
    leaf15[1] = 1;
    assert( attach( page ) && qpc_shift == 0 );
    reads_match( 1 );
    reset_machine();
    test_32bit = 0;
    unix_init( 1, 0, 19200000 );
    assert( attach( page ) );  /* Windows' flag stops 32-bit readers only */
    reads_match( 1 );
    reset_machine();
    puts( "kernelbase reads the counter itself: FEX's TSC scale 6 and 0, the same values as the system call, in order" );

    unix_init( 1, 0, 19200000 );
    refused( "a 32-bit game on Box64 (QPC_BYPASS_DISABLE_32BIT)", "system call: a 32-bit game on Box64" );
    unix_init( 0, 1, 19200000 );
    refused( "fast-qpc off", "system call: the unix side does not allow it" );
    unix_init( 1, 1, 24000000 );
    refused( "a counter the unix side refused", "system call: the unix side does not allow it" );
    unix_init( 1, 1, 19200000 );
    cpu_max = 0xd;
    refused( "no CPUID leaf 0x15", "system call: no CPUID leaf 0x15\n" );
    ext_max = 0x80000006;
    refused( "no CPUID leaf 0x80000007", "system call: no CPUID leaf 0x80000007\n" );
    invariant = 0;
    refused( "the TSC not invariant", "system call: the TSC is not invariant" );
    leaf15[2] = 24000000;
    refused( "CPUID gives another counter rate", "system call: CPUID 0x15 does not give" );
    leaf15[0] = 2;
    refused( "CPUID gives a rate not over 1", "system call: CPUID 0x15 does not give" );
    leaf15[1] = 96;
    refused( "a TSC scale not a power of two", "system call: CPUID 0x15 does not give" );
    tsc_offset = 1000000000000ull;
    refused( "the TSC counts from elsewhere (the system call is not between two reads)",
             "system call: the system call's " );
    tsc_scale = 5;
    refused( "the TSC runs at half the rate CPUID gives", " is not between two reads, " );
    memcpy( other, page, sizeof(page) );
    assert( !attach( other ) );
    assert( strstr( qpc_line, "system call: a copy of the page" ) );
    reads_match( 0 );
    puts( "kernelbase keeps the system call: a copy of the page (0x7ffe0000 served from elsewhere)" );
#else
    /* kernelbase on that page, reading CNTPCT_EL0 itself: no CPUID, no shift. */
    reset_machine();
    unix_init( 1, 1, 19200000 );
    assert( attach( page ) && rtl_calls == 1 );
    assert( strstr( qpc_line, "(counter 19200000 Hz, TSC shift 0)\n" ) );
    reads_match( 1 );
    reset_machine();
    unix_init( 1, 0, 19200000 );
    assert( attach( page ) );  /* Windows' flag stops 32-bit readers only */
    reads_match( 1 );
    reset_machine();
    puts( "kernelbase reads CNTPCT_EL0 itself: the same values as the system call, in order, Box64's flag aside" );

    unix_init( 0, 1, 19200000 );
    refused( "fast-qpc off", "system call: the unix side does not allow it" );
    unix_init( 1, 1, 24000000 );
    refused( "a counter the unix side refused", "system call: the unix side does not allow it" );
    unix_init( 1, 1, 19200000 );
    tsc_offset = 1000000000000ull;
    refused( "the counter counts from elsewhere (the system call is not between two reads)",
             "system call: the system call's " );
    memcpy( other, page, sizeof(page) );
    assert( !attach( other ) );
    assert( strstr( qpc_line, "system call: a copy of the page" ) );
    reads_match( 0 );
    puts( "kernelbase keeps the system call: a copy of the page (0x7ffe0000 served from elsewhere)" );
#endif
    ((struct horizon_qpc *)(page + HORIZON_QPC_OFFSET))->magic = 0;
    refused( "no magic", "system call: no Autorun fields in the page (magic)\n" );
    unix_init( 1, 1, 19200000 );
    ((struct horizon_qpc *)(page + HORIZON_QPC_OFFSET))->multiplier = 0;
    refused( "no multiplier", "system call: no multiplier\n" );
    puts( "kernelbase says once in the log which way it reads the counter, and why not in the process" );
    puts( "fast QPC: all cases passed" );
    return 0;
}
