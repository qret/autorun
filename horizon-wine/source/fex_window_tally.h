/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later. */
/*
 * The old kernel's FPU windows by thread, said once every 10 s when there were
 * any (fex_exceptions.c). The lines of each window come only the first 8
 * times and then at powers of two, so in Queen's Domain's run that ended in
 * "Missing Dependency" hits 17 to 31 said nothing of the threads they spoiled
 * A is the fault's entry stopped before its
 * vector stores, counted for the thread at the fault. B is a resume that
 * loaded the vector registers again, counted by fex_context.S with no thread:
 * it goes to the thread that last passed the resume's check, which is the one
 * unless two threads resume within the same few microseconds.
 *
 * Only atomics, as faults come on every thread at once; a count that lands
 * while a summary empties the table may go to the next one. Pure logic, so
 * tests/fex_window_tally.c drives it on the host.
 */
#ifndef WINE_NX_FEX_WINDOW_TALLY_H
#define WINE_NX_FEX_WINDOW_TALLY_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define FEX_TALLY_THREADS 16
#define FEX_TALLY_TICKS   19200000ull              /* a second of the 19.2 MHz counter */
#define FEX_TALLY_PERIOD  (10 * FEX_TALLY_TICKS)

struct fex_window_tally
{
    unsigned int tid[FEX_TALLY_THREADS];  /* tid + 1, 0 for a free entry */
    unsigned int a[FEX_TALLY_THREADS], b[FEX_TALLY_THREADS];
    unsigned int other_a, other_b;        /* threads past the table */
    unsigned int a_total, b_total;
    unsigned int resumed;                 /* tid + 1 of the thread that resumed last */
    uint64_t reloads;                     /* the resumes' reloads tallied so far */
    uint64_t since;                       /* the counter at the last summary, 0 before the first look */
};

static inline unsigned int *fex_tally_count( struct fex_window_tally *t, unsigned int tid, int b )
{
    unsigned int i, want = tid + 1, seen;

    for (i = 0; i < FEX_TALLY_THREADS; i++)
    {
        seen = __atomic_load_n( &t->tid[i], __ATOMIC_RELAXED );
        if (!seen && __atomic_compare_exchange_n( &t->tid[i], &seen, want, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED ))
            seen = want;
        if (seen == want) return b ? &t->b[i] : &t->a[i];
    }
    return b ? &t->other_b : &t->other_a;
}

static inline void fex_tally_add( struct fex_window_tally *t, unsigned int tid, int b, unsigned int n )
{
    if (!n) return;
    __atomic_add_fetch( fex_tally_count( t, tid, b ), n, __ATOMIC_RELAXED );
    __atomic_add_fetch( b ? &t->b_total : &t->a_total, n, __ATOMIC_RELAXED );
}

/* The resumes' reloads since the last look, for the thread that resumed last. */
static inline void fex_tally_reloads( struct fex_window_tally *t, uint64_t reloads )
{
    uint64_t seen = __atomic_load_n( &t->reloads, __ATOMIC_RELAXED );
    unsigned int resumed;

    if (reloads <= seen ||
        !__atomic_compare_exchange_n( &t->reloads, &seen, reloads, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED ))
        return;
    resumed = __atomic_load_n( &t->resumed, __ATOMIC_RELAXED );
    if (resumed) fex_tally_add( t, resumed - 1, 1, (unsigned int)(reloads - seen) );
    else
    {
        __atomic_add_fetch( &t->other_b, (unsigned int)(reloads - seen), __ATOMIC_RELAXED );
        __atomic_add_fetch( &t->b_total, (unsigned int)(reloads - seen), __ATOMIC_RELAXED );
    }
}

/* A thread at the resume's check: what was reloaded before is the last one's. */
static inline void fex_tally_resume( struct fex_window_tally *t, unsigned int tid, uint64_t reloads )
{
    fex_tally_reloads( t, reloads );
    /* Written only when it changes: every resume of every thread comes here. */
    if (__atomic_load_n( &t->resumed, __ATOMIC_RELAXED ) != tid + 1)
        __atomic_store_n( &t->resumed, tid + 1, __ATOMIC_RELAXED );
}

static inline void fex_tally_append( char *line, size_t size, const char *fmt, ... ) __attribute__((format(printf,3,4)));

static inline void fex_tally_append( char *line, size_t size, const char *fmt, ... )
{
    size_t used = strlen( line );
    va_list args;

    if (used + 1 >= size) return;
    va_start( args, fmt );
    vsnprintf( line + used, size - used, fmt, args );
    va_end( args );
}

/* 1 with the line when FEX_TALLY_PERIOD has passed since the last summary and
 * there were windows, the table emptied for the next; one thread gets it. */
static inline int fex_tally_summary( struct fex_window_tally *t, uint64_t now, char *line, size_t size )
{
    uint64_t since = __atomic_load_n( &t->since, __ATOMIC_RELAXED );
    unsigned int a, b, i, tid, n, other;

    if (since && now - since < FEX_TALLY_PERIOD) return 0;
    if (!__atomic_compare_exchange_n( &t->since, &since, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED )) return 0;
    /* The first look starts the first period, with what was counted before. */
    if (!since) return 0;
    a = __atomic_exchange_n( &t->a_total, 0, __ATOMIC_RELAXED );
    b = __atomic_exchange_n( &t->b_total, 0, __ATOMIC_RELAXED );
    if (!a && !b) return 0;
    snprintf( line, size, "[EXC] FPU windows in the last %llu s: A (a fault's entry) n=%u by tid:",
              (unsigned long long)((now - since) / FEX_TALLY_TICKS), a );
    for (i = 0; i < FEX_TALLY_THREADS; i++)
    {
        if (!(tid = __atomic_load_n( &t->tid[i], __ATOMIC_RELAXED ))) continue;
        if ((n = __atomic_exchange_n( &t->a[i], 0, __ATOMIC_RELAXED ))) fex_tally_append( line, size, " %04x x%u", tid - 1, n );
    }
    if ((other = __atomic_exchange_n( &t->other_a, 0, __ATOMIC_RELAXED )))
        fex_tally_append( line, size, " others x%u", other );
    fex_tally_append( line, size, "; B (a resume's reload) n=%u by tid:", b );
    for (i = 0; i < FEX_TALLY_THREADS; i++)
    {
        if (!(tid = __atomic_load_n( &t->tid[i], __ATOMIC_RELAXED ))) continue;
        if ((n = __atomic_exchange_n( &t->b[i], 0, __ATOMIC_RELAXED ))) fex_tally_append( line, size, " %04x x%u", tid - 1, n );
    }
    if ((other = __atomic_exchange_n( &t->other_b, 0, __ATOMIC_RELAXED )))
        fex_tally_append( line, size, " others x%u", other );
    /* The table is for the threads of the next 10 s: one counted since the
     * counts were taken keeps its entry. */
    for (i = 0; i < FEX_TALLY_THREADS; i++)
    {
        tid = __atomic_load_n( &t->tid[i], __ATOMIC_RELAXED );
        if (tid && !__atomic_load_n( &t->a[i], __ATOMIC_RELAXED ) && !__atomic_load_n( &t->b[i], __ATOMIC_RELAXED ))
            __atomic_compare_exchange_n( &t->tid[i], &tid, 0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED );
    }
    return 1;
}

#endif
