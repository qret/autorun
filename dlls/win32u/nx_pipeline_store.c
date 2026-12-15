/*
 * The .nxpipe file of recorded pipelines
 *
 * Copyright 2026 Wine-NX contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * One file per game and graphics release, only ever appended to. All its I/O
 * is in the store's own thread, so a game never waits for the card: the file
 * is read there after nxp_store_open returns (a few MB take a few hundred ms
 * on the card), and the queue is written there in batches, every second or
 * every 64 KB, as Mesa's disk$ workers and Dolphin's writer do.
 *
 * Reading takes records in order while each is whole, has its crc32c and the
 * next sequence number (Dolphin's LinearDiskCache); the first that does not
 * ends the file's sound part, and the rest is cut before the first append.
 * A tear -- the card pulled, a crash mid-write -- costs the records after it
 * and nothing before. A read error is not a tear: nothing is cut or written
 * then, as the next run may read it whole.
 *
 * The keys of the file's records and the queue's are in one set, so a record
 * is queued once and written once. Until the file is read, the set has only
 * the queue's, and queued records the file turns out to have are dropped
 * before the append.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nx_pipeline_store.h"

/* A key is in the queue (STATE_QUEUED) or in the file (STATE_FILE). */
enum { STATE_QUEUED = 1, STATE_FILE = 2 };

struct store_entry
{
    uint64_t key;          /* 0 = empty slot */
    uint64_t value;        /* IDMAP read from the file: the module's key */
    uint32_t type;
    uint32_t state;
};

struct store_item
{
    struct store_item *next;
    nxp_store_encode_fn encode;   /* NULL: data is the payload */
    uint64_t key;
    uint32_t type;
    size_t size;
    unsigned char data[];
};

struct nxp_store
{
    pthread_mutex_t lock;
    pthread_cond_t wake;           /* to the store's thread */
    pthread_cond_t done;           /* from it: read, flushed */
    pthread_t thread;
    struct nxp_store_options options;
    char prefix[160];
    int fd;
    uint64_t tag_hash;

    /* the set of keys */
    struct store_entry *entries;
    size_t capacity, count;

    /* the queue */
    struct store_item *head, **tail;
    uint64_t queued_bytes;         /* queued and being written, with headers */
    uint64_t first_queued_ms;      /* when the queue last stopped being empty */
    unsigned int flush_wanted, flush_done;
    int closing;

    /* the file, the store's thread's */
    int ready;                     /* read */
    int fresh;                     /* to be started anew: no header, or another version or tag */
    int cut_pending;               /* a broken tail to cut before the first append */
    int stopped;                   /* nothing more queued this run (under the lock) */
    int broken;                    /* nothing more written: a read or write failed */
    int said_full;
    uint64_t end;                  /* where the next record goes */
    uint32_t seq;                  /* its number */
    unsigned char *batch;
    size_t batch_size, batch_capacity;

    struct nxp_store_stats stats;
};

static void store_log( struct nxp_store *store, const char *format, ... ) __attribute__((format(printf, 2, 3)));
static void store_log( struct nxp_store *store, const char *format, ... )
{
    char line[512];
    va_list args;
    int len;

    if (!store->options.log) return;
    len = snprintf( line, sizeof(line), "%s", store->prefix );
    if (len < 0 || (size_t)len >= sizeof(line)) len = 0;
    va_start( args, format );
    vsnprintf( line + len, sizeof(line) - len, format, args );
    va_end( args );
    store->options.log( line );
}

