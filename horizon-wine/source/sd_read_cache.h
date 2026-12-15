/*
 * A read cache for files on the SD card, in front of libnx's sdmc device.
 *
 * libnx turns each read() into an fsFileRead request to the FS service. Horizon
 * has no page cache or file mapping, and libnx has no file data cache (Nintendo's
 * SDK keeps one in its fs client library). OpenTTD reads its graphics with a
 * seek and a small read per sprite, so most requests fetch data that a nearby
 * read already had. As Dolphin's SectorReader does for disc images, each file
 * keeps a few chunks: a read inside one is a copy, a miss reads a chunk in one
 * request, and the least recently used chunk is replaced.
 *
 * How much a miss reads follows the file, as an operating system's readahead
 * does: fill_min at first, twice the last fill while the file is read in
 * order, back to fill_min when a read lands elsewhere. Reading 128 KB on
 * every miss cost The Sims 2 eight bytes from the card for every byte it
 * asked for, since it reads scattered records out of large packages, and at
 * the card's 37 MB/s the transfer, not the request, was most of each miss.
 * On the hardware it did not pay: 16 KB fills halved the bytes but nearly
 * tripled the requests, at 0.83 ms each, and the game rereads nearby data more
 * than the replay in tests/sd_read_cache.c does, so the runtime keeps whole
 * chunks (fill_min 0) and this stays for a pool that wants it.
 *
 * Past a chunk the same doubling goes on, up to run, for a file read in order:
 * a miss where the last fill or the last read ended. Every log with the card
 * busy for long says the size of a request sets the
 * speed: 26 MB a busy second at 64 KB a request, 37 at 128 KB, 60 to 65 from
 * 256 KB. Mewgenics reads a 5 GB archive 64 KB at a time and kept the card busy
 * 201 s of 265 at 2.4 ms a request. A fill of a run is one buffer, a line of
 * its own, and counts as the chunks it is made of, so the pool's limit holds.
 *
 * A file is cached whatever it was opened for, and a write to a path throws
 * away what every open file with that path holds (sd_cache_written), so the
 * next read of it goes to the card. Refusing to cache anything opened for
 * writing instead left The Sims 2 reading almost all of its packages from the
 * card one kilobyte at a time: it opens them for writing and then only reads.
 * A writer that cannot be recorded, whose writes would go unnoticed, still
 * stops the cache for good. The caller locks around these functions.
 *
 * The request itself may be made with the lock released (sd_cache_read_locked
 * with a struct sd_cache_lock): the cache's one lock used to queue the card
 * reads of every thread behind one another, while libnx keeps three sessions
 * to the FS service for requests to go out together. The buffer being filled
 * belongs to no line and no file meanwhile, only to the pool's count (flying);
 * it becomes a line when it comes back, unless the file was written, dropped
 * or closed while it was out (generation), when it is thrown away.
 *
 * Reading ahead in the background (sd_cache_ahead_plan, sd_cache.c): Mewgenics
 * reads its archive 0.6 MB at a time and works on each piece before it asks for
 * the next, so a fill made by the reader left the card idle while the game
 * worked -- 39 MB/s where the card gives 61 to 67.
 * A file read in order at full runs has up to depth runs past where its last
 * read ended fetched by a thread of the runtime's own, one request at a time,
 * through the same pool and the same settle as any fill. A reader that comes
 * to bytes still out with that request waits for it instead of asking the
 * card again (lock->wait), and a request made by a reader is not asked again
 * by the thread (fill_at, fill_to).
 */
#ifndef WINE_NX_SD_READ_CACHE_H
#define WINE_NX_SD_READ_CACHE_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define SD_CACHE_CHUNK  (128 * 1024)  /* a miss reads this much, and the pool counts in it */
#define SD_CACHE_FILL_MIN (16 * 1024) /* what a miss reads until a file is read in order */
#define SD_CACHE_RUN    (512 * 1024)  /* the most a fill reads, for a file read in order */
#define SD_CACHE_LINES  8             /* chunks kept per file */
#define SD_CACHE_DIRECT (64 * 1024)   /* reads this large go straight to the file */
#define SD_CACHE_BYPASS (-2)          /* sd_cache_read found no memory: read directly */
#define SD_CACHE_POOL_MIN 256         /* 32 MB, the chunks every game gets */
#define SD_CACHE_POOL_MAX 1536        /* 192 MB, when a game leaves that much heap free */
#define SD_CACHE_AHEAD_MOST (4 * 1024 * 1024)  /* the most read ahead of one file, and the largest
                                                  read in order that goes through the cache for it */

