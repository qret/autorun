#ifndef SD_CACHE_TEST_SWITCH_H
#define SD_CACHE_TEST_SWITCH_H

#include <stdint.h>

typedef uint64_t u64;
#ifdef SD_TEST_REAL_CLOCK
/* For the lock's hold times (check_sd_cache_lock.py): ticks of a nanosecond. */
#include <time.h>
static inline u64 armGetSystemTick(void)
{
    struct timespec ts;

    clock_gettime( CLOCK_MONOTONIC, &ts );
    return (u64)ts.tv_sec * 1000000000u + (u64)ts.tv_nsec;
}
#else
static inline u64 armGetSystemTick(void) { return 1; }
#endif
static inline u64 armTicksToNs( u64 ticks ) { return ticks; }
static inline void svcSleepThread( long long ns ) { (void)ns; }

/* libnx's file read at an offset; the test reads its card in memory. */
typedef uint32_t Result;
typedef int64_t s64;
typedef uint32_t u32;
#define R_SUCCEEDED(rc) ((rc) == 0)
#define FsReadOption_None 0
typedef struct { int unused; } FsFile;
Result fsFileRead( FsFile *f, s64 off, void *buf, u64 read_size, u32 option, u64 *bytes_read );

#endif
