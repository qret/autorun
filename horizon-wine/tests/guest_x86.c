/* Host test for where a WoW64 thread's x86 code stands (source/thread_profile.h:
 * nx_prof_guest_x86, nx_prof_x86_after_call, nx_prof_x86_scan). The layouts
 * are written with literal offsets -- Wine's TEB and I386_CONTEXT, FEX's TLS
 * slots and CPUState, FEX-2611's CHPEv2 CPU area -- so a wrong constant in
 * the header fails here. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "thread_profile.h"

#define BASE 0x10000u
#undef TEB
#define TEB    0x10000u   /* the thread's 64-bit TEB */
#define CPU    0x12000u   /* WOW64_CPURESERVED: Flags, Machine, then I386_CONTEXT */
#define STATE  0x14000u   /* FEX's InternalThreadState */
#define FRAME  0x14100u   /* its CpuStateFrame */
#define CHPE   0x13000u   /* FEX-2611's CHPE_V2_CPU_AREA_INFO: InSimulation first */
static unsigned char memory[0x10000];
static int flip_control;
static unsigned int control_reads;

static int readable( uint64_t address, uint64_t size )
{
    return address >= BASE && size <= sizeof(memory) && address - BASE <= sizeof(memory) - size;
}

static uint64_t read64( uint64_t address )
{
    uint64_t value;

    assert( readable( address, 8 ) && !(address & 7) );
    memcpy( &value, memory + (address - BASE), 8 );
    return value;
}

static uint32_t read32( uint64_t address )
{
    uint32_t value;

    assert( readable( address, 4 ) && !(address & 3) );
    memcpy( &value, memory + (address - BASE), 4 );
    /* FEX going back into translated code while the state is read. */
    if (address == TEB + 0x1508 && flip_control && ++control_reads > 1) value |= 1;
    if (address == CHPE && flip_control && ++control_reads > 1) value |= 0xff;
    return value;
}

static void put64( uint64_t address, uint64_t value ) { memcpy( memory + (address - BASE), &value, 8 ); }
static void put32( uint64_t address, uint32_t value ) { memcpy( memory + (address - BASE), &value, 4 ); }
static void put16( uint64_t address, uint16_t value ) { memcpy( memory + (address - BASE), &value, 2 ); }


static const struct nx_prof_memory mem = { readable, read64, read32 };

static int is_return( uint32_t address )
{
    return address == 0x00401234 || address == 0x7b001000 || address == 0x00402000 || address == 0x00403000;
}

static void reset( uint16_t machine )
{
    memset( memory, 0, sizeof(memory) );
    flip_control = 0;
    control_reads = 0;
    put64( TEB + 0x1488, CPU );              /* TlsSlots[WOW64_TLS_CPURESERVED] */
    put16( CPU + 2, machine );
    put32( CPU + 4 + 0xb8, 0x7bc12345 );     /* Eip: Box64's continuation, or FEX's stale one */
    put32( CPU + 4 + 0xc4, 0x0019f000 );     /* Esp */
    put32( CPU + 4 + 0xb4, 0x0019f100 );     /* Ebp */
}

static void fex( uint32_t control )
{
    put64( TEB + 0x1500, STATE );            /* TlsSlots[WOW64_TLS_MAX_NUMBER - 3] */
    put32( TEB + 0x1508, control );          /* TlsSlots[WOW64_TLS_MAX_NUMBER - 2] */
    put64( STATE, FRAME );                   /* CurrentFrame = &BaseFrameState */
    put64( FRAME + 24, 0x00000000004a1b2cull );         /* rip */
    put64( FRAME + 32 + 4 * 8, 0xffffffff0018e000ull ); /* gregs[RSP] */
    put64( FRAME + 32 + 5 * 8, 0x000000000018e040ull ); /* gregs[RBP] */
}

