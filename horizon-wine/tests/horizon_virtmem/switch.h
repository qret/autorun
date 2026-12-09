#ifndef HORIZON_VIRTMEM_TEST_SWITCH_H
#define HORIZON_VIRTMEM_TEST_SWITCH_H
#include <stddef.h>
#include <stdint.h>
typedef uint32_t u32, Result, Handle;
typedef uint64_t u64;
typedef struct VirtmemReservation VirtmemReservation;
typedef struct { uint64_t addr, size; u32 type; } MemoryInfo;
typedef enum
{
    InfoType_AliasRegionAddress = 2, InfoType_AliasRegionSize = 3,
    InfoType_HeapRegionAddress = 4, InfoType_HeapRegionSize = 5,
    InfoType_AslrRegionAddress = 12, InfoType_AslrRegionSize = 13,
    InfoType_StackRegionAddress = 14, InfoType_StackRegionSize = 15,
} InfoType;
#define CUR_PROCESS_HANDLE 0xFFFF8001
#define MemType_Unmapped 0
#define R_FAILED(rc) ((rc) != 0)
#define R_SUCCEEDED(rc) ((rc) == 0)
Result svcQueryMemory(MemoryInfo *info, u32 *page_info, uint64_t address);
Result svcGetInfo(u64 *out, u32 id0, Handle handle, u64 id1);
void *virtmemFindCodeMemory(size_t size, size_t guard);
void virtmemLock(void);
void virtmemUnlock(void);
/* The counter in nanoseconds: a tick is a nanosecond here. */
#include <time.h>
static inline u64 armGetSystemTick(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (u64)now.tv_sec * 1000000000u + (u64)now.tv_nsec;
}
static inline u64 armTicksToNs(u64 ticks) { return ticks; }
#endif