struct sd_cache_line
{
    char *data;
    size_t size;       /* bytes data has room for: a chunk, or a run of them */
    long long start;   /* file offset of data[0], or -1 while it holds nothing */
    size_t len;        /* bytes held; less than size only at the end of the file */
    unsigned int lru;  /* high bit set on use, shifted down on every miss */
    unsigned long long used_at;  /* the pool's clock when last read */
    int ahead;         /* filled by the background thread and not read since */
};

/* When every chunk is in use, a file takes the one read longest ago by any
 * file. Letting a full pool refuse new files instead left everything the
 * first few files had taken with them for as long as they were open: The
 * Sims 2 keeps hundreds of packages open, filled the pool in its first
 * seconds, and read every other package from the card for the rest of the
 * run -- about eight reads a chunk while there was room, then 149,000 card
 * reads in five minutes. held lists the lines holding a buffer.
 *
 * max is how many chunks the pool may hold, and the runtime moves it with the
 * heap the game leaves free (sd_cache.c): 32 MB is little next to a collection
 * whose packages are read all run long, and The Sims 2 plays with about a
 * gigabyte of the heap untouched. cap is what held can list, so max can grow
 * without the list moving. */
struct sd_cache_pool
{
    unsigned int used, max;        /* chunks allocated for all files, and the limit */
    unsigned int cap;              /* how many held can list; max never passes it */
    unsigned int fill_min;         /* the smallest fill, or 0 for whole chunks */
    unsigned int run;              /* the largest fill, in bytes; 0 for a chunk */
    unsigned int lines;            /* lines holding a buffer, listed in held */
    unsigned int held_size;        /* how many held has room for */
    unsigned int flying;           /* chunks out with a request, in no line yet */
    unsigned long long clock;      /* counts every chunk read, across files */
    unsigned int ahead_fills;      /* fills of more than a chunk */
    unsigned long long ahead_bytes;  /* what they brought */
    unsigned int ahead_hits;       /* reads they served past their first chunk, with no request */
    unsigned long long bg_used_bytes;  /* bytes of background fills that a read then used */
    struct sd_cache_line **held;   /* the lines holding a buffer, lines of them */
};

static inline unsigned int sd_cache_chunks( size_t bytes )
{
    return (unsigned int)((bytes + SD_CACHE_CHUNK - 1) / SD_CACHE_CHUNK);
}

/* Room in held for one more line, the oldest line going if there is none. */
static inline struct sd_cache_line *sd_cache_oldest( struct sd_cache_pool *pool );
static inline void sd_cache_release( struct sd_cache_pool *pool, struct sd_cache_line *line );

static inline int sd_cache_held_room( struct sd_cache_pool *pool )
{
    if (!pool->held)
    {
        unsigned int size = pool->cap > pool->max ? pool->cap : pool->max;

        if (!size || !(pool->held = calloc( size, sizeof(*pool->held) ))) return 0;
        pool->held_size = size;
    }
    while (pool->lines >= pool->held_size)
    {
        struct sd_cache_line *old = sd_cache_oldest( pool );

        if (!old) return 0;
        sd_cache_release( pool, old );
        if (!pool->held) return sd_cache_held_room( pool );
    }
    return 1;
}

static inline void sd_cache_held_add( struct sd_cache_pool *pool, struct sd_cache_line *line )
{
    pool->held[pool->lines++] = line;
    pool->used += sd_cache_chunks( line->size );
}

static inline void sd_cache_held_remove( struct sd_cache_pool *pool, struct sd_cache_line *line )
{
    unsigned int i;

    for (i = 0; i < pool->lines; i++)
    {
        if (pool->held[i] != line) continue;
        pool->held[i] = pool->held[--pool->lines];
        pool->used -= sd_cache_chunks( line->size );
        break;
    }
    if (!pool->lines)
    {
        free( pool->held );
        pool->held = NULL;
        pool->held_size = 0;
    }
}

/* The line read longest ago, by any file. */
static inline struct sd_cache_line *sd_cache_oldest( struct sd_cache_pool *pool )
{
    struct sd_cache_line *oldest = NULL;
    unsigned int i;

    for (i = 0; i < pool->lines; i++)
        if (!oldest || pool->held[i]->used_at < oldest->used_at) oldest = pool->held[i];
    return oldest;
}