int main(void)
{
    struct nx_prof_x86_regs regs;
    uint32_t out[8], words[8];
    unsigned int n;

    /* Box64: the CPU area holds the continuation of the last gate. */
    reset( 0x14c );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_CPU_AREA );
    assert( regs.eip == 0x7bc12345 && regs.esp == 0x0019f000 && regs.ebp == 0x0019f100 );

    /* FEX at a system call: its own state, not the stale CPU area. */
    reset( 0x14c );
    fex( 0 );
    memset( &regs, 0, sizeof(regs) );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_FEX );
    assert( regs.eip == 0x004a1b2c && regs.esp == 0x0018e000 && regs.ebp == 0x0018e040 );
    /* PAUSED alone (bit 1) does not change that. */
    put32( TEB + 0x1508, 2 );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_FEX );

    /* FEX inside translated code: no address to give. */
    put32( TEB + 0x1508, 1 );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_IN_JIT );
    /* The CPU area newer than FEX's state (after a suspend). */
    put32( TEB + 0x1508, 4 );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_FEX_AREA );
    assert( regs.eip == 0x7bc12345 && regs.esp == 0x0019f000 );

    /* Back into translated code while being read. */
    put32( TEB + 0x1508, 0 );
    flip_control = 1;
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );
    flip_control = 0;

    /* A state that does not hold together: the frame outside its thread
     * state, or at its very start; the thread state unmapped. */
    put64( STATE, STATE + 0x10000 );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );
    put64( STATE, STATE );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );
    put64( TEB + 0x1500, 0x90000000ull );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );

    /* FEX-2611: no control word; InSimulation of its CHPEv2 area (TEB 0x1788)
     * says translated code, and at a gate its state is exact. */
    reset( 0x14c );
    fex( 1 );                                /* a stale control word is not read */
    put64( TEB + 0x1788, CHPE );
    memset( &regs, 0, sizeof(regs) );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_FEX );
    assert( regs.eip == 0x004a1b2c && regs.esp == 0x0018e000 && regs.ebp == 0x0018e040 );
    put32( CHPE, 0xff );                     /* InSimulation = -1 */
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_IN_JIT );
    put32( CHPE, 0x100 );                    /* InSyscallCallback alone */
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_FEX );
    put32( CHPE, 0 );
    flip_control = 1;                        /* back into translated code while read */
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );
    flip_control = 0;
    put64( TEB + 0x1788, 0x90000000ull );    /* an area that is not there */
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );
    put64( TEB + 0x1788, CHPE + 4 );         /* nor one out of line */
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );

    /* Not a 32-bit WoW64 thread: a 64-bit one's CPU area, none, no TEB. */
    reset( 0xaa64 );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );
    reset( 0x14c );
    put64( TEB + 0x1488, 0 );
    assert( nx_prof_guest_x86( TEB, &mem, &regs ) == NX_PROF_X86_UNKNOWN );
    assert( nx_prof_guest_x86( 0, &mem, &regs ) == NX_PROF_X86_UNKNOWN );

    /* A fixed-low game's stack in its alias window: guest 0x8000 is reached at
     * 0x18000. The frame chain goes by guest addresses and reads through it. */
    reset( 0x14c );
    put32( 0x18010, 0x8020 ); put32( 0x18014, 0x00401000 );
    put32( 0x18020, 0x7000 ); put32( 0x18024, 0x00402000 );
    n = nx_prof_x86_frames_moved( 0x8000, 0x8010, 0x8000, 0x9000, 0x10000, read32, out, 8 );
    assert( n == 2 && out[0] == 0x00401000 && out[1] == 0x00402000 );
    assert( nx_prof_x86_frames_moved( 0x8000, 0x8010, 0x8000, 0x8014, 0x10000, read32, out, 8 ) == 0 );

    /* The bytes before a return address that end in a call. */
    {
        static const struct { unsigned char code[8]; int call; } cases[] = {
            { { 0x90, 0x90, 0x90, 0xe8, 0x10, 0x20, 0x30, 0x40 }, 1 },  /* call rel32 */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0xd0 }, 1 },  /* call eax */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x16 }, 1 },  /* call [esi] */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x56, 0x08 }, 1 },  /* call [esi+8] */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x55, 0xf8 }, 1 },  /* call [ebp-8] */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x14, 0x83 }, 1 },  /* call [ebx+eax*4] */
            { { 0x90, 0x90, 0x90, 0x90, 0xff, 0x54, 0x24, 0x04 }, 1 },  /* call [esp+4] */
            { { 0x90, 0x90, 0xff, 0x15, 0x00, 0x10, 0x40, 0x00 }, 1 },  /* call [0x401000] */
            { { 0x90, 0x90, 0xff, 0x91, 0x00, 0x01, 0x00, 0x00 }, 1 },  /* call [ecx+0x100] */
            { { 0x90, 0xff, 0x94, 0x24, 0x00, 0x01, 0x00, 0x00 }, 1 },  /* call [esp+0x100] */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0xe0 }, 0 },  /* jmp eax */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x30 }, 0 },  /* push [eax] */
            { { 0x90, 0x90, 0x90, 0xb8, 0xe8, 0x00, 0x00, 0x00 }, 0 },  /* mov eax, 0xe8 */
            { { 0x90, 0x90, 0x90, 0x90, 0x90, 0xff, 0x64, 0x24 }, 0 },  /* jmp [esp+..] */
            { { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 },
        };
        unsigned int i;

        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            assert( nx_prof_x86_after_call( cases[i].code ) == cases[i].call );
    }

    /* The stack scan: return addresses only, each once, after those the frame
     * chain already gave, and no more than asked for. */
    words[0] = 5; words[1] = 0x00401234; words[2] = 0x0019f080; words[3] = 0x00401234;
    words[4] = 0x7b001000; words[5] = 0x10; words[6] = 0x00402000; words[7] = 0x00403000;
    out[0] = 0x7b001000;
    {
        n = nx_prof_x86_scan( words, 8, is_return, out, 1, 8 );
        assert( n == 4 && out[0] == 0x7b001000 && out[1] == 0x00401234 && out[2] == 0x00402000 && out[3] == 0x00403000 );
        n = nx_prof_x86_scan( words, 8, is_return, out, 1, 2 );
        assert( n == 2 && out[1] == 0x00401234 );
    }
    puts( "Guest x86: FEX's state at a gate, the CPU area for Box64 or a newer context, nothing in translated "
          "code or a state that does not hold; calls before return addresses; the stack scan passed" );
    return 0;
}
