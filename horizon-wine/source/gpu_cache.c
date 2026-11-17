/*
 * Data cache maintenance for memory the GPU wrote.
 *
 * NVK invalidates the CPU's data cache over a buffer before it reads what the
 * GPU wrote there (nouveau_horizon_memory_sync_from_gpu), through
 * svcInvalidateProcessDataCache when the loader lists that call and through
 * armDCacheFlush otherwise. For the calling process Mesosphere's
 * KPageTableBase::InvalidateCurrentProcessDataCache takes the page table's
 * general lock, the one every mapping and permission call takes as well (FEX's
 * code, Wine's memory), checks the memory state and then walks the lines with
 * dc ivac. The lines are the same from EL0 with dc civac, which also keeps a
 * dirty line instead of dropping it; Vulkan forbids the CPU to write between a
 * GPU write and its invalidation, so the result is the same. What goes is the
 * kernel entry and the wait for that lock: 3-9 % of DmC's rendering thread
 * went to the call.
 *
 * NX_GPU_CACHE_SVC=1 in the environment goes back to the kernel call.
 */

#include <stdint.h>
#include <stdlib.h>
#include <switch.h>

extern Result __real_svcInvalidateProcessDataCache( Handle process, uintptr_t address, size_t size );

static int gpu_cache_through_kernel = -1;

Result __wrap_svcInvalidateProcessDataCache( Handle process, uintptr_t address, size_t size )
{
    if (gpu_cache_through_kernel < 0)
    {
        const char *value = getenv( "NX_GPU_CACHE_SVC" );
        gpu_cache_through_kernel = value && value[0] == '1';
    }
    /* NVK passes envGetOwnProcessHandle(), a real handle, not the pseudo one. */
    if ((process != CUR_PROCESS_HANDLE && process != envGetOwnProcessHandle()) || gpu_cache_through_kernel)
        return __real_svcInvalidateProcessDataCache( process, address, size );
    if (size) armDCacheFlush( (void *)address, size );
    return 0;
}