/* Take a line's buffer out of the pool's list, the line left holding nothing. */
static inline char *sd_cache_detach( struct sd_cache_pool *pool, struct sd_cache_line *line )
{
    char *data = line->data;

    sd_cache_held_remove( pool, line );
    line->data = NULL;
    line->size = 0;
    line->start = -1;
    line->len = 0;
    line->lru = 0;
    line->ahead = 0;
    return data;
}

static inline void sd_cache_release( struct sd_cache_pool *pool, struct sd_cache_line *line )
{
    free( sd_cache_detach( pool, line ) );
}

/* Give chunks back, the one read longest ago first, until the pool holds no
 * more than max. The runtime lowers max as the game's own allocations take
 * the heap: a cache that kept its chunks would be taking memory from the
 * program it is there to speed up. Chunks out with a request count, and go
 * when they come back. */
static inline void sd_cache_trim( struct sd_cache_pool *pool )
{
    while (pool->used + pool->flying > pool->max)
    {
        struct sd_cache_line *old = sd_cache_oldest( pool );

        if (!old) break;
        sd_cache_release( pool, old );
    }
}

static inline size_t sd_cache_reclaim( struct sd_cache_pool *pool, size_t bytes )
{
    size_t count = bytes / SD_CACHE_CHUNK + !!(bytes % SD_CACHE_CHUNK);
    unsigned int before = pool->used;

    if (count > before) count = before;
    pool->max = before - (unsigned int)count + pool->flying;
    sd_cache_trim( pool );
    return (size_t)(before - pool->used) * SD_CACHE_CHUNK;
}

struct sd_cache_file
{
    void *key;         /* libnx's per-open file data */
    char *path;
    int writable;
    int write_only;    /* opened O_WRONLY: a read is the card's to refuse */
    int append;        /* opened with O_APPEND: every write lands at the end */
    int shared;        /* the path was open more than once at some point */
    int shader_cache;  /* in the shader cache's folder (sd_cache_path_under): held to the end */
    int shader_index;  /* and an index of the others (*_idx.foz): on the card after them */
    unsigned int direct_writes;  /* writes that went straight to the card */
    int cacheable;
    unsigned int window;     /* the size of the last fill, 0 before the first */
    long long fill_end;      /* where the last fill ended: a miss there reads on in order */
    long long read_end;      /* where the last read ended, cached or not */
    size_t read_len;         /* how much the last read through the cache returned */
    int size_known;          /* a fill came back short: the file ends at size */
    long long size;
    unsigned int generation; /* moves whenever what the file holds is thrown away */
    unsigned int busy;       /* reads with the lock let go: the record outlives a close */
    int gone;                /* closed while busy; the last reader frees it */
    long long fill_at, fill_to;    /* a reader's fill out with the lock let go, or 0, 0 */
    long long ahead_at, ahead_to;  /* the background request out, or 0, 0 */
    int ahead_queued;        /* waiting for the background thread */
    struct sd_cache_line lines[SD_CACHE_LINES];
    struct sd_cache_file *next;
};

/* Reads size bytes at offset into buf. Returns the bytes read or -1. */
typedef long long (*sd_cache_fill_fn)( void *ctx, long long offset, char *buf, size_t size );

/* How sd_cache_read_locked lets go of the caller's lock around a request and
 * takes it again, and waits, the lock let go meanwhile, for a background
 * request to come back (NULL: it reads the bytes itself). */
struct sd_cache_lock
{
    void (*unlock)( void *ctx );
    void (*lock)( void *ctx );
    void *ctx;
    void (*wait)( void *ctx );
};

/* A reader done with a file; the last one frees a file closed meanwhile.
 * Returns 1 when it did. */
static inline int sd_cache_unbusy( struct sd_cache_file *file )
{
    if (--file->busy || !file->gone) return 0;
    free( file->path );
    free( file );
    return 1;
}

static inline void sd_cache_drop( struct sd_cache_file *file, struct sd_cache_pool *pool )
{
    unsigned int i;

    for (i = 0; i < SD_CACHE_LINES; i++)
    {
        if (!file->lines[i].data) continue;
        sd_cache_release( pool, &file->lines[i] );
        memset( &file->lines[i], 0, sizeof(file->lines[i]) );
    }
    /* A write may have moved the end, and the order reads come in. A fill
     * still out was started before this and is not kept. */
    file->window = 0;
    file->fill_end = 0;
    file->size_known = 0;
    file->generation++;
}

