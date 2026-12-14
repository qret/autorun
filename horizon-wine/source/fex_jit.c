#ifndef __SWITCH__
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __SWITCH__
#include <switch.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "fex_jit.h"

#define FEX_JIT_MAX_SIZE (64u * 1024 * 1024)
#define FEX_ARENA_FIRST_SIZE (16u * 1024 * 1024)
/* FEX asks for code chunks of 16, 32 and at most 64 MB (fex/code_storage.h,
 * MaxChunk): an arena larger than the largest chunk only holds an empty tail.
 * At 128 MB the early logs showed 240 MB of arenas for 112 MB of code (Styx,
 * DmC, Fears to Fathom) and 368 for 240 (CloverPit), memory those games ran
 * out of. */
#define FEX_ARENA_MAX_SIZE (64u * 1024 * 1024)
#define FEX_ARENA_LARGE_ALIGNMENT (2u * 1024 * 1024)

static struct fex_jit_arena
{
    struct fex_jit_arena *next;
    void *rx, *rw;
    size_t size;
    unsigned int users, ready;
#ifdef __SWITCH__
    void *backing;
    void *rw_reservation, *rx_reservation;
    size_t reservation_size;
    Handle handle;
    unsigned int owner_mapped, slave_mapped;
#endif
} *arenas;
static struct fex_jit_mapping
{
    struct fex_jit_mapping *next;
    struct fex_jit_arena *arena;
    void *rx, *rw;
    size_t size, offset;
} *mappings;
static pthread_mutex_t mapping_lock = PTHREAD_MUTEX_INITIALIZER;
static int close_arena( struct fex_jit_arena *arena );
/* For [MEMUSE] (runtime.c), which reads them without the lock: the code
 * memory the arenas hold -- on the Switch a block of the heap each -- how
 * many there are, and how much of it FEX has been handed. Changed under
 * mapping_lock. */
static size_t arena_bytes, mapped_bytes;
static unsigned int arena_count;
/* Code memory refused: no arena for a buffer FEX asked for. FEX halves a
 * buffer refused down to 16 MB and stops when that is refused, and nothing
 * of it reached the log: a Mewgenics run ended entering a level with only
 * the address of a brk. Counted for [MEMUSE] (fex_code_refusals=),
 * and each of the first 16, then every power of two, is a line. */
static unsigned int code_refusals;

unsigned int wine_nx_fex_code_refusals( void )
{
    return __atomic_load_n( &code_refusals, __ATOMIC_RELAXED );
}

/* What creating an arena came to, for the line written once mapping_lock is
 * let go: the line takes the heap's lock and the log's. */
struct arena_note
{
    size_t capacity;
    const char *stage;
    unsigned int result;
    int tried, reserve_given;
};

static void note_arena( size_t size, int added )
{
    if (added)
    {
        __atomic_add_fetch( &arena_bytes, size, __ATOMIC_RELAXED );
        __atomic_add_fetch( &arena_count, 1, __ATOMIC_RELAXED );
    }
    else
    {
        __atomic_sub_fetch( &arena_bytes, size, __ATOMIC_RELAXED );
        __atomic_sub_fetch( &arena_count, 1, __ATOMIC_RELAXED );
    }
}

size_t wine_nx_fex_code_bytes( size_t *mapped, unsigned int *arenas_held )
{
    if (mapped) *mapped = __atomic_load_n( &mapped_bytes, __ATOMIC_RELAXED );
    if (arenas_held) *arenas_held = __atomic_load_n( &arena_count, __ATOMIC_RELAXED );
    return __atomic_load_n( &arena_bytes, __ATOMIC_RELAXED );
}

#ifdef __SWITCH__
extern void *horizon_reserve_native_code( size_t size, void **token );
extern void horizon_release_native_code( void *token );
extern void horizon_get_address_space_limits( void **start, void **limit );
extern void wine_nx_native_ballast_keep( int keep ) __attribute__((weak));  /* native_heap.c */
extern int wine_nx_native_code_reserve_use( int use ) __attribute__((weak));

