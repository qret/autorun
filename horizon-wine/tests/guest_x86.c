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

/* A 64-bit game's thread under FEX-2611 as ARM64EC: its CHPEv2 area (the
 * x86 tests' CHPE), its InternalThreadState and CpuStateFrame (64-aligned,
 * Thread pointing back at 0x528), and one translated block: the
 * JITCodeHeader, code, the JITCodeTail at 0x500 and five RIP entries, one
 * of each vl64pair form and a negative guest step. */
#define THREAD64 0x15000u
#define FRAME64  0x150c0u
#define BLOCK    0x17000u
#define TAIL     (BLOCK + 0x500u)
#define ENTRY    0x140001000ull
#define OBJ      0x16000u                  /* what rbx points at: the double at +0x30 */
#define FIELD    0x401e000000000000ull     /* 7.5 */
#define XMM6_LO  0x404e000000000000ull     /* 60.0 */
#define XMM6_HI  0x1111111111111111ull
#define XMM7_LO  0x3ff0000000000000ull     /* 1.0 */
#define XMM7_HI  0x2222222222222222ull

static void fex64( unsigned int back )
{
    static const unsigned char entries[] = {
        0x23,                                             /* vl8: host +0x10, guest +3 */
        0x8c, 0x10,                                       /* vl16: host +0x40, guest +12 */
        0xbb, 0x08,                                       /* vl16: host +0x20, guest -5 */
        0xc0, 0x00, 0x04, 0, 0, 100, 0, 0, 0,             /* vl32: host +0x400, guest +100 */
        0xe0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,  /* vl64: host +8, guest +2^32 */
    };

    reset( 0 );
    put64( TEB + 0x1788, CHPE );             /* ChpeV2CpuAreaInfo */
    put32( CHPE, 1 );                        /* InSimulation */
    put64( CHPE + 0x30, FRAME64 );           /* EmulatorData[0] */
    put64( CHPE + 0x38, THREAD64 );          /* EmulatorData[1] */
    put64( FRAME64 + back, THREAD64 );       /* Thread */
    put64( FRAME64 + 0, BLOCK );             /* State.InlineJITBlockHeader */
    put64( FRAME64 + 24, 0x140222000ull );   /* State.rip */
    put64( FRAME64 + 32 + 4 * 8, 0x7ff000ull );  /* State.gregs[RSP] */
    put64( FRAME64 + 32 + 5 * 8, 0x7ff100ull );  /* State.gregs[RBP] */
    put32( BLOCK, 0x500 );                   /* OffsetToBlockTail */
    put64( TAIL + 0, 0x550 );                /* Size, header to the entries' end */
    put64( TAIL + 8, ENTRY );                /* RIP */
    put64( TAIL + 16, 0x40 );                /* GuestSize */
    put32( TAIL + 24, 5 );                   /* NumberOfRIPEntries */
    put32( TAIL + 28, 40 );                  /* OffsetToRIPEntries: sizeof(JITCodeTail) */
    memcpy( memory + (TAIL + 40 - BASE), entries, sizeof(entries) );
    put64( OBJ + 0x30, FIELD );
    put64( OBJ + 0x38, 0x5555555555555555ull );
}

static uint64_t x64_rip( uint64_t pc )
{
    struct nx_prof_host_regs host = { pc, 0, 0x7f0000, 0x7fe000, FRAME64, 0x7fe080, OBJ,
                                      { XMM6_LO, XMM6_HI }, { XMM7_LO, XMM7_HI }, 0, 0 };
    struct nx_prof_x64_regs regs;

    assert( nx_prof_guest_x64( TEB, &host, &mem, &regs ) == NX_PROF_X64_EXACT );
    assert( regs.rsp == 0x7fe000 && regs.rbp == 0x7fe080 && regs.block == ENTRY );
    /* in a block the host registers are the guest's: rbx (x27), xmm6 and xmm7 (v6, v7), and [rbx+0x30] */
    assert( regs.guest && regs.rbx == OBJ && regs.field_read && regs.field == FIELD );
    assert( regs.xmm6[0] == XMM6_LO && regs.xmm6[1] == XMM6_HI && regs.xmm7[0] == XMM7_LO && regs.xmm7[1] == XMM7_HI );
    return regs.rip;
}

/* A 32-bit WoW64 thread under FEX-2611 in the same block: its frame from
 * the TLS slot (the x86 tests' STATE and FRAME), pointing back at it; its
 * CHPEv2 area holds InSimulation and no frame of its own; the block's entry
 * a 32-bit address. */