static inline struct sd_cache_line *sd_cache_line_for( struct sd_cache_file *file, long long offset )
{
    unsigned int i;

    for (i = 0; i < SD_CACHE_LINES; i++)
    {
        struct sd_cache_line *line = &file->lines[i];

        if (line->data && line->start >= 0 && offset >= line->start &&
            offset < line->start + (long long)line->len)
        {
            line->lru |= 0x80000000u;
            return line;
        }
    }
    return NULL;
}

/* Whether a line holds the byte at offset, without counting it as a use. */
static inline int sd_cache_holds( const struct sd_cache_file *file, long long offset )
{
    unsigned int i;

    for (i = 0; i < SD_CACHE_LINES; i++)
    {
        const struct sd_cache_line *line = &file->lines[i];

        if (line->data && line->start >= 0 && offset >= line->start &&
            offset < line->start + (long long)line->len) return 1;
    }
    return 0;
}

/* The largest fill: run, when the pool is large enough that one file reading
 * ahead does not crowd out the others' chunks. */
static inline unsigned int sd_cache_most( const struct sd_cache_pool *pool )
{
    if (pool->run <= SD_CACHE_CHUNK || pool->max < 8 * sd_cache_chunks( pool->run )) return SD_CACHE_CHUNK;
    return pool->run;
}

/* Where the next fill starts and how much it reads, for a miss at offset. It
 * starts at a fill_min boundary, so small reads next to one another share it,
 * and stops short of a line that already holds what follows. Returns 0 at or
 * past a known end of the file. */
static inline int sd_cache_plan( const struct sd_cache_file *file, const struct sd_cache_pool *pool,
                                 long long offset, long long *start, size_t *size, unsigned int *window )
{
    unsigned int step = pool->fill_min ? pool->fill_min : SD_CACHE_CHUNK, most = sd_cache_most( pool ), i;
    long long end;

    if (file->size_known && offset >= file->size) return 0;
    if ((file->window && offset == file->fill_end) || (offset && offset == file->read_end))  /* in order */
    {
        unsigned int last = file->window > step ? file->window : step;

        *window = last * 2 > most ? most : last * 2;
    }
    else *window = step;
    *start = offset - offset % step;
    end = *start + *window;
    if (end - offset < 1) end = offset + 1;
    for (i = 0; i < SD_CACHE_LINES; i++)
    {
        const struct sd_cache_line *line = &file->lines[i];

        if (line->data && line->start > offset && line->start < end) end = line->start;
    }
    if (file->ahead_to && file->ahead_at > offset && file->ahead_at < end) end = file->ahead_at;
    if (file->size_known && end > file->size) end = file->size;
    *size = (size_t)(end - *start);
    return 1;
}

/* What the background thread reads next for a file read in order: from the
 * first byte past its last read that no line holds and no request has out, a
 * run at most, while that is less than depth runs past the read. Returns 0
 * for a file not read in order at full runs (a fill since a drop, a seek
 * elsewhere, a pool too small for runs), at the end, or when far enough. */
static inline int sd_cache_ahead_plan( const struct sd_cache_file *file, const struct sd_cache_pool *pool,
                                       unsigned int depth, long long *start, size_t *size )
{
    unsigned int most = sd_cache_most( pool ), i;
    long long at = file->read_end, end, limit, ahead;
    int moved;

    if (!depth || most <= SD_CACHE_CHUNK || file->window < most || file->gone || !file->cacheable ||
        file->ahead_to || at <= 0)
        return 0;
    /* depth runs, or depth reads when the program reads more than a run at once */
    ahead = (long long)depth * (file->read_len > most ? (long long)file->read_len : (long long)most);
    if (ahead > SD_CACHE_AHEAD_MOST) ahead = SD_CACHE_AHEAD_MOST;
    /* Lines enough for what is ahead, the line being read and one more: past
     * them sd_cache_take would evict a run read ahead and not yet used, and
     * the plan would find the hole and read it again. */
    if (ahead > (long long)(SD_CACHE_LINES - 2) * most) ahead = (long long)(SD_CACHE_LINES - 2) * most;
    limit = at + ahead;
    do
    {
        moved = 0;
        for (i = 0; i < SD_CACHE_LINES; i++)
        {
            const struct sd_cache_line *line = &file->lines[i];

            if (line->data && line->start >= 0 && at >= line->start && at < line->start + (long long)line->len)
            {
                at = line->start + (long long)line->len;
                moved = 1;
            }
        }
        if (file->fill_to && at >= file->fill_at && at < file->fill_to)
        {
            at = file->fill_to;
            moved = 1;
        }
    } while (moved);
    if (at >= limit || (file->size_known && at >= file->size)) return 0;
    end = at + most;
    for (i = 0; i < SD_CACHE_LINES; i++)
    {
        const struct sd_cache_line *line = &file->lines[i];

        if (line->data && line->start > at && line->start < end) end = line->start;
    }
    if (file->fill_to && file->fill_at > at && file->fill_at < end) end = file->fill_at;
    if (file->size_known && end > file->size) end = file->size;
    *start = at;
    *size = (size_t)(end - at);
    return 1;
}