static Result create_code_arena( struct fex_jit_arena *arena, size_t size, size_t alignment, const char **stage,
                                 int *reserve_given )
{
    void *rw, *rx;
    Handle handle;
    Result rc = MAKERESULT( Module_Kernel, KernelError_OutOfMemory );
    int keep;

    *stage = "syscalls";
    if (!envIsSyscallHinted(0x4b) || !envIsSyscallHinted(0x4c))
        return MAKERESULT( Module_Libnx, LibnxError_JitUnavailable );
    arena->handle = INVALID_HANDLE;
    arena->size = size;
    if (size & (alignment - 1)) alignment = 4096;
    arena->reservation_size = (size + alignment + 4096 + 65535) & ~(size_t)65535;
    *stage = "reserve-rw";
    rw = horizon_reserve_native_code( arena->reservation_size, &arena->rw_reservation );
    if (!rw) goto failed;
    arena->rw = (void *)(((uintptr_t)rw + 4096 + alignment - 1) & ~(uintptr_t)(alignment - 1));
    *stage = "reserve-rx";
    rx = horizon_reserve_native_code( arena->reservation_size, &arena->rx_reservation );
    if (!rx) goto failed;
    arena->rx = (void *)(((uintptr_t)rx + 4096 + alignment - 1) & ~(uintptr_t)(alignment - 1));
    *stage = "backing";
    /* Not with the heap's reserve while it is larger than the least FEX
     * takes: an arena refused is asked for at half the size (create_arena),
     * and FEX, refused more code memory, clears its code cache and
     * translates again -- slower, where the reserve kept for the game's
     * memory and the GPU driver's may be what keeps the game running. At
     * 16 MB, FEX's first code buffer after such a clear, a refusal stops
     * FEX ("Couldn't allocate code buffer"), and the reserve goes: the arena
     * takes 16 MB of its 192, the rest is the heap's again.
     *
     * By then the game had often had the reserve (Mewgenics), so 16 MB
     * of it is FEX's code reserve, which only an arena's block takes
     * (native_heap.c, code_reserve): any block, asked for under use(1), as
     * the heap gives it only to a block it can hold, 16 MB and less, and
     * before the game's 176. */
    keep = size > FEX_ARENA_FIRST_SIZE && wine_nx_native_ballast_keep;
    if (keep) wine_nx_native_ballast_keep( 1 );
    if (wine_nx_native_code_reserve_use) wine_nx_native_code_reserve_use( 1 );
    arena->backing = aligned_alloc( alignment, size );
    if (wine_nx_native_code_reserve_use && wine_nx_native_code_reserve_use( 0 )) *reserve_given = 1;
    if (keep) wine_nx_native_ballast_keep( 0 );
    if (!arena->backing)
    {
        rc = MAKERESULT( Module_Libnx, LibnxError_OutOfMemory );
        goto failed;
    }
    note_arena( size, 1 );
    *stage = "create";
    rc = svcCreateCodeMemory( &handle, arena->backing, size );
    if (R_SUCCEEDED(rc))
    {
        arena->handle = handle;
        *stage = "map-rw";
        rc = svcControlCodeMemory( arena->handle, CodeMapOperation_MapOwner, arena->rw, size, Perm_Rw );
        if (R_SUCCEEDED(rc))
        {
            arena->owner_mapped = 1;
            *stage = "map-rx";
            rc = svcControlCodeMemory( arena->handle, CodeMapOperation_MapSlave, arena->rx, size, Perm_Rx );
            if (R_SUCCEEDED(rc)) arena->slave_mapped = 1;
        }
    }
failed:
    if (R_FAILED(rc)) close_arena( arena );
    return rc;
}

static int can_shrink_arena( Result result, const char *stage )
{
    if (result == MAKERESULT( Module_Kernel, KernelError_OutOfMemory ) ||
        result == MAKERESULT( Module_Libnx, LibnxError_OutOfMemory )) return 1;
    return result == MAKERESULT( Module_Kernel, KernelError_ResourceExhausted ) &&
           (!strcmp( stage, "map-rw" ) || !strcmp( stage, "map-rx" ));
}
#endif

/* Whether a buffer below FEX's least chunk is handed out: FEX's chunks are 16
 * MB or more (code_storage.h, MinChunk); the one smaller buffer is its
 * dispatcher's 16 KB (Dispatcher.cpp), made before any code. */
static int small_buffer_held(void)
{
    const struct fex_jit_mapping *mapping;

    for (mapping = mappings; mapping; mapping = mapping->next)
        if (mapping->size < FEX_ARENA_FIRST_SIZE) return 1;
    return 0;
}

