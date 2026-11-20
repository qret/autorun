/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The system calls that use the program's memory without faulting on it,
 * wrapped for file pages (dlls/ntdll/unix/horizon.c, horizon_file_pages.h):
 * the kernel, the IPC buffers it hands a service, the GPU and the devices
 * read and write pages without the processor touching them, so a page given
 * up there fails the call instead of coming back. Taken from the SD swap's
 * wrappers (swap_native.c, swap_ipc.h, the authors' WINE_NX_SWAP_POC) and
 * built only without it: the two would wrap the same symbols.
 *
 *  - IPC and the address words of the kernel's waits and locks: what was
 *    given up there comes back first (horizon_file_pages_resident). A page
 *    read back is not given up again for FP_MIN_AGE_NS, longer than such a
 *    call takes; the kernel will not unmap a page locked by an IPC or lent
 *    to a device in any case (UnmapCodeMemory wants no attribute on it).
 *  - Transfer memory, nvmap, device mappings, memory attributes, svcMapMemory:
 *    brought back and never recorded again (horizon_file_pages_exclude).
 *
 * Until a game starts with file pages on (horizon_file_pages_armed, set by
 * horizon_file_pages_configure) a wrapper tests that one word and calls the
 * system: no stack frame, no TLS, nothing else of file pages -- the launcher
 * and a game with them off run as if they were not built in. Armed, a
 * wrapper costs one more atomic load while nothing is given up, and leaves
 * the calls file pages make themselves (file_pages_io.c) alone. TLS, where a
 * request may be half built, is put back as it was found.
 */
#include <switch.h>
#include <string.h>
#include "swap_ipc.h"

extern unsigned long long horizon_file_pages_freed_bytes;
extern unsigned long long horizon_lazy_anon_live;
extern int horizon_file_pages_enabled(void);
extern int horizon_file_pages_resident( const void *addr, size_t size );
extern int horizon_file_pages_exclude( const void *addr, size_t size );
extern __thread unsigned int wine_nx_file_pages_io;
extern int horizon_file_pages_armed;

#define ARMED() __builtin_expect( __atomic_load_n( &horizon_file_pages_armed, __ATOMIC_RELAXED ), 0 )
#define SLOW __attribute__((noinline, cold))

/* Pages given up, or memory committed on first touch and maybe not touched
 * yet (horizon.c, lazy_commit_wanted): either fails a call that is handed it. */
static int any_given_up(void)
{
    return (__atomic_load_n( &horizon_file_pages_freed_bytes, __ATOMIC_ACQUIRE ) ||
            __atomic_load_n( &horizon_lazy_anon_live, __ATOMIC_ACQUIRE )) && !wine_nx_file_pages_io;
}

static int resident_buffer( void *context, const void *addr, size_t size )
{
    (void)context;
    if (size) horizon_file_pages_resident( addr, size );
    return 0;
}

/* The message itself and every buffer its descriptors name. */
static SLOW void resident_ipc( void *message, size_t size )
{
    unsigned char saved[0x100];

    if (!any_given_up()) return;
    memcpy( saved, armGetTls(), sizeof(saved) );
    resident_buffer( NULL, message, size );
    swap_ipc_visit( message, size, resident_buffer, NULL );
    memcpy( armGetTls(), saved, sizeof(saved) );
}

static SLOW void resident_word( const void *addr, size_t size )
{
    if (any_given_up()) horizon_file_pages_resident( addr, size );
}

static int exclude_buffer( void *context, const void *addr, size_t size )
{
    (void)context;
    if (size && horizon_file_pages_enabled() && !wine_nx_file_pages_io) horizon_file_pages_exclude( addr, size );
    return 0;
}

static SLOW void exclude_ipc( void *buffer, size_t size )
{
    resident_ipc( buffer, size );
    exclude_buffer( NULL, buffer, size );
    swap_ipc_visit( buffer, size, exclude_buffer, NULL );
}

static SLOW void exclude_nvmap( u32 fd, u32 handle, void *addr )
{
    u32 size;

    if (horizon_file_pages_enabled() && R_SUCCEEDED( nvioctlNvmap_Param( fd, handle, NvMapParam_Size, &size ) ))
        exclude_buffer( NULL, addr, size );
}

static SLOW void exclude_slow( const void *addr, size_t size )
{
    exclude_buffer( NULL, addr, size );
}

extern Result __real_svcSendSyncRequest( Handle );
Result __wrap_svcSendSyncRequest( Handle session )
{
    if (ARMED()) resident_ipc( armGetTls(), 0x100 );
    return __real_svcSendSyncRequest( session );
}

extern Result __real_svcSendSyncRequestWithUserBuffer( void *, u64, Handle );
Result __wrap_svcSendSyncRequestWithUserBuffer( void *buffer, u64 size, Handle session )
{
    if (ARMED()) resident_ipc( buffer, size );
    return __real_svcSendSyncRequestWithUserBuffer( buffer, size, session );
}

extern Result __real_svcReplyAndReceive( s32 *, const Handle *, s32, Handle, u64 );
Result __wrap_svcReplyAndReceive( s32 *index, const Handle *handles, s32 count, Handle reply, u64 timeout )
{
    if (ARMED()) resident_ipc( armGetTls(), 0x100 );
    return __real_svcReplyAndReceive( index, handles, count, reply, timeout );
}

extern Result __real_svcReplyAndReceiveWithUserBuffer( s32 *, void *, u64, const Handle *, s32, Handle, u64 );
Result __wrap_svcReplyAndReceiveWithUserBuffer( s32 *index, void *buffer, u64 size, const Handle *handles,
                                              s32 count, Handle reply, u64 timeout )
{
    if (ARMED()) resident_ipc( buffer, size );
    return __real_svcReplyAndReceiveWithUserBuffer( index, buffer, size, handles, count, reply, timeout );
}

/* An asynchronous request keeps its buffers after the call returns. */
extern Result __real_svcSendAsyncRequestWithUserBuffer( Handle *, void *, u64, Handle );
Result __wrap_svcSendAsyncRequestWithUserBuffer( Handle *out, void *buffer, u64 size, Handle session )
{
    if (ARMED()) exclude_ipc( buffer, size );
    return __real_svcSendAsyncRequestWithUserBuffer( out, buffer, size, session );
}

extern Result __real_svcCreateTransferMemory( Handle *, void *, size_t, u32 );
Result __wrap_svcCreateTransferMemory( Handle *out, void *addr, size_t size, u32 permission )
{
    if (ARMED()) exclude_slow( addr, size );
    return __real_svcCreateTransferMemory( out, addr, size, permission );
}

extern Result __real_nvioctlNvmap_Alloc( u32, u32, u32, u32, u32, u8, void * );
Result __wrap_nvioctlNvmap_Alloc( u32 fd, u32 handle, u32 heapmask, u32 flags, u32 align, u8 kind, void *addr )
{
    if (ARMED() && addr) exclude_nvmap( fd, handle, addr );
    return __real_nvioctlNvmap_Alloc( fd, handle, heapmask, flags, align, kind, addr );
}

extern Result __real_nvMapCreate( NvMap *, void *, u32, u32, NvKind, bool );
Result __wrap_nvMapCreate( NvMap *map, void *addr, u32 size, u32 align, NvKind kind, bool cacheable )
{
    if (ARMED() && addr) exclude_slow( addr, size );
    return __real_nvMapCreate( map, addr, size, align, kind, cacheable );
}

extern Result __real_svcSetMemoryAttribute( void *, u64, u32, u32 );
Result __wrap_svcSetMemoryAttribute( void *addr, u64 size, u32 mask, u32 value )
{
    if (ARMED() && (mask & value)) exclude_slow( addr, size );
    return __real_svcSetMemoryAttribute( addr, size, mask, value );
}

extern Result __real_svcMapMemory( void *, void *, u64 );
Result __wrap_svcMapMemory( void *dst, void *src, u64 size )
{
    if (ARMED()) exclude_slow( src, size );
    return __real_svcMapMemory( dst, src, size );
}

static SLOW void exclude_process_buffer( Handle process, u64 addr, u64 size )
{
    if (process == CUR_PROCESS_HANDLE || process == envGetOwnProcessHandle())
        exclude_buffer( NULL, (void *)(uintptr_t)addr, size );
}

extern Result __real_svcMapDeviceAddressSpaceByForce( Handle, Handle, u64, u64, u64, u32 );
Result __wrap_svcMapDeviceAddressSpaceByForce( Handle handle, Handle process, u64 addr, u64 size, u64 dst, u32 option )
{
    if (ARMED()) exclude_process_buffer( process, addr, size );
    return __real_svcMapDeviceAddressSpaceByForce( handle, process, addr, size, dst, option );
}

extern Result __real_svcMapDeviceAddressSpaceAligned( Handle, Handle, u64, u64, u64, u32 );
Result __wrap_svcMapDeviceAddressSpaceAligned( Handle handle, Handle process, u64 addr, u64 size, u64 dst, u32 option )
{
    if (ARMED()) exclude_process_buffer( process, addr, size );
    return __real_svcMapDeviceAddressSpaceAligned( handle, process, addr, size, dst, option );
}

extern Result __real_svcMapDeviceAddressSpace( u64 *, Handle, Handle, u64, u64, u64, u32 );
Result __wrap_svcMapDeviceAddressSpace( u64 *mapped, Handle handle, Handle process, u64 addr, u64 size, u64 dst, u32 perm )
{
    if (ARMED()) exclude_process_buffer( process, addr, size );
    return __real_svcMapDeviceAddressSpace( mapped, handle, process, addr, size, dst, perm );
}

/* libnx's virtmemLock, counted once armed: a thread that holds it never waits
 * for mapping_mutex (horizon.c, mapping_lock_from_wrapper). threadCreate maps
 * every new stack through __wrap_svcMapMemory with it held. Counted after it
 * is taken and before it is let go. */
extern void __real_virtmemLock( void );
extern void __real_virtmemUnlock( void );
extern void wine_nx_virtmem_held( int held );
void __wrap_virtmemLock( void )
{
    __real_virtmemLock();
    if (ARMED()) wine_nx_virtmem_held( 1 );
}

void __wrap_virtmemUnlock( void )
{
    if (ARMED()) wine_nx_virtmem_held( 0 );
    __real_virtmemUnlock();
}

extern Result __real_svcWaitForAddress( void *, u32, s64, s64 );
Result __wrap_svcWaitForAddress( void *addr, u32 type, s64 value, s64 timeout )
{
    if (ARMED()) resident_word( addr, type == ArbitrationType_WaitIfEqual64 ? sizeof(u64) : sizeof(u32) );
    return __real_svcWaitForAddress( addr, type, value, timeout );
}

extern Result __real_svcSignalToAddress( void *, u32, s32, s32 );
Result __wrap_svcSignalToAddress( void *addr, u32 type, s32 value, s32 count )
{
    if (ARMED()) resident_word( addr, sizeof(u32) );
    return __real_svcSignalToAddress( addr, type, value, count );
}

/* The lock boost (thread_profile.c) wraps the waits too; it is called here. */
extern Result wine_nx_lock_boost_arbitrate_lock( u32, u32 *, u32 );
Result __wrap_svcArbitrateLock( u32 owner, u32 *addr, u32 self )
{
    if (ARMED()) resident_word( addr, sizeof(*addr) );
    return wine_nx_lock_boost_arbitrate_lock( owner, addr, self );
}

extern Result __real_svcArbitrateUnlock( u32 * );
Result __wrap_svcArbitrateUnlock( u32 *addr )
{
    if (ARMED()) resident_word( addr, sizeof(*addr) );
    return __real_svcArbitrateUnlock( addr );
}

extern Result wine_nx_lock_boost_wait_key( u32 *, u32 *, u32, u64 );
Result __wrap_svcWaitProcessWideKeyAtomic( u32 *key, u32 *tag, u32 self, u64 timeout )
{
    if (ARMED())
    {
        resident_word( key, sizeof(*key) );
        resident_word( tag, sizeof(*tag) );
    }
    return wine_nx_lock_boost_wait_key( key, tag, self, timeout );
}

extern void __real_svcSignalProcessWideKey( u32 *, s32 );
void __wrap_svcSignalProcessWideKey( u32 *key, s32 count )
{
    if (ARMED()) resident_word( key, sizeof(*key) );
    __real_svcSignalProcessWideKey( key, count );
}
