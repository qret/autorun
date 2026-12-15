/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Closing from the HOME menu writes out what is held first (home_flush.c). */
#ifndef WINE_NX_HOME_FLUSH_H
#define WINE_NX_HOME_FLUSH_H

/* The whole write-out after the HOME menu asks the program to close; the
 * system waits 15 s for it before it ends the process itself (libnx
 * appletLockExit, switchbrew ISelfController LockExit). */
#define HOME_FLUSH_BUDGET_MS 3000

struct home_flush_hooks
{
    /* One line to the runtime's log, never waiting for good (log_line). */
    void (*log)( const char *line );
    /* The runtime's and the game's log files to the card's buffers. */
    void (*log_flush)( void );
};

/* While a program runs: closing it from the HOME menu is held until what is
 * held for the card is written out. Returns 1 when the exit is held and its
 * thread watches for the request, 0 when the exit is left as it was. */
int wine_nx_home_flush_start( const struct home_flush_hooks *hooks, unsigned int budget_ms );
/* The runtime's own way out has begun: its exit writes Mesa's queue itself
 * and ends Mesa's workers, so a request from HOME does not wait for them. */
void wine_nx_home_flush_quitting( void );
/* Ends the watch, joins its threads and lets the exit go; before the loader
 * takes the process back. A close from HOME already under way is waited for. */
void wine_nx_home_flush_stop( const char *why );

#endif