/* An arena is the chunk asked for, to 2 MB, and no larger. They grew by
 * doubling, to 64 MB, but FEX's chunks double themselves (code_storage.h), and
 * a chunk asked for after a smaller one got an arena twice its size: earlier builds'
 * Mewgenics went from 48 to 112 MB of arenas on entering a level with 48 MB
 * handed out, one 64 MB block of the heap for a 32 MB chunk, as the heap's
 * largest free piece fell from 112 to 2 MB and no frame came for 10 s
 * A chunk that fits in an arena's free space still
 * goes there (wine_nx_fex_jit_create).
 *
 * The doubled arenas had room to spare that the dispatcher's 16 KB or FEX's
 * last chunk, the rest of its cache limit (16 MB of 256 or 512), went into,
 * and Horizon has ten code memory objects for the whole system
 * (box64_code_arena.h). Exact arenas took one more: 16 KB, then 16, 32, 64,
 * 64, 64 and 16 MB were 7 arenas of 272 MB, against 6 of 304 before (11 of 528
 * against 10 of 560 at 512 MB), and FEX, refused one, clears its code and
 * translates again. So a small buffer's arena keeps 16 MB beside it, the
 * least chunk, which FEX's first fills (6 arenas of 258 MB, 10 of 514); and
 * while no small buffer is held, an arena below the largest chunk keeps 2 MB
 * for one that comes later. */
static struct fex_jit_arena *create_arena( size_t size, struct arena_note *note )
{
    struct fex_jit_arena *arena = calloc( 1, sizeof(*arena) );
    size_t capacity = (size + FEX_ARENA_LARGE_ALIGNMENT - 1) & ~(size_t)(FEX_ARENA_LARGE_ALIGNMENT - 1);
#ifdef __SWITCH__
    const char *stage = "metadata";
    unsigned int result = 0;
#endif

    if (capacity < FEX_ARENA_FIRST_SIZE) capacity += FEX_ARENA_FIRST_SIZE;
    else if (capacity < FEX_ARENA_MAX_SIZE && !small_buffer_held()) capacity += FEX_ARENA_LARGE_ALIGNMENT;
    if (!arena) return NULL;
    note->tried = 1;
#ifdef __SWITCH__
    {
        void *start, *limit;
        size_t alignment = FEX_ARENA_LARGE_ALIGNMENT;

        horizon_get_address_space_limits( &start, &limit );
        if ((uintptr_t)limit <= 0x100000000ULL) alignment = 65536;
        /* Refused, an arena asks again for half, down to the buffer's own
         * size, the room beside it first; a chunk alone is refused as it is. */
        for (;;)
        {
            result = create_code_arena( arena, capacity, alignment, &stage, &note->reserve_given );
            if (R_SUCCEEDED(result) || arena->size || !can_shrink_arena( result, stage )) break;
            if (capacity == size) break;
            capacity = capacity / 2 < size ? size : capacity / 2;
            capacity = (capacity + 4095) & ~(size_t)4095;
        }
    }
    if (R_FAILED(result))
    {
        note->capacity = capacity;
        note->stage = stage;
        note->result = result;
        if (arena->size)
        {
            arena->next = arenas;
            arenas = arena;
        }
        else free( arena );
        return NULL;
    }
#else
    {
        int fd = memfd_create( "wine-nx-fex", 0 );
        void *write = MAP_FAILED, *exec = MAP_FAILED;

        if (fd >= 0)
        {
            if (!ftruncate( fd, capacity ))
            {
                write = mmap( NULL, capacity, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0 );
                exec = mmap( NULL, capacity, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0 );
            }
            close( fd );
        }
        if (write == MAP_FAILED || exec == MAP_FAILED)
        {
            if (write != MAP_FAILED) munmap( write, capacity );
            if (exec != MAP_FAILED) munmap( exec, capacity );
            note->capacity = capacity;
            note->stage = "memfd";
            free( arena );
            return NULL;
        }
        arena->rw = write;
        arena->rx = exec;
        arena->size = capacity;
        note_arena( capacity, 1 );
    }
#endif
    arena->ready = 1;
    arena->next = arenas;
    arenas = arena;
    return arena;
}

static int find_arena_space( struct fex_jit_arena *arena, size_t size, size_t *offset )
{
    const struct fex_jit_mapping *mapping;
    size_t at = 0;

    if (!arena->ready) return 0;
    while (at <= arena->size && size <= arena->size - at)
    {
        for (mapping = mappings; mapping; mapping = mapping->next)
            if (mapping->arena == arena && at < mapping->offset + mapping->size &&
                mapping->offset < at + size) break;
        if (!mapping) { *offset = at; return 1; }
        at = mapping->offset + mapping->size;
    }
    return 0;
}

static struct fex_jit_mapping *find_mapping( const void *address, size_t size )
{
    uintptr_t start = (uintptr_t)address;
    struct fex_jit_mapping *mapping;

    for (mapping = mappings; mapping; mapping = mapping->next)
    {
        uintptr_t base = (uintptr_t)mapping->rx;
        if (base && start >= base && start - base < mapping->size &&
            size <= mapping->size - (start - base)) return mapping;
    }
    return NULL;
}

extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
extern size_t wine_nx_native_heap_free_lower_bound( void ) __attribute__((weak));
extern size_t wine_nx_native_heap_largest( void ) __attribute__((weak));
extern int wine_nx_native_code_reserve_state( size_t *held, unsigned int *given ) __attribute__((weak));

/* A buffer refused, or given FEX's code reserve: said with what the heap has
 * now. The least buffer's refusal counts as one for the memory lines
 * (runtime.c, runtime_line_is_refusal). Not under mapping_lock. */
static void report_arena( size_t size, const struct arena_note *note, int refused )
{
    unsigned int n = 0, given = 0;
    size_t free_bytes, largest;
    int state;
    char line[400];

    if (refused) n = __atomic_add_fetch( &code_refusals, 1, __ATOMIC_RELAXED );
    if (!wine_nx_runtime_trace || (refused && n > 16 && (n & (n - 1)))) return;
    free_bytes = wine_nx_native_heap_free_lower_bound ? wine_nx_native_heap_free_lower_bound() : 0;
    largest = wine_nx_native_heap_largest ? wine_nx_native_heap_largest() : 0;
    state = wine_nx_native_code_reserve_state ? wine_nx_native_code_reserve_state( NULL, &given ) : 0;
    if (!refused)
        snprintf( line, sizeof(line), "[FEXCODE] code reserve given: FEX's %zu KB code buffer had no room elsewhere "
                  "in the heap (now %zu MB free, %zu MB the largest piece); given %u time(s), taken again when the "
                  "heap has room", size >> 10, free_bytes >> 20, largest >> 20, given );
    else
        /* Only the least buffer refused is a shortage: a larger one FEX asks
         * for again at half, down to 16 MB (SharedCodeBufferManager.cpp,
         * CodeBuffer), and goes on; 16 MB or the dispatcher's 16 KB refused
         * stops it. The memory lines count "[FEXCODE] refused" only
         * (runtime.c, runtime_line_is_refusal): a 32 MB buffer refused was
         * a [MEMSHORT] and, with Vulkan large, a low-memory mark, for a run
         * that lived on. */
        snprintf( line, sizeof(line), "[FEXCODE] %s FEX %zu KB of code memory (arena of %zu KB, at %s, "
                  "result 0x%x)%s; code reserve %s; heap %zu MB free, %zu MB the largest piece; refusal %u",
                  size > FEX_ARENA_FIRST_SIZE ? "declined" : "refused",
                  size >> 10, note->capacity >> 10, note->stage ? note->stage : "?", note->result,
                  size > FEX_ARENA_FIRST_SIZE ? ", FEX asks for half: no shortage yet" : "",
                  note->reserve_given ? "given to it, and still refused" :
                  state == 1 ? "held, for buffers up to 16 MB" :
                  state == 2 ? "given already, not taken again yet" : "off", free_bytes >> 20, largest >> 20, n );
    wine_nx_runtime_trace( line );
}

int wine_nx_fex_jit_create( size_t size, void **rx, void **rw )
{
    struct fex_jit_mapping *mapping;
    struct fex_jit_arena *arena, *candidate;
    struct arena_note note = { 0 };
    size_t offset = 0;
    int error = ENOMEM;

    if (!rx || !rw) return EINVAL;
    *rx = *rw = NULL;
    if (!size || size > FEX_JIT_MAX_SIZE) return EINVAL;
    size = (size + 4095) & ~(size_t)4095;
    pthread_mutex_lock( &mapping_lock );
    mapping = calloc( 1, sizeof(*mapping) );
    if (!mapping) goto done;
    arena = NULL;
    for (candidate = arenas; candidate; candidate = candidate->next)
    {
        size_t candidate_offset;
        if (find_arena_space( candidate, size, &candidate_offset ) &&
            (!arena || candidate->size < arena->size))
        {
            arena = candidate;
            offset = candidate_offset;
        }
    }
    if (!arena && !(arena = create_arena( size, &note ))) goto done;
    arena->users++;
    mapping->arena = arena;
    mapping->offset = offset;
    mapping->rx = (char *)arena->rx + offset;
    mapping->rw = (char *)arena->rw + offset;
    mapping->size = size;
    *rx = mapping->rx;
    *rw = mapping->rw;
    error = 0;
done:
    if (mapping)
    {
        if (mapping->size)
        {
            mapping->next = mappings;
            mappings = mapping;
            __atomic_add_fetch( &mapped_bytes, mapping->size, __ATOMIC_RELAXED );
        }
        else free( mapping );
    }
    pthread_mutex_unlock( &mapping_lock );
    if (note.tried && (error || note.reserve_given)) report_arena( size, &note, error != 0 );
    return error;
}