static uint64_t store_now_ms( void )
{
    struct timespec now;

    clock_gettime( CLOCK_MONOTONIC, &now );
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* No more records queued this run; broken: none written either. */
static void store_stop( struct nxp_store *store, int broken )
{
    pthread_mutex_lock( &store->lock );
    store->stopped = 1;
    if (broken) store->broken = 1;
    pthread_mutex_unlock( &store->lock );
}

/* The file at its limit; under the lock. */
static void store_full_locked( struct nxp_store *store, uint64_t file_max )
{
    if (!store->said_full)
        store_log( store, "the file is at its limit of %llu MB: nothing more recorded this run",
                   (unsigned long long)(file_max >> 20) );
    store->said_full = 1;
    store->stopped = 1;
}

/* ---- The set of keys, under the lock ------------------------------------- */

static size_t store_slot( uint64_t key, uint32_t type, size_t mask )
{
    uint64_t h = (key ^ ((uint64_t)type * 0x9e3779b97f4a7c15ull)) * 0xff51afd7ed558ccdull;
    return (size_t)(h ^ (h >> 29)) & mask;
}

static struct store_entry *store_find( struct nxp_store *store, uint32_t type, uint64_t key )
{
    size_t mask = store->capacity - 1, i;

    if (!store->capacity) return NULL;
    for (i = store_slot( key, type, mask ); store->entries[i].key; i = (i + 1) & mask)
        if (store->entries[i].key == key && store->entries[i].type == type) return &store->entries[i];
    return NULL;
}

/* The entry of key, made in state when it is not there; NULL = no memory. */
static struct store_entry *store_insert( struct nxp_store *store, uint32_t type, uint64_t key, uint32_t state )
{
    struct store_entry *entry;
    size_t i, mask;

    if ((entry = store_find( store, type, key ))) return entry;
    if ((store->count + 1) * 10 >= store->capacity * 7)
    {
        size_t capacity = store->capacity ? store->capacity * 2 : 1024, j;
        struct store_entry *entries = calloc( capacity, sizeof(*entries) );

        if (!entries) return NULL;
        for (j = 0; j < store->capacity; j++)
        {
            if (!store->entries[j].key) continue;
            for (i = store_slot( store->entries[j].key, store->entries[j].type, capacity - 1 ); entries[i].key;
                 i = (i + 1) & (capacity - 1)) ;
            entries[i] = store->entries[j];
        }
        free( store->entries );
        store->entries = entries;
        store->capacity = capacity;
    }
    mask = store->capacity - 1;
    for (i = store_slot( key, type, mask ); store->entries[i].key; i = (i + 1) & mask) ;
    entry = &store->entries[i];
    entry->key = key;
    entry->type = type;
    entry->state = state;
    entry->value = 0;
    store->count++;
    return entry;
}

/* ---- Reading the file, in the store's thread ----------------------------- */

struct store_reader
{
    int fd, error;
    unsigned char buffer[16384];
    size_t pos, len;
};

/* size bytes into data (NULL: only through the crc); 0 at the end of the
 * file, -1 at a read error. */
static int store_read( struct store_reader *reader, void *data, size_t size, uint32_t *crc )
{
    unsigned char *out = data;

    while (size)
    {
        size_t chunk;

        if (reader->pos == reader->len)
        {
            ssize_t got;

            do got = read( reader->fd, reader->buffer, sizeof(reader->buffer) );
            while (got < 0 && errno == EINTR);
            if (got < 0) { reader->error = errno; return -1; }
            if (!got) return 0;
            reader->pos = 0;
            reader->len = got;
        }
        chunk = reader->len - reader->pos;
        if (chunk > size) chunk = size;
        if (crc) *crc = nxp_crc32c( *crc, reader->buffer + reader->pos, chunk );
        if (out)
        {
            memcpy( out, reader->buffer + reader->pos, chunk );
            out += chunk;
        }
        reader->pos += chunk;
        size -= chunk;
    }
    return 1;
}

static void store_scan( struct nxp_store *store )
{
    struct store_reader *reader = malloc( sizeof(*reader) );
    struct nxp_file_header header;
    struct stat st;
    uint64_t offset = 0, file_size;
    const char *anew = NULL;
    int ret;

    if (fstat( store->fd, &st ) || !reader)
    {
        store_log( store, "not read (%s): nothing recorded this run", reader ? strerror( errno ) : "no memory" );
        free( reader );
        store_stop( store, 1 );
        return;
    }
    file_size = st.st_size;
    pthread_mutex_lock( &store->lock );
    store->stats.file_size = file_size;
    pthread_mutex_unlock( &store->lock );
    reader->fd = store->fd;
    reader->error = 0;
    reader->pos = reader->len = 0;
    lseek( store->fd, 0, SEEK_SET );

    if ((ret = store_read( reader, &header, sizeof(header), NULL )) <= 0)
        anew = ret < 0 ? NULL : file_size ? "shorter than its header" : "";
    else if (memcmp( header.magic, NXP_MAGIC, 8 ) ||
             header.crc32c != nxp_crc32c( 0, &header, offsetof(struct nxp_file_header, crc32c) ))
        anew = "not a file of recorded pipelines";
    else if (header.version != NXP_FORMAT_VERSION || header.header_size != NXP_FILE_HEADER_SIZE)
        anew = "of another format version";
    else if (header.tag_hash != store->tag_hash)
        anew = "of another graphics release";
    if (ret < 0) goto failed;
    if (anew)
    {
        if (anew[0]) store_log( store, "0 records: the file's %llu bytes are %s, started anew",
                                (unsigned long long)file_size, anew );
        else store_log( store, "0 records, a new file" );
        store->fresh = 1;
        free( reader );
        return;
    }

    offset = NXP_FILE_HEADER_SIZE;
    for (;;)
    {
        struct nxp_record_header record;
        unsigned char idmap[sizeof(struct nxp_idmap) + 64];
        int keep;
        uint32_t crc = 0;

        if (offset + NXP_RECORD_HEADER_SIZE > file_size) break;
        if ((ret = store_read( reader, &record, sizeof(record), NULL )) < 0) goto failed;
        if (!ret) break;
        if (record.seq != store->seq || !record.type || record.type >= NXP_REC_TYPE_COUNT ||
            record.size > NXP_RECORD_MAX || offset + NXP_RECORD_HEADER_SIZE + record.size > file_size || !record.key)
            break;
        crc = nxp_crc32c( 0, &record, offsetof(struct nxp_record_header, crc32c) );
        keep = record.type == NXP_REC_IDMAP && record.size <= sizeof(idmap);
        if ((ret = store_read( reader, keep ? idmap : NULL, record.size, &crc )) < 0) goto failed;
        if (!ret || crc != record.crc32c) break;

        pthread_mutex_lock( &store->lock );
        {
            struct store_entry *entry = store_insert( store, record.type, record.key, STATE_FILE );
            struct nxp_idmap map;

            /* A key queued before the file was read: written already, by an
             * earlier run. */
            if (entry) entry->state = STATE_FILE;
            if (entry && keep && nxp_decode_idmap( idmap, record.size, &map ) == NXP_OK)
                entry->value = map.module_key;
            store->stats.records++;
            store->stats.by_type[record.type]++;
        }
        pthread_mutex_unlock( &store->lock );
        offset += NXP_RECORD_HEADER_SIZE + record.size;
        store->seq++;
    }
    pthread_mutex_lock( &store->lock );
    store->stats.sound_size = offset;
    store->end = offset;
    pthread_mutex_unlock( &store->lock );
    if (file_size > offset) store->cut_pending = 1;
    if (file_size > offset)
        store_log( store, "%u records, %llu KB; the %llu bytes after them are not a whole record, cut before "
                   "the first one added", store->seq, (unsigned long long)(offset >> 10),
                   (unsigned long long)(file_size - offset) );
    else
        store_log( store, "%u records, %llu KB", store->seq, (unsigned long long)(offset >> 10) );
    free( reader );
    return;

failed:
    /* Not a tear: the next run may read it whole. */
    store_log( store, "read error at byte %llu (%s): nothing cut, nothing recorded this run",
               (unsigned long long)offset, strerror( reader->error ) );
    store_stop( store, 1 );
    free( reader );
}

/* ---- Writing, in the store's thread -------------------------------------- */

static ssize_t store_write_some( struct nxp_store *store, const void *data, size_t size )
{
    return store->options.write ? store->options.write( store->fd, data, size ) : write( store->fd, data, size );
}

static int store_write_at( struct nxp_store *store, uint64_t offset, const void *data, size_t size )
{
    const unsigned char *p = data;

    if (lseek( store->fd, offset, SEEK_SET ) != (off_t)offset) return 0;
    while (size)
    {
        ssize_t done = store_write_some( store, p, size );

        if (done < 0 && errno == EINTR) continue;
        if (done <= 0) return 0;
        p += done;
        size -= done;
    }
    return 1;
}

/* A new file's header, or the broken tail cut, before the first append. */
static int store_prepare( struct nxp_store *store )
{
    if (store->fresh)
    {
        struct nxp_file_header header;

        nxp_file_header_init( &header, store->tag_hash );
        if (ftruncate( store->fd, 0 ) || !store_write_at( store, 0, &header, sizeof(header) ))
        {
            store_log( store, "header not written (%s): nothing recorded this run", strerror( errno ) );
            return 0;
        }
        store->fresh = 0;
        pthread_mutex_lock( &store->lock );
        store->end = NXP_FILE_HEADER_SIZE;
        pthread_mutex_unlock( &store->lock );
        store->seq = 0;
    }
    else if (store->cut_pending)
    {
        /* Not cut: written over, which the reader takes as well -- it stops at
         * the first record whose number is not the next. */
        if (ftruncate( store->fd, store->end ))
            store_log( store, "broken tail not cut (%s): records go over it", strerror( errno ) );
        store->cut_pending = 0;
    }
    return 1;
}

/* The batch to the file: all or, at an error, nothing more this run. */
static void store_commit( struct nxp_store *store, uint32_t records )
{
    if (!store->batch_size) return;
    if (store->broken) ;
    else if (store_prepare( store ) && store_write_at( store, store->end, store->batch, store->batch_size ))
    {
        pthread_mutex_lock( &store->lock );
        store->end += store->batch_size;
        pthread_mutex_unlock( &store->lock );
        store->seq += records;
    }
    else
    {
        store_log( store, "write of %zu bytes at byte %llu failed (%s): the file cut back to its whole records, "
                   "nothing more recorded this run", store->batch_size, (unsigned long long)store->end,
                   strerror( errno ) );
        if (!store->fresh && ftruncate( store->fd, store->end )) store->cut_pending = 1;
        store_stop( store, 1 );
    }
    store->batch_size = 0;
}

static int store_batch_reserve( struct nxp_store *store, size_t size )
{
    unsigned char *batch;
    size_t capacity;

    if (store->batch_size + size <= store->batch_capacity) return 1;
    capacity = store->batch_capacity ? store->batch_capacity : 65536;
    while (capacity < store->batch_size + size) capacity *= 2;
    if (!(batch = realloc( store->batch, capacity ))) return 0;
    store->batch = batch;
    store->batch_capacity = capacity;
    return 1;
}

static void store_unadd( struct nxp_store *store, uint32_t type )
{
    pthread_mutex_lock( &store->lock );
    store->stats.added--;
    store->stats.added_by_type[type]--;
    pthread_mutex_unlock( &store->lock );
}

static void store_write_items( struct nxp_store *store, struct store_item *items )
{
    uint64_t file_max = store->options.file_max ? store->options.file_max : NXP_FILE_MAX;
    uint64_t batch_bytes = store->options.batch_bytes ? store->options.batch_bytes : NXP_BATCH_BYTES;
    uint32_t records = 0;

    while (items)
    {
        struct store_item *item = items;
        struct nxp_record_header header;
        struct nxp_buf encoded = {0};
        const void *payload = item->data;
        size_t size = item->size;
        struct store_entry *entry;
        int in_file;

        items = item->next;
        if (store->broken) goto next;
        pthread_mutex_lock( &store->lock );
        entry = store_find( store, item->type, item->key );
        in_file = entry && entry->state == STATE_FILE;
        pthread_mutex_unlock( &store->lock );
        if (in_file) goto next;   /* an earlier run wrote it: not added after all */
        if (item->encode)
        {
            if (item->encode( item->data, item->size, &encoded ) != NXP_OK || encoded.failed) goto next;
            payload = encoded.data;
            size = encoded.size;
        }
        if (!size || size > NXP_RECORD_MAX) goto next;
        if ((store->fresh ? NXP_FILE_HEADER_SIZE : store->end) + store->batch_size + NXP_RECORD_HEADER_SIZE + size >
            file_max)
        {
            pthread_mutex_lock( &store->lock );
            store_full_locked( store, file_max );
            store->stats.dropped++;
            pthread_mutex_unlock( &store->lock );
            goto next;
        }
        if (!store_batch_reserve( store, NXP_RECORD_HEADER_SIZE + size )) goto next;
        nxp_record_header_init( &header, item->type, item->key, store->seq + records, payload, size );
        memcpy( store->batch + store->batch_size, &header, sizeof(header) );
        memcpy( store->batch + store->batch_size + sizeof(header), payload, size );
        store->batch_size += NXP_RECORD_HEADER_SIZE + size;
        records++;
        pthread_mutex_lock( &store->lock );
        if ((entry = store_find( store, item->type, item->key ))) entry->state = STATE_FILE;
        pthread_mutex_unlock( &store->lock );
        if (store->batch_size >= batch_bytes)
        {
            store_commit( store, records );
            records = 0;
        }
        nxp_buf_free( &encoded );
        free( item );
        continue;
next:
        store_unadd( store, item->type );
        nxp_buf_free( &encoded );
        free( item );
    }
    store_commit( store, records );
}

static void *store_thread( void *arg )
{
    struct nxp_store *store = arg;
    unsigned int batch_ms = store->options.batch_ms ? store->options.batch_ms : NXP_BATCH_MS;
    uint64_t batch_bytes = store->options.batch_bytes ? store->options.batch_bytes : NXP_BATCH_BYTES;

    if (store->options.before_read) store->options.before_read();
    store_scan( store );
    pthread_mutex_lock( &store->lock );
    store->ready = 1;
    pthread_cond_broadcast( &store->done );
    for (;;)
    {
        if (store->head)
        {
            uint64_t now = store_now_ms();
            int due = store->flush_wanted != store->flush_done || store->closing ||
                      store->queued_bytes >= batch_bytes || now - store->first_queued_ms >= batch_ms;

            if (!due)
            {
                struct timespec deadline = {0};
                uint64_t wait = store->first_queued_ms + batch_ms - now;

                /* newlib's realtime clock fails until the time service has
                 * set the boot time (horizon.c): a short sleep, unlocked,
                 * rather than a wait to a deadline of whatever the stack
                 * held -- over at once, again and again, or never.
                 */
                if (clock_gettime( CLOCK_REALTIME, &deadline ))
                {
                    struct timespec nap = { 0, (long)(wait < 20 ? wait : 20) * 1000000 };

                    pthread_mutex_unlock( &store->lock );
                    nanosleep( &nap, NULL );
                    pthread_mutex_lock( &store->lock );
                    continue;
                }
                deadline.tv_sec += wait / 1000;
                deadline.tv_nsec += (wait % 1000) * 1000000;
                if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
                pthread_cond_timedwait( &store->wake, &store->lock, &deadline );
                continue;
            }
            else
            {
                struct store_item *items = store->head;
                unsigned int wanted = store->flush_wanted;
                uint64_t bytes = 0;
                struct store_item *item;

                for (item = items; item; item = item->next) bytes += NXP_RECORD_HEADER_SIZE + item->size;
                store->head = NULL;
                store->tail = &store->head;
                pthread_mutex_unlock( &store->lock );
                store_write_items( store, items );
                pthread_mutex_lock( &store->lock );
                store->queued_bytes -= bytes;
                store->flush_done = wanted;
                pthread_cond_broadcast( &store->done );
                continue;
            }
        }
        store->flush_done = store->flush_wanted;
        pthread_cond_broadcast( &store->done );
        if (store->closing) break;
        pthread_cond_wait( &store->wake, &store->lock );
    }
    pthread_mutex_unlock( &store->lock );
    return NULL;
}

/* ---- API ----------------------------------------------------------------- */

int nxp_store_make_dirs( const char *path )
{
    char dir[512];
    size_t i, len = strlen( path );

    if (len >= sizeof(dir)) return -1;
    memcpy( dir, path, len + 1 );
    for (i = 1; i < len; i++)
    {
        if (dir[i] != '/') continue;
        dir[i] = 0;
        /* "sdmc:" is no folder to make; the rest may be there already. */
        if (dir[i - 1] != ':') mkdir( dir, 0777 );
        dir[i] = '/';
    }
    return 0;
}

int nxp_store_open_ex( struct nxp_store **ret, const char *path, uint64_t tag_hash,
                       const struct nxp_store_options *options )
{
    struct nxp_store *store;
    pthread_attr_t attr;

    *ret = NULL;
    if (!(store = calloc( 1, sizeof(*store) ))) return NXP_NOMEM;
    if ((store->fd = open( path, O_RDWR | O_CREAT, 0666 )) < 0)
    {
        int error = errno;
        free( store );
        errno = error;
        return -1;
    }
    if (options) store->options = *options;
    snprintf( store->prefix, sizeof(store->prefix), "%s", options && options->prefix ? options->prefix : "" );
    store->options.prefix = store->prefix;
    store->tag_hash = tag_hash;
    store->tail = &store->head;
    pthread_mutex_init( &store->lock, NULL );
    pthread_cond_init( &store->wake, NULL );
    pthread_cond_init( &store->done, NULL );
    pthread_attr_init( &attr );
    /* It packs modules (zstd) and allocates, and a refused allocation reclaims
     * through compression on the same stack: the size the runtime's other
     * such threads have (libnx stacks have no guard). */
    pthread_attr_setstacksize( &attr, 256 * 1024 );
    if (pthread_create( &store->thread, &attr, store_thread, store ))
    {
        pthread_attr_destroy( &attr );
        close( store->fd );
        pthread_mutex_destroy( &store->lock );
        pthread_cond_destroy( &store->wake );
        pthread_cond_destroy( &store->done );
        free( store );
        return NXP_NOMEM;
    }
    pthread_attr_destroy( &attr );
    *ret = store;
    return NXP_OK;
}

int nxp_store_open( struct nxp_store **store, const char *path, uint64_t tag_hash )
{
    return nxp_store_open_ex( store, path, tag_hash, NULL );
}

void nxp_store_wait_ready( struct nxp_store *store )
{
    pthread_mutex_lock( &store->lock );
    while (!store->ready) pthread_cond_wait( &store->done, &store->lock );
    pthread_mutex_unlock( &store->lock );
}

int nxp_store_ready( struct nxp_store *store )
{
    int ready;

    pthread_mutex_lock( &store->lock );
    ready = store->ready;
    pthread_mutex_unlock( &store->lock );
    return ready;
}

int nxp_store_has( struct nxp_store *store, uint32_t type, uint64_t key )
{
    int has;

    pthread_mutex_lock( &store->lock );
    has = store_find( store, type, key ) != NULL;
    pthread_mutex_unlock( &store->lock );
    return has;
}

uint64_t nxp_store_identifier( struct nxp_store *store, const uint8_t *identifier, uint32_t size, int wait )
{
    struct store_entry *entry;
    uint64_t module = 0;

    if (!size || size > NXP_IDENTIFIER_MAX) return 0;
    if (wait) nxp_store_wait_ready( store );
    pthread_mutex_lock( &store->lock );
    if ((entry = store_find( store, NXP_REC_IDMAP, nxp_idmap_key( identifier, size ) ))) module = entry->value;
    pthread_mutex_unlock( &store->lock );
    return module;
}

static int store_queue( struct nxp_store *store, struct store_item *item )
{
    uint64_t queue_max = store->options.queue_max ? store->options.queue_max : NXP_QUEUE_MAX;
    uint64_t file_max = store->options.file_max ? store->options.file_max : NXP_FILE_MAX;
    uint64_t batch_bytes = store->options.batch_bytes ? store->options.batch_bytes : NXP_BATCH_BYTES;
    uint64_t bytes = NXP_RECORD_HEADER_SIZE + item->size;
    int ret = NXP_OK;

    pthread_mutex_lock( &store->lock );
    if (store_find( store, item->type, item->key )) ret = NXP_SKIP;
    else if (store->stopped || store->closing) ret = NXP_TOO_BIG;
    else if (store->queued_bytes + bytes > queue_max)
    {
        /* The card is that far behind: the game must not wait, nor the heap
         * fill with records. */
        store_log( store, "%llu KB queued and not written: nothing more recorded this run",
                   (unsigned long long)(store->queued_bytes >> 10) );
        store->stopped = 1;
        ret = NXP_TOO_BIG;
    }
    /* The writer checks it exactly; this keeps the queue from growing past it. */
    else if (store->ready && store->end + store->queued_bytes + bytes > file_max)
    {
        store_full_locked( store, file_max );
        ret = NXP_TOO_BIG;
    }
    else if (!store_insert( store, item->type, item->key, STATE_QUEUED )) ret = NXP_NOMEM;
    if (ret == NXP_TOO_BIG) store->stats.dropped++;
    if (ret == NXP_OK)
    {
        if (!store->head) store->first_queued_ms = store_now_ms();
        item->next = NULL;
        *store->tail = item;
        store->tail = &item->next;
        store->queued_bytes += bytes;
        store->stats.added++;
        store->stats.added_by_type[item->type]++;
        /* A batch to write, or the first record of one to time. */
        if (store->queued_bytes >= batch_bytes || store->head == item) pthread_cond_signal( &store->wake );
    }
    pthread_mutex_unlock( &store->lock );
    return ret;
}

int nxp_store_add( struct nxp_store *store, uint32_t type, uint64_t key, const void *payload, size_t size )
{
    struct store_item *item;
    int ret;

    if (!key || !type || type >= NXP_REC_TYPE_COUNT) return NXP_CORRUPT;
    if (!size || size > NXP_RECORD_MAX) return NXP_TOO_BIG;
    if (nxp_store_has( store, type, key )) return NXP_SKIP;
    if (!(item = malloc( sizeof(*item) + size ))) return NXP_NOMEM;
    item->encode = NULL;
    item->key = key;
    item->type = type;
    item->size = size;
    memcpy( item->data, payload, size );
    if ((ret = store_queue( store, item )) != NXP_OK) free( item );
    return ret;
}

int nxp_store_add_deferred( struct nxp_store *store, uint32_t type, uint64_t key, void *raw, size_t size,
                            nxp_store_encode_fn encode )
{
    struct store_item *item;
    int ret;

    if (!key || !type || type >= NXP_REC_TYPE_COUNT) { free( raw ); return NXP_CORRUPT; }
    if (!size || size > NXP_RECORD_MAX) { free( raw ); return NXP_TOO_BIG; }
    if (!(item = malloc( sizeof(*item) + size ))) { free( raw ); return NXP_NOMEM; }
    item->encode = encode;
    item->key = key;
    item->type = type;
    item->size = size;
    memcpy( item->data, raw, size );
    free( raw );
    if ((ret = store_queue( store, item )) != NXP_OK) free( item );
    return ret;
}

int nxp_store_flush( struct nxp_store *store )
{
    unsigned int wanted;
    int stopped;

    pthread_mutex_lock( &store->lock );
    wanted = ++store->flush_wanted;
    pthread_cond_signal( &store->wake );
    while (!store->ready || (int)(wanted - store->flush_done) > 0) pthread_cond_wait( &store->done, &store->lock );
    stopped = store->stopped;
    pthread_mutex_unlock( &store->lock );
    return stopped ? NXP_TOO_BIG : NXP_OK;
}

void nxp_store_stats( struct nxp_store *store, struct nxp_store_stats *stats )
{
    pthread_mutex_lock( &store->lock );
    *stats = store->stats;
    stats->queued_bytes = store->queued_bytes;
    pthread_mutex_unlock( &store->lock );
}

void nxp_store_close( struct nxp_store *store )
{
    struct store_item *item;

    if (!store) return;
    nxp_store_flush( store );
    pthread_mutex_lock( &store->lock );
    store->closing = 1;
    pthread_cond_signal( &store->wake );
    pthread_mutex_unlock( &store->lock );
    pthread_join( store->thread, NULL );
    close( store->fd );
    while ((item = store->head))
    {
        store->head = item->next;
        free( item );
    }
    pthread_mutex_destroy( &store->lock );
    pthread_cond_destroy( &store->wake );
    pthread_cond_destroy( &store->done );
    free( store->entries );
    free( store->batch );
    free( store );
}