#define ENTRY32  0x00401000u
#define RIP32    0x004a1b2cu   /* State.rip, as fex() writes it */
#define ESP32    0x0019e000u
#define EBP32    0x0019e040u

static void fex32( void )
{
    fex64( 0x528 );
    put16( CPU + 2, 0x14c );                 /* Machine: I386 */
    put64( CHPE + 0x30, 0 );                 /* EmulatorData: a WoW64 thread's are empty */
    put64( CHPE + 0x38, 0 );
    fex( 0 );
    put64( FRAME + 0x528, STATE );           /* Thread */
    put64( FRAME + 0, BLOCK );               /* State.InlineJITBlockHeader */
    put64( TAIL + 8, ENTRY32 );              /* RIP */
}

static enum nx_prof_x64_where x86_jit( uint64_t pc, uint64_t lr, uint64_t x28, struct nx_prof_x64_regs *r )
{
    /* x23 and x29 set apart from esp and ebp: those are x8 and x9 for a 32-bit guest. */
    struct nx_prof_host_regs host = { pc, lr, 0x7f0000, 0x7fe000, x28, 0x7fe080, OBJ, { 0, 0 }, { 0, 0 },
                                      0xdead000000000000ull | ESP32, EBP32 };

    return nx_prof_guest_x86_jit( TEB, &host, &mem, r );
}