static int close_arena( struct fex_jit_arena *arena )
{
    arena->ready = 0;
#ifdef __SWITCH__
    if (arena->slave_mapped)
    {
        if (R_FAILED(svcControlCodeMemory( arena->handle, CodeMapOperation_UnmapSlave,
                                         arena->rx, arena->size, 0 ))) return EIO;
        arena->slave_mapped = 0;
    }
    if (arena->owner_mapped)
    {
        if (R_FAILED(svcControlCodeMemory( arena->handle, CodeMapOperation_UnmapOwner,
                                         arena->rw, arena->size, 0 ))) return EIO;
        arena->owner_mapped = 0;
    }
    if (arena->handle != INVALID_HANDLE)
    {
        if (R_FAILED(svcCloseHandle( arena->handle ))) return EIO;
        arena->handle = INVALID_HANDLE;
    }
    if (arena->backing) note_arena( arena->size, 0 );
    free( arena->backing );
    if (arena->rx_reservation) horizon_release_native_code( arena->rx_reservation );
    if (arena->rw_reservation) horizon_release_native_code( arena->rw_reservation );
#else
    int write_error = munmap( arena->rw, arena->size );
    int exec_error = munmap( arena->rx, arena->size );
    if (write_error || exec_error) return EIO;
    note_arena( arena->size, 0 );
#endif
    memset( arena, 0, sizeof(*arena) );
    return 0;
}

static int close_mapping( struct fex_jit_mapping *mapping )
{
    struct fex_jit_arena *arena = mapping->arena, **entry, *next;

    if (arena->users > 1) { arena->users--; return 0; }
    for (entry = &arenas; *entry != arena; entry = &(*entry)->next) {}
    next = arena->next;
    if (close_arena( arena )) return EIO;
    *entry = next;
    free( arena );
    return 0;
}

int wine_nx_fex_jit_close( void *rx )
{
    struct fex_jit_mapping **entry, *mapping, *next;
    int error = EINVAL;
    pthread_mutex_lock( &mapping_lock );
    for (entry = &mappings; (mapping = *entry); entry = &mapping->next)
    {
        if (!rx || mapping->rx != rx) continue;
        next = mapping->next;
        if (!(error = close_mapping( mapping )))
        {
            *entry = next;
            __atomic_sub_fetch( &mapped_bytes, mapping->size, __ATOMIC_RELAXED );
            free( mapping );
        }
        break;
    }
    pthread_mutex_unlock( &mapping_lock );
    return error;
}

int wine_nx_fex_jit_flush( const void *rx, size_t size )
{
    struct fex_jit_mapping *mapping;
    int error = EINVAL;
    pthread_mutex_lock( &mapping_lock );
    if (size && (mapping = find_mapping( rx, size )) && mapping->arena->ready)
    {
        size_t offset = (uintptr_t)rx - (uintptr_t)mapping->rx;
        char *rw = (char *)mapping->rw + offset;
#ifdef __SWITCH__
        armDCacheFlush( rw, size );
        armICacheInvalidate( (void *)rx, size );
#else
        __builtin___clear_cache( rw, rw + size );
        __builtin___clear_cache( (char *)rx, (char *)rx + size );
#endif
        error = 0;
    }
    pthread_mutex_unlock( &mapping_lock );
    return error;
}

size_t wine_nx_fex_jit_size( const void *rx )
{
    struct fex_jit_mapping *mapping;
    size_t size = 0;
    pthread_mutex_lock( &mapping_lock );
    if ((mapping = find_mapping( rx, 1 )) && mapping->rx == rx) size = mapping->size;
    pthread_mutex_unlock( &mapping_lock );
    return size;
}

size_t wine_nx_fex_jit_release(void)
{
    size_t retained = 0;
    struct fex_jit_mapping **entry, *mapping, *next;
    struct fex_jit_arena **arena_entry, *arena, *arena_next;
    pthread_mutex_lock( &mapping_lock );
    for (entry = &mappings; (mapping = *entry);)
    {
        next = mapping->next;
        if (close_mapping( mapping ))
        {
            entry = &mapping->next;
        }
        else
        {
            *entry = next;
            __atomic_sub_fetch( &mapped_bytes, mapping->size, __ATOMIC_RELAXED );
            free( mapping );
        }
    }
    for (arena_entry = &arenas; (arena = *arena_entry);)
    {
        arena_next = arena->next;
        if (arena->users || close_arena( arena ))
        {
            retained += arena->size;
            arena_entry = &arena->next;
        }
        else
        {
            *arena_entry = arena_next;
            free( arena );
        }
    }
    pthread_mutex_unlock( &mapping_lock );
    return retained;
}
