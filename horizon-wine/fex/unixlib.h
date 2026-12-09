#ifndef WINE_NX_FEX_UNIXLIB_H
#define WINE_NX_FEX_UNIXLIB_H

#include <stdint.h>

#define WINE_NX_FEX_ABI_VERSION 3
/* Version 3 and WINE_NX_FEX_KEEP_MEMORY: the runtime takes both in the query,
 * so the DLL repository's FEX (version 3 alone) still starts, and a FEX that
 * asks for this one first calls the entry only when the runtime has it. */
#define WINE_NX_FEX_ABI_KEEP_MEMORY 4
/* Likewise version 5 and WINE_NX_FEX_STATS_ATTACH and _DETACH: FEX asks for it
 * only when FEX_PROFILESTATS is on, and counts nothing when it is refused. */
#define WINE_NX_FEX_ABI_STATS 5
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
#define WINE_NX_FEX_STATS_ATTACH 17
#define WINE_NX_FEX_STATS_DETACH 18

struct wine_nx_fex_query { uint32_t version, size; };
struct wine_nx_fex_memory { uint64_t size, rx, rw; };
struct wine_nx_fex_heap { uint64_t size, pointer, zero; };
struct wine_nx_fex_protection { uint64_t address, enable; };
struct wine_nx_fex_range { uint64_t address, size; };
struct wine_nx_fex_stats { uint64_t address; uint32_t size, tid; };

/* A thread's counters as FEX keeps them (FEXCore::SHMStats::ThreadStats,
 * FEXCore/include/FEXCore/Utils/SHMStats.h, STATS_VERSION 2; the same in
 * FEX-2609 and FEX-2611): times in counter ticks (CNTPCT_EL0 on Horizon,
 * 19.2 MHz), the rest counts. FEX checks each place it counts against this
 * (fex/thread-stats-to-the-runtime.patch). */
enum wine_nx_fex_stat
{
    WINE_NX_FEX_STAT_JIT_TIME,
    WINE_NX_FEX_STAT_SIGNAL_TIME,
    WINE_NX_FEX_STAT_SIGBUS,
    WINE_NX_FEX_STAT_SMC,
    WINE_NX_FEX_STAT_FLOAT_FALLBACK,
    WINE_NX_FEX_STAT_CACHE_MISS,
    WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME,
    WINE_NX_FEX_STAT_CACHE_WRITE_LOCK_TIME,
    WINE_NX_FEX_STAT_JIT_COUNT,
    WINE_NX_FEX_STAT_DISK_CACHE_HIT,
    WINE_NX_FEX_STAT_DISK_CACHE_MISS,
    WINE_NX_FEX_STAT_DISK_CACHE_LOOKUP_TIME,
    WINE_NX_FEX_STAT_PADDING,
    WINE_NX_FEX_STAT_COUNT
};
struct wine_nx_fex_thread_stats { uint32_t next, tid; uint64_t counters[WINE_NX_FEX_STAT_COUNT]; };
/* WINE_NX_FEX_STAT_CACHE_READ_LOCK_TIME is timed in one lookup of this many
 * (FEXCore::SHMStats::HorizonReadLockSample, which FEX checks against it);
 * the misses themselves are all counted. */
#define WINE_NX_FEX_STAT_READ_LOCK_SAMPLE 64

#endif
