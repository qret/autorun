#ifndef WINE_NX_FEX_JIT_H
#define WINE_NX_FEX_JIT_H

#include <stddef.h>

int wine_nx_fex_jit_create( size_t size, void **rx, void **rw );
int wine_nx_fex_jit_close( void *rx );
int wine_nx_fex_jit_flush( const void *rx, size_t size );
size_t wine_nx_fex_jit_size( const void *rx );
size_t wine_nx_fex_jit_release(void);
/* The code memory its arenas hold; what FEX was handed of it, and how many. */
size_t wine_nx_fex_code_bytes( size_t *mapped, unsigned int *arenas_held );
/* Buffers FEX asked for and got no code memory for ([FEXCODE] refused). */
unsigned int wine_nx_fex_code_refusals( void );

#endif