/* The line to fill: a buffer holding nothing, then a free slot, then the
 * least recently used chunk. */
static inline struct sd_cache_line *sd_cache_victim( struct sd_cache_file *file )
{
    struct sd_cache_line *victim = &file->lines[0];
    unsigned int i, rank, best = 3;

    for (i = 0; i < SD_CACHE_LINES; i++)
    {
        struct sd_cache_line *line = &file->lines[i];

        line->lru >>= 1;
        rank = !line->data ? 1 : line->start < 0 ? 0 : 2;
        if (rank < best || (rank == 2 && best == 2 && line->lru < victim->lru))
        {
            victim = line;
            best = rank;
        }
    }
    victim->lru = 0x80000000u;
    return victim;
}

/* A buffer of bytes for a fill, out of the pool: the victim's own when it is
 * that size, then new memory while the pool has room, then the buffer of the
 * line read longest ago by any file. A run that finds no room is cut to a
 * chunk. Returns NULL without memory; *slot is the victim's index, where the
 * fill goes when it comes back. */
static inline char *sd_cache_take( struct sd_cache_file *file, struct sd_cache_pool *pool,
                                   size_t *want, unsigned int *window, size_t *bytes, unsigned int *slot )
{
    struct sd_cache_line *line = sd_cache_victim( file ), *old;
    char *data;

    *slot = (unsigned int)(line - file->lines);
    for (;;)
    {
        unsigned int need = sd_cache_chunks( *want );

        if (!need) need = 1;
        *bytes = (size_t)need * SD_CACHE_CHUNK;
        if (line->data && line->size == *bytes)
        {
            data = sd_cache_detach( pool, line );
            pool->flying += need;
            return data;
        }
        if (line->data) sd_cache_release( pool, line );
        /* Full: take what was read longest ago, whoever read it. */
        while (pool->used + pool->flying + need > pool->max && (old = sd_cache_oldest( pool )))
        {
            if (old->size == *bytes)
            {
                data = sd_cache_detach( pool, old );
                pool->flying += need;
                return data;
            }
            sd_cache_release( pool, old );
        }
        if (pool->used + pool->flying + need <= pool->max && (data = malloc( *bytes )))
        {
            pool->flying += need;
            return data;
        }
        if (need == 1) return NULL;
        /* No room for a run: a chunk, as a miss anywhere else reads. */
        *want = SD_CACHE_CHUNK;
        *window = SD_CACHE_CHUNK;
    }
}

/* A fill came back: its buffer becomes a line of the file, holding got bytes
 * from start, or nothing when the request failed -- the next fill reuses it.
 * Thrown away when the file was dropped, closed or no longer cached while the
 * request was out, or when another thread's fill got there first. */
static inline struct sd_cache_line *sd_cache_settle( struct sd_cache_file *file, struct sd_cache_pool *pool,
                                                     char *data, size_t bytes, unsigned int slot,
                                                     unsigned int generation, long long start, long long got )
{
    struct sd_cache_line *line;

    pool->flying -= sd_cache_chunks( bytes );
    if (file->gone || !file->cacheable || generation != file->generation ||
        (got > 0 && sd_cache_holds( file, start )))
    {
        free( data );
        return NULL;
    }
    line = &file->lines[slot];
    if (line->data) line = sd_cache_victim( file );  /* another fill took the slot meanwhile */
    if (line->data) sd_cache_release( pool, line );
    if (!sd_cache_held_room( pool ))
    {
        free( data );
        return NULL;
    }
    line->data = data;
    line->size = bytes;
    line->start = got > 0 ? start : -1;
    line->len = got > 0 ? (size_t)got : 0;
    line->lru = 0x80000000u;
    line->used_at = ++pool->clock;
    sd_cache_held_add( pool, line );
    /* max may have come down while the request was out. */
    sd_cache_trim( pool );
    return line->data == data ? line : NULL;
}

