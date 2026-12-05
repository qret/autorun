/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * What the runtime logs before a program's own log opens (runtime.c,
 * log_line and open_game_log).
 *
 * The program's log is to stand on its own: the launcher's next run opens
 * autorun_runtime.log afresh. It used to begin with a copy of that file read
 * back from the card, but no program's log ever held one -- the card does not
 * open a file again while it is open for writing (FS result 0xe02) -- so the
 * lines said before, [BUILD] with what the runtime is built from, [NVK],
 * [NXINPUT] screen-fit, were only in the file the next run wrote over
 * They are kept here as they are written instead, and the
 * newest win: a full buffer gives up its oldest whole lines, counted. Used
 * under the log's lock. */
#ifndef WINE_NX_EARLY_LOG_H
#define WINE_NX_EARLY_LOG_H

#include <stdio.h>
#include <string.h>

#define EARLY_LOG_SIZE (48 * 1024)

struct early_log
{
    char text[EARLY_LOG_SIZE];
    size_t used;
    unsigned int lost;  /* oldest lines given up for newer ones */
    int written;        /* the program's log has them; keep nothing more */
};

static inline void early_log_keep( struct early_log *log, const char *line, size_t length )
{
    if (log->written) return;
    if (length > sizeof(log->text))
    {
        log->lost++;
        return;
    }
    /* A quarter at least, to the end of a line, so a full buffer is not moved
     * for every line that comes after. */
    if (log->used + length > sizeof(log->text))
    {
        size_t want = log->used + length - sizeof(log->text), drop, i;
        const char *end;

        if (want < sizeof(log->text) / 4) want = sizeof(log->text) / 4;
        if (want > log->used) want = log->used;
        end = memchr( log->text + want - 1, '\n', log->used - want + 1 );
        drop = end ? (size_t)(end - log->text) + 1 : log->used;
        for (i = 0; i < drop; i++) if (log->text[i] == '\n') log->lost++;
        memmove( log->text, log->text + drop, log->used - drop );
        log->used -= drop;
    }
    memcpy( log->text + log->used, line, length );
    log->used += length;
}

/* Into the program's log as it opens, file NULL if it could not. Either way
 * nothing more is kept. */
static inline void early_log_write( struct early_log *log, FILE *file )
{
    if (file && log->lost)
        fprintf( file, "[LOG] %u lines before these are only in autorun_runtime.log\n", log->lost );
    if (file) fwrite( log->text, 1, log->used, file );
    log->used = 0;
    log->written = 1;
}

#endif
