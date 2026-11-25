#ifndef WINE_NX_FEX_UNIXLIB_H
#define WINE_NX_FEX_UNIXLIB_H

#include <stdint.h>

#define WINE_NX_FEX_ABI_VERSION 3
/* Version 3 and WINE_NX_FEX_KEEP_MEMORY: the runtime takes both in the query,
 * so the DLL repository's FEX (version 3 alone) still starts, and a FEX that
 * asks for this one first calls the entry only when the runtime has it. */
#define WINE_NX_FEX_ABI_KEEP_MEMORY 4
#define WINE_NX_FEX_QUERY 7
#define WINE_NX_FEX_ALLOC 8
#define WINE_NX_FEX_FREE 9
#define WINE_NX_FEX_FLUSH 10
#define WINE_NX_FEX_ATTACH_THREAD 11
#define WINE_NX_FEX_HEAP_ALLOC 12
#define WINE_NX_FEX_HEAP_REALLOC 13
#define WINE_NX_FEX_HEAP_FREE 14
#define WINE_NX_FEX_PROTECT_CODE 15
#define WINE_NX_FEX_KEEP_MEMORY 16

struct wine_nx_fex_query { uint32_t version, size; };
struct wine_nx_fex_memory { uint64_t size, rx, rw; };
struct wine_nx_fex_heap { uint64_t size, pointer, zero; };
struct wine_nx_fex_protection { uint64_t address, enable; };
struct wine_nx_fex_range { uint64_t address, size; };

#endif