static int is_return64( uint64_t address )
{
    return address == 0x140010000ull || address == 0x7ffa0000ull;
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
    /* x64 under FEX-2611: the guest instruction inside a block, entry by entry. */
    fex64( 0x528 );
    assert( x64_rip( BLOCK + 0x8 ) == ENTRY );
    assert( x64_rip( BLOCK + 0x10 ) == ENTRY + 3 );
    assert( x64_rip( BLOCK + 0x4c ) == ENTRY + 3 );
    assert( x64_rip( BLOCK + 0x50 ) == ENTRY + 15 );
    assert( x64_rip( BLOCK + 0x70 ) == ENTRY + 10 );
    assert( x64_rip( BLOCK + 0x46c ) == ENTRY + 10 );
    assert( x64_rip( BLOCK + 0x470 ) == ENTRY + 110 );
    assert( x64_rip( BLOCK + 0x478 ) == ENTRY + 110 + 0x100000000ull );
    assert( x64_rip( BLOCK + 0x54c ) == ENTRY + 110 + 0x100000000ull );
    {
        struct nx_prof_host_regs host = { BLOCK + 0x550, BLOCK + 0x70, 0x7f0000, 0x7fe000, FRAME64, 0x7fe080, OBJ,
                                          { XMM6_LO, XMM6_HI }, { XMM7_LO, XMM7_HI }, 0, 0 };
        struct nx_prof_x64_regs r;

        /* In code the block called: the call's instruction, by lr; rbp not sure, nor rbx and the xmm. */
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_CALLED );
        assert( r.rip == ENTRY + 15 && r.rsp == 0x7fe000 && !r.rbp && r.block == ENTRY );
        assert( !r.guest && !r.field_read && !r.rbx && !r.xmm6[0] && !r.xmm7[0] );
        /* Neither in it: State.rip, the dispatcher's next block. */
        host.lr = BLOCK + 0x550;
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_DISPATCH );
        assert( r.rip == 0x140222000ull && r.rsp == 0x7fe000 && !r.guest && !r.field_read );
        /* In the block, rbx at what can not be read as a double: unaligned, unmapped, wrapping past the top --
         * the registers still, the field not. */
        host.pc = BLOCK + 0x10;
        host.x27 = OBJ + 4;
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_EXACT );
        assert( r.guest && r.rbx == OBJ + 4 && !r.field_read && r.xmm6[0] == XMM6_LO );
        host.x27 = 0x90000000ull;
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_EXACT && r.guest && !r.field_read );
        host.x27 = 0xfffffffffffffff8ull;
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_EXACT && r.guest && !r.field_read );
        host.x27 = OBJ;
        host.pc = BLOCK + 0x550;
        /* lr at the block's very start is no call from it. */
        host.lr = BLOCK;
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_DISPATCH );
        /* x28 not the frame: FEX's own code, State as it was written. */
        host.x28 = 0;
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_FEX );
        assert( r.rip == 0x140222000ull && r.rsp == 0x7ff000 && r.rbp == 0x7ff100 && !r.guest );
        /* Out of translated code: the stack is sp. */
        host.x28 = FRAME64;
        put32( CHPE, 0 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_NATIVE );
        assert( r.rsp == 0x7f0000 && !r.rip && !r.guest );
        put32( CHPE, 1 );
        /* FEX-2609's back pointer is as good; none, or a frame unaligned, far
         * from its thread or unmapped, is no FEX thread. */
        fex64( 0x5e0 );
        assert( x64_rip( BLOCK + 0x50 ) == ENTRY + 15 );
        fex64( 0x530 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        fex64( 0x528 );
        put64( CHPE + 0x30, FRAME64 + 8 ); put64( FRAME64 + 8 + 0x528, THREAD64 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        put64( CHPE + 0x30, FRAME64 + 0x10000 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        put64( CHPE + 0x30, 0x90000000ull );
        put64( CHPE + 0x38, 0x90000000ull - 0x40 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        put64( TEB + 0x1788, 0 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        assert( nx_prof_guest_x64( 0, &host, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        /* A block that does not hold together leaves State.rip: no header, a
         * tail past the memory, a size that does not cover the tail. */
        fex64( 0x528 );
        host.pc = BLOCK + 0x10;
        put64( FRAME64, 0 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_DISPATCH && !r.block );
        put64( FRAME64, BLOCK );
        put32( BLOCK, 0x7fffff0 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_DISPATCH && !r.block );
        put32( BLOCK, 0x500 );
        put64( TAIL, 0x510 );
        assert( nx_prof_guest_x64( TEB, &host, &mem, &r ) == NX_PROF_X64_DISPATCH && !r.block );
        /* A count of entries past the real ones reads on to the block's end
         * and no further (the padding after decodes as host +4, guest +1, as
         * it would for FEX). */
        put64( TAIL, 0x550 );
        put32( TAIL + 24, 0xffffffffu );
        assert( x64_rip( BLOCK + 0x478 ) == ENTRY + 110 + 0x100000000ull );
        assert( x64_rip( BLOCK + 0x54c ) == ENTRY + 110 + 0x100000000ull + 9 );
    }
    /* A 32-bit WoW64 thread under FEX: the block's instruction, esp and ebp
     * from x8 and x9 in it alone; by lr; the block's start or State.rip
     * outside; FEX's own code; out of translated code. */
    {
        struct nx_prof_x64_regs r;
        uint64_t guest = 0;

        fex32();
        assert( nx_prof_guest_x64( TEB, &(struct nx_prof_host_regs){ BLOCK + 0x50, 0, 0, 0, FRAME, 0, 0, { 0, 0 },
                                                                      { 0, 0 }, 0, 0 }, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        assert( x86_jit( BLOCK + 0x8, 0, FRAME, &r ) == NX_PROF_X64_EXACT && r.rip == ENTRY32 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_EXACT );
        assert( r.rip == ENTRY32 + 15 && r.block == ENTRY32 && r.rsp == ESP32 && r.rbp == EBP32 && !r.guest );
        assert( x86_jit( BLOCK + 0x70, 0, FRAME, &r ) == NX_PROF_X64_EXACT && r.rip == ENTRY32 + 10 );
        assert( nx_prof_fex_way( NX_PROF_X64_EXACT, &r, &guest ) == NX_PROF_FEX_EXACT && guest == ENTRY32 + 10 );
        assert( x86_jit( BLOCK + 0x550, BLOCK + 0x70, FRAME, &r ) == NX_PROF_X64_CALLED );
        assert( r.rip == ENTRY32 + 15 && r.block == ENTRY32 && !r.rsp && !r.rbp );
        assert( nx_prof_fex_way( NX_PROF_X64_CALLED, &r, &guest ) == NX_PROF_FEX_CALLED && guest == ENTRY32 + 15 );
        /* Out of the block, lr too: the block it last entered, by its first instruction. */
        assert( x86_jit( BLOCK + 0x550, BLOCK + 0x550, FRAME, &r ) == NX_PROF_X64_DISPATCH );
        assert( r.rip == RIP32 && r.block == ENTRY32 && !r.rsp );
        assert( nx_prof_fex_way( NX_PROF_X64_DISPATCH, &r, &guest ) == NX_PROF_FEX_BLOCK && guest == ENTRY32 );
        /* No block: State.rip, the next block's; nor that: nothing. */
        put64( FRAME, 0 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_DISPATCH && !r.block );
        assert( nx_prof_fex_way( NX_PROF_X64_DISPATCH, &r, &guest ) == NX_PROF_FEX_NEXT && guest == RIP32 );
        put64( FRAME + 24, 0 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_DISPATCH );
        assert( nx_prof_fex_way( NX_PROF_X64_DISPATCH, &r, &guest ) == NX_PROF_FEX_LOST );
        fex32();
        /* x28 not the frame: FEX's own code, not the game's. */
        assert( x86_jit( BLOCK + 0x50, 0, 0, &r ) == NX_PROF_X64_FEX && r.rip == RIP32 );
        assert( nx_prof_fex_way( NX_PROF_X64_FEX, &r, &guest ) == NX_PROF_FEX_OWN );
        /* InSimulation clear: out of translated code, counted as before. */
        put32( CHPE, 0 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_NATIVE );
        assert( nx_prof_fex_way( NX_PROF_X64_NATIVE, &r, &guest ) == -1 );
        /* FEX-2609: no CHPEv2 area, its control word's IN_JIT instead; its back pointer. */
        put64( TEB + 0x1788, 0 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_NATIVE );
        put32( TEB + 0x1508, 1 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_EXACT && r.rip == ENTRY32 + 15 );
        put64( FRAME + 0x528, 0 );
        put64( FRAME + 0x5e0, STATE );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_EXACT && r.rip == ENTRY32 + 15 );
        /* Not FEX's: no back pointer, a frame away from its thread or unaligned, not an x86 thread, an x64 one. */
        put64( FRAME + 0x5e0, 0 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_UNKNOWN );
        fex32();
        put64( STATE, FRAME + 0x10000 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_UNKNOWN );
        put64( STATE, STATE - 0x40 );
        put64( STATE - 0x40 + 0x528, STATE );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_UNKNOWN );
        put64( STATE, FRAME + 4 );
        put64( FRAME + 4 + 0x528, STATE );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME + 4, &r ) == NX_PROF_X64_UNKNOWN );
        fex32();
        put16( CPU + 2, 0x8664 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME, &r ) == NX_PROF_X64_UNKNOWN );
        assert( nx_prof_fex_way( NX_PROF_X64_UNKNOWN, &r, &guest ) == -1 );
        fex64( 0x528 );
        assert( x86_jit( BLOCK + 0x50, 0, FRAME64, &r ) == NX_PROF_X64_UNKNOWN );
        assert( nx_prof_guest_x86_jit( 0, &(struct nx_prof_host_regs){ 0 }, &mem, &r ) == NX_PROF_X64_UNKNOWN );
        /* Which ways are the game's. */
        assert( nx_prof_fex_guest( NX_PROF_FEX_EXACT ) && nx_prof_fex_guest( NX_PROF_FEX_CALLED ) &&
                nx_prof_fex_guest( NX_PROF_FEX_BLOCK ) && nx_prof_fex_guest( NX_PROF_FEX_NEXT ) );
        assert( !nx_prof_fex_guest( NX_PROF_FEX_OWN ) && !nx_prof_fex_guest( NX_PROF_FEX_LOST ) &&
                !nx_prof_fex_guest( -1 ) );
    }
    /* Each vl64pair form, as FEX's encoder writes it, and a short one. */
    {
        static const unsigned char vl[][17] = {
            { 0x7f }, { 0x80 | 0x20, 0x80 }, { 0xc0, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x80 },
        };
        uint64_t arm, x86;

        assert( nx_prof_vl64pair( vl[0], 1, &arm, &x86 ) == 1 && arm == 64 && x86 == 8 );
        assert( nx_prof_vl64pair( vl[1], 2, &arm, &x86 ) == 2 && (int64_t)arm == -512 && (int64_t)x86 == -32 );
        assert( nx_prof_vl64pair( vl[2], 9, &arm, &x86 ) == 9 && (int64_t)arm == -1 && (int64_t)x86 == INT32_MIN );
        assert( nx_prof_vl64pair( vl[2], 8, &arm, &x86 ) == 0 && nx_prof_vl64pair( vl[1], 1, &arm, &x86 ) == 0 );
    }
    /* The 64-bit stack scan. */
    {
        uint64_t w64[6] = { 5, 0x140010000ull, 0x7fe000, 0x140010000ull, 0x7ffa0000ull, 0x140020000ull }, o64[4];

        n = nx_prof_x64_scan( w64, 6, is_return64, o64, 0, 4 );
        assert( n == 2 && o64[0] == 0x140010000ull && o64[1] == 0x7ffa0000ull );
        assert( nx_prof_x64_scan( w64, 6, is_return64, o64, 0, 1 ) == 1 );
    }
    puts( "Guest x86: FEX's state at a gate, the CPU area for Box64 or a newer context, nothing in translated "
          "code or a state that does not hold; x64 under FEX: the instruction in a block, by lr, State outside; "
          "calls before return addresses; the stack scans; x86 under FEX: the instruction in a block, esp and ebp there, "
          "by lr, the block outside, FEX's own code, how each counts passed" );
    return 0;
}
