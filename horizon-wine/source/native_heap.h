#ifndef WINE_NX_NATIVE_HEAP_H
#define WINE_NX_NATIVE_HEAP_H

#include <stddef.h>

struct _reent;
struct wine_nx_native_heap_stats
{
    size_t reserved, used, free, largest, gap, holes;
    size_t small_free, small_largest, small_holes;
    int complete;
};

void *wine_nx_native_malloc( struct _reent *, size_t size );
void *wine_nx_native_calloc( struct _reent *, size_t count, size_t size );
void *wine_nx_native_memalign( struct _reent *, size_t alignment, size_t size );
void *wine_nx_native_realloc( struct _reent *, void *pointer, size_t size );
void wine_nx_native_free_cached( void *const *pointers, unsigned int count, size_t bytes );
size_t wine_nx_native_heap_free_lower_bound(void);
size_t wine_nx_native_heap_free_estimate( size_t *lower_bound );
size_t wine_nx_native_heap_free_exact(void);
void wine_nx_native_heap_note_small_allocation( size_t size );
void wine_nx_native_heap_stats( struct wine_nx_native_heap_stats *stats );
size_t wine_nx_native_ballast_tick( unsigned int *given, unsigned int *taken, size_t *largest );
/* Allocations refused for good (NULL to the caller, reserve and all), and the
 * size of the last; no lock, so a crash report can ask. */
unsigned int wine_nx_native_heap_refusals( size_t *last );
/* Whether the last of them was refused by the aligned storage (a block of
 * 64 KB and up) rather than by newlib's small heap and the slabs after it. */
int wine_nx_native_heap_refused_aligned( void );
/* The largest piece the aligned storage could give now (or the gap below it). */
size_t wine_nx_native_heap_largest( void );
/* newlib's free space, and how far sbrk may still grow it. */
void wine_nx_native_small_room( size_t *small_free, size_t *gap );
/* How often the reserve was given back, as it is now; no lock either. */
unsigned int wine_nx_native_ballast_given( void );
void wine_nx_native_ballast_keep( int keep );
void wine_nx_native_ballast_info( size_t *last_request, unsigned int *kept );
/* FEX's code reserve, 16 MB of the 192 (native_heap.c): on for a game FEX runs. */
extern int wine_nx_native_code_reserve;
int wine_nx_native_code_reserve_use( int use );
int wine_nx_native_code_reserve_state( size_t *held, unsigned int *given );
/* Requests newlib refused, served from slabs of the aligned storage instead:
 * the slabs taken, and how many requests in all. */
void wine_nx_native_spill_stats( unsigned int *slabs, unsigned long long *allocations );
/* Aligned blocks the aligned storage had no room for, tried in newlib's free
 * room before the reserve goes: on unless 0; how often tried and taken. */
extern int wine_nx_native_aligned_small;
void wine_nx_native_aligned_small_stats( unsigned int *tried, unsigned int *taken );

#endif
