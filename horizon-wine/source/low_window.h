#ifndef WINE_NX_LOW_WINDOW_H
#define WINE_NX_LOW_WINDOW_H

#include <stdint.h>

#define WINE_NX_GUEST_BASE UINT64_C(0x200000)
#define WINE_NX_NATIVE_BASE UINT64_C(0x100000000)
#define WINE_NX_HOST_LIMIT UINT64_C(0x8000000000)

static inline int wine_nx_is_low_window( uint64_t base, uint64_t size )
{
    return base == WINE_NX_GUEST_BASE && size == WINE_NX_HOST_LIMIT - base;
}

/* Without the low window a fixed-low guest address g can still live at base + g
 * in a 39-bit process, where the translator adds the base: the alias window. It
 * covers what Horizon keeps below its 128 MiB map start, and further for an
 * image that reaches past that (Cryostasis, 0x400000-0x887d000), up to 1 GiB.
 * Its size is a power of two, so the translator still tells a window address by
 * one shift. What a larger window covers above 128 MiB is the guest's only
 * there: the same addresses outside it are kept free, so that native code
 * handed such a pointer faults into the window as it does below 128 MiB, and
 * the guest's other memory starts above it. A non-large-address-aware game
 * has 2 GB, so at most 1 GiB goes to the window. */
#define WINE_NX_ALIAS_WINDOW_SIZE UINT64_C(0x8000000)
#define WINE_NX_ALIAS_WINDOW_MAX UINT64_C(0x40000000)

/* The window an image linked to end at image_end needs: the smallest power of
 * two from 128 MiB that holds it, which leaves the rest of that power as room
 * behind it (a fixed DLL linked there goes in the window too); 0 when not even
 * the largest does. */
static inline uint64_t wine_nx_alias_window_size_for( uint64_t image_end )
{
    uint64_t size = WINE_NX_ALIAS_WINDOW_SIZE;

    while (size < image_end && size < WINE_NX_ALIAS_WINDOW_MAX) size <<= 1;
    return image_end <= size ? size : 0;
}

/* Called with the libnx virtual-memory lock held. */
int wine_nx_low_window_reserve(void);
int wine_nx_low_window_probe( void (*report)( const char * ) );
int wine_nx_alias_window_probe( void (*report)( const char * ) );
/* Keep the alias window's addresses for the rest of the process, size bytes of
 * them (a power of two from WINE_NX_ALIAS_WINDOW_SIZE to _MAX), and above
 * 128 MiB the same addresses outside it; its base, or 0. */
uintptr_t wine_nx_alias_window_reserve( uint64_t size );

#endif