/* Copy size bytes at offset into buf, filling chunks through fill. Returns the
 * bytes copied (fewer only at the end of the file), -1 when a request fails
 * before anything was copied, or SD_CACHE_BYPASS when no chunk can be
 * allocated or the file was closed meanwhile. *fills counts the requests
 * made. With lock, the caller's lock is let go for each request. The caller
 * must not use file after this returns: a close meanwhile frees it here. */
static inline long long sd_cache_read_locked( struct sd_cache_file *file, struct sd_cache_pool *pool,
                                              long long offset, char *buf, size_t size, sd_cache_fill_fn fill,
                                              void *ctx, unsigned int *fills, const struct sd_cache_lock *lock )
{
    size_t done = 0;
    long long result;
    int ahead = 0;

    file->busy++;
    while (done < size)
    {
        long long at = offset + (long long)done;
        struct sd_cache_line *line = sd_cache_line_for( file, at );
        size_t skip, count;

        if (!line)
        {
            long long start, got;
            unsigned int window, slot, generation;
            size_t want, bytes;
            char *data;

            if (file->gone)
            {
                result = done ? (long long)done : SD_CACHE_BYPASS;
                goto out;
            }
            /* The background request is bringing these bytes: wait for it. */
            if (lock && lock->wait && file->ahead_to && at >= file->ahead_at && at < file->ahead_to)
            {
                lock->wait( lock->ctx );
                continue;
            }
            if (!sd_cache_plan( file, pool, at, &start, &want, &window )) break;
            if (!(data = sd_cache_take( file, pool, &want, &window, &bytes, &slot )))
            {
                result = done ? (long long)done : SD_CACHE_BYPASS;
                goto out;
            }
            generation = file->generation;
            (*fills)++;
            if (lock)
            {
                file->fill_at = start;
                file->fill_to = start + (long long)want;
                lock->unlock( lock->ctx );
            }
            got = fill( ctx, start, data, want );
            if (lock)
            {
                lock->lock( lock->ctx );
                if (file->fill_at == start) file->fill_at = file->fill_to = 0;
            }
            if (got < 0)
            {
                sd_cache_settle( file, pool, data, bytes, slot, generation, start, -1 );
                result = done ? (long long)done : -1;
                goto out;
            }
            /* What this read wanted, before the buffer can be thrown away. */
            if (at < start + got)
            {
                skip = (size_t)(at - start);
                count = (size_t)got - skip;
                if (count > size - done) count = size - done;
                memcpy( buf + done, data + skip, count );
                done += count;
            }
            if (generation == file->generation && !file->gone)
            {
                file->window = window;
                file->fill_end = start + got;
                if ((size_t)got < want)  /* the end of the file */
                {
                    file->size = start + got;
                    file->size_known = 1;
                }
            }
            if (bytes > SD_CACHE_CHUNK)
            {
                pool->ahead_fills++;
                pool->ahead_bytes += (unsigned long long)got;
            }
            sd_cache_settle( file, pool, data, bytes, slot, generation, start, got );
            if (at >= start + got) break;
            continue;
        }
        line->used_at = ++pool->clock;
        if (line->ahead)
        {
            pool->bg_used_bytes += line->len;
            line->ahead = 0;
        }
        skip = (size_t)(at - line->start);
        if (skip >= SD_CACHE_CHUNK) ahead = 1;
        count = line->len - skip;
        if (count > size - done) count = size - done;
        memcpy( buf + done, line->data + skip, count );
        done += count;
    }
    result = (long long)done;
    if (ahead && !*fills) pool->ahead_hits++;
out:
    if (result > 0)
    {
        file->read_end = offset + result;
        file->read_len = (size_t)result;
    }
    sd_cache_unbusy( file );
    return result;
}

static inline long long sd_cache_read( struct sd_cache_file *file, struct sd_cache_pool *pool, long long offset,
                                       char *buf, size_t size, sd_cache_fill_fn fill, void *ctx,
                                       unsigned int *fills )
{
    return sd_cache_read_locked( file, pool, offset, buf, size, fill, ctx, fills, NULL );
}

