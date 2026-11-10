#include <stdbool.h>
#include <stdint.h>
#include "shader_alloc_cache.h"

struct nir_shader;
struct nak_compiler;
struct nak_fs_key;
struct nak_shader_bin;

/* For the runtime's [PROGRESS]: shaders NVK's compiler (NAK) turned into GPU
 * code and the time it took, in ns. */
unsigned int wine_nx_nak_shaders;
unsigned long long wine_nx_nak_shader_ns;
extern unsigned long long horizon_interrupt_time(void);  /* 100 ns */

struct nak_shader_bin *__real_nak_compile_shader(struct nir_shader *, bool, const struct nak_compiler *,
                                               uint32_t, const struct nak_fs_key *, bool);
struct nak_shader_bin *__wrap_nak_compile_shader(struct nir_shader *nir, bool dump,
        const struct nak_compiler *nak, uint32_t robust, const struct nak_fs_key *fs, bool task)
{
    unsigned long long start = horizon_interrupt_time();
    wine_nx_shader_alloc_begin();
    struct nak_shader_bin *result = __real_nak_compile_shader(nir, dump, nak, robust, fs, task);
    wine_nx_shader_alloc_end();
    __atomic_add_fetch(&wine_nx_nak_shader_ns, (horizon_interrupt_time() - start) * 100, __ATOMIC_RELAXED);
    __atomic_add_fetch(&wine_nx_nak_shaders, 1, __ATOMIC_RELAXED);
    return result;
}