/* FAT ignores ASCII case, repeated and trailing slashes name the same file,
 * and a path without a device is on sdmc, the default device. */
static inline int sd_cache_same_path( const char *a, const char *b )
{
    if (!strncmp( a, "sdmc:", 5 )) a += 5;
    if (!strncmp( b, "sdmc:", 5 )) b += 5;
    for (;;)
    {
        char ca, cb;

        while (a[0] == '/' && (a[1] == '/' || !a[1])) a++;
        while (b[0] == '/' && (b[1] == '/' || !b[1])) b++;
        ca = *a;
        cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return 0;
        if (!ca) return 1;
        a++;
        b++;
    }
}

/* Whether path is folder or inside it, compared as sd_cache_same_path does. */
static inline int sd_cache_path_under( const char *path, const char *folder )
{
    if (!folder || !folder[0]) return 0;
    if (!strncmp( path, "sdmc:", 5 )) path += 5;
    if (!strncmp( folder, "sdmc:", 5 )) folder += 5;
    for (;;)
    {
        char cp, cf;

        while (path[0] == '/' && (path[1] == '/' || !path[1])) path++;
        while (folder[0] == '/' && (folder[1] == '/' || !folder[1])) folder++;
        if (!*folder) return !*path || *path == '/';
        cp = *path;
        cf = *folder;
        if (cp >= 'A' && cp <= 'Z') cp += 'a' - 'A';
        if (cf >= 'A' && cf <= 'Z') cf += 'a' - 'A';
        if (cp != cf) return 0;
        path++;
        folder++;
    }
}

/* Whether path names a Fossilize index, which Mesa's cache keeps beside each
 * file of shaders (foz_cache_idx.foz beside foz_cache.foz). */
static inline int sd_cache_foz_index( const char *path )
{
    static const char suffix[] = "_idx.foz";
    size_t length = strlen( path ), n = sizeof(suffix) - 1, i;

    if (length < n) return 0;
    for (i = 0; i < n; i++)
    {
        char c = path[length - n + i];

        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != suffix[i]) return 0;
    }
    return 1;
}

static inline struct sd_cache_file *sd_cache_find( struct sd_cache_file *list, void *key )
{
    for (; list; list = list->next) if (list->key == key) return list;
    return NULL;
}

/* Stop caching every open file with this path. */
static inline void sd_cache_forget_path( struct sd_cache_file *list, struct sd_cache_pool *pool, const char *path )
{
    for (; list; list = list->next)
    {
        if (!sd_cache_same_path( list->path, path )) continue;
        list->cacheable = 0;
        sd_cache_drop( list, pool );
    }
}

/* Bytes went to this path: what every open file with it holds may be out of
 * date, and is dropped. They stay cached, and read the card again. */
static inline void sd_cache_written( struct sd_cache_file *list, struct sd_cache_pool *pool, const char *path )
{
    for (; list; list = list->next)
        if (sd_cache_same_path( list->path, path )) sd_cache_drop( list, pool );
}

/* Record an open file. Returns NULL without memory. */
static inline struct sd_cache_file *sd_cache_opened( struct sd_cache_file **list, struct sd_cache_pool *pool,
                                                     void *key, const char *path, int writable )
{
    struct sd_cache_file *file, *other;

    if (!(file = calloc( 1, sizeof(*file) ))) return NULL;
    if (!(file->path = strdup( path )))
    {
        free( file );
        return NULL;
    }
    file->key = key;
    file->writable = writable;
    file->cacheable = 1;
    /* What a writer of this path left behind is not what this open will read. */
    for (other = *list; other; other = other->next)
        if (other->writable && sd_cache_same_path( other->path, path )) sd_cache_drop( other, pool );
    file->next = *list;
    *list = file;
    return file;
}

/* A file closed while a read of it has the lock let go stays in memory, out
 * of the list, until that read comes back to it: libnx may hand the same key
 * to the next open. */
static inline void sd_cache_closed( struct sd_cache_file **list, struct sd_cache_pool *pool, void *key )
{
    struct sd_cache_file **prev, *file;

    for (prev = list; (file = *prev); prev = &file->next)
    {
        if (file->key != key) continue;
        *prev = file->next;
        sd_cache_drop( file, pool );
        if (file->busy)
        {
            file->gone = 1;
            file->next = NULL;
            return;
        }
        free( file->path );
        free( file );
        return;
    }
}

#endif
