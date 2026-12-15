/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 *
 * Fast waits (fast-waits in a game's settings): events,
 * semaphores and mutexes set, released, queried and waited for on the calling
 * thread without the server's object lock.
 *
 * With Horizon sync every request on a server object takes one lock,
 * horizon_server_objects_mutex, and a waiter sleeps on a condition variable
 * of that lock, so a woken thread first queues for the lock behind whoever
 * woke it. In DmC's fights the game's threads set events 10,000 times a
 * second at 15-33 us each, the lock was taken 15,000 times a second and a
 * fifth of the takes waited for it.
 *
 * Here the state of those three kinds of object (signaled, count, the mutex's
 * owner), every list of waiters and a cache of their handles are guarded by a
 * lock of their own, horizon_fast_lock. Whoever holds both took the server's
 * lock first; nothing takes the server's lock while holding this one. The
 * server's handlers work as before and take this lock, which is recursive per
 * thread, around what they read or change of that state.
 * horizon_server_sync_call asks here first:
 *
 * - SetEvent, ResetEvent, PulseEvent, ReleaseSemaphore, ReleaseMutex and the
 *   queries answer under this lock alone when the handle is known (a handle
 *   is learnt the first time the server's lock serves it, and forgotten when
 *   it is closed) and no waiter of the server's waits for the object, nor any
 *   select sleeps on the shared condition variable: the waiters it may
 *   satisfy are then all fast ones, which it serves itself.
 * - A wait for any or all of such handles, not alertable, takes what is
 *   signaled at once, or sleeps on a word of its own (svcWaitForAddress).
 *   Whoever satisfies it -- here or under the server's lock -- takes what it
 *   waited for on its behalf, takes it off the queues and sets the word after
 *   letting the lock go, so the woken thread returns holding no lock at all.
 *
 * What it cannot see goes to the server's lock as before, having taken
 * nothing: an unknown handle, a thread asked to stop or end, an operation of
 * a socket ready for some thread, the quit. A fast waiter that something else
 * must reach -- a suspension, its thread's end, a ready socket operation -- is
 * kicked: taken off the queues with nothing taken, it asks the server's lock
 * from the start, and the deadline, absolute in the request, still holds. A
 * handle closed while a fast waiter waits for its object keeps a reference
 * for the waiter, given back under the server's lock once the last has gone.
 *
 * The includer defines, before including this: struct horizon_server_object
 * (type, signaled, manual_reset, count, max, mutex, refs, waiters -- the
 * server's waiters -- and the fast_* fields below), the HORIZON_* statuses,
 * types and requests, horizon_mutex_* (horizon_threads.h), struct
 * nx_sync_fast_stats (horizon_sync_lock.h), and these:
 *   int horizon_fast_futex_wait( int *word, long long ns );   sleeps while *word is 0
 *   void horizon_fast_futex_wake( int *word );
 *   long long horizon_fast_time_left( long long timeout );   100 ns left of a select's timeout, 0 when it has passed
 *   int horizon_fast_quitting( void );
 *   int horizon_fast_asyncs_ready( void );                    an operation is ready for some thread
 *   int horizon_fast_thread_stopped( const struct horizon_server_object *thread );
 *   void horizon_fast_note_wake( struct horizon_server_object *object, unsigned int tid );
 */
#ifndef WINE_HORIZON_SYNC_FAST_H
#define WINE_HORIZON_SYNC_FAST_H

/* Windows waits for 64 objects at most. */
#define HORIZON_FAST_MAX_HANDLES 64
/* Handles by value, direct-mapped: they grow by 4, so the 4096 after the
 * first take a slot each (handle ^ handle >> 2 keeps those apart, and any
 * other small numbers too). */
#define HORIZON_FAST_CACHE_SIZE  4096
/* A sleep's longest slice (100 ns), between looks at the quit. */
#define HORIZON_FAST_SLICE       2500000LL
/* Wake-ups a thread keeps to make after it lets the lock go. */
#define HORIZON_FAST_WAKES       16

enum horizon_fast_word
{
    HORIZON_FAST_WAITING,
    HORIZON_FAST_DONE,     /* it has what it waited for: status */
    HORIZON_FAST_KICKED,   /* nothing taken: the server's lock decides */
};

struct horizon_fast_waiter;

struct horizon_fast_link
{
    struct horizon_fast_link *next, *prev;  /* in the object's fast_waiters, a ring */
    struct horizon_server_object *object;
    struct horizon_fast_waiter *waiter;
};

struct horizon_fast_waiter
{
    struct horizon_fast_waiter *next, **prev;  /* in horizon_fast_waiters */
    struct horizon_server_object *thread;
    unsigned int tid, count, status;
    int wait_all, queued;
    int word;  /* enum horizon_fast_word */
    struct horizon_fast_link links[HORIZON_FAST_MAX_HANDLES];
};

struct horizon_fast_slot
{
    unsigned int handle;
    struct horizon_server_object *object;
};

static pthread_mutex_t horizon_fast_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread unsigned int horizon_fast_depth;
static __thread int *horizon_fast_wakes[HORIZON_FAST_WAKES];
static __thread unsigned int horizon_fast_wake_count;
static struct horizon_fast_waiter *horizon_fast_waiters;
static struct horizon_fast_slot horizon_fast_cache[HORIZON_FAST_CACHE_SIZE];
/* Objects whose handles closed while fast waiters waited, those gone now. */
static struct horizon_server_object *horizon_fast_released;
/* Selects sleeping on the shared condition variable: what changes an object
 * has to broadcast it, which only the server's lock can. */
static unsigned int horizon_fast_legacy;

extern struct nx_sync_fast_stats wine_nx_sync_fast_stats;

static inline void horizon_fast_count( unsigned long long *counter )
{
    __atomic_add_fetch( counter, 1, __ATOMIC_RELAXED );
}

static void horizon_fast_lock_take( void )
{
    if (horizon_fast_depth++) return;
    if (!pthread_mutex_trylock( &horizon_fast_lock )) return;
    horizon_fast_count( &wine_nx_sync_fast_stats.lock_waited );
    pthread_mutex_lock( &horizon_fast_lock );
}

/* The wake-ups go out once the lock is free: a woken waiter needs no lock, but
 * one woken while it is held could find its core taken by the waker's turn. A
 * waiter may have returned by then, and the word be its stack again: a wait
 * there wakes for nothing and looks again, as every wait on an address does. */
static void horizon_fast_lock_drop( void )
{
    unsigned int i, count;

    if (--horizon_fast_depth) return;
    count = horizon_fast_wake_count;
    horizon_fast_wake_count = 0;
    pthread_mutex_unlock( &horizon_fast_lock );
    for (i = 0; i < count; i++) horizon_fast_futex_wake( horizon_fast_wakes[i] );
}

static void horizon_fast_wake_later( int *word )
{
    if (horizon_fast_wake_count < HORIZON_FAST_WAKES) horizon_fast_wakes[horizon_fast_wake_count++] = word;
    else horizon_fast_futex_wake( word );
}

/* A select about to sleep on the shared condition variable (+1), or awake (-1);
 * the select adds itself under the lock, in its look at the objects. */
static void horizon_fast_legacy_add( int delta )
{
    __atomic_add_fetch( &horizon_fast_legacy, delta, __ATOMIC_RELAXED );
}

static int horizon_fast_kind( const struct horizon_server_object *object )
{
    return object->type == HORIZON_SERVER_OBJECT_EVENT || object->type == HORIZON_SERVER_OBJECT_MUTEX ||
           object->type == HORIZON_SERVER_OBJECT_SEMAPHORE;
}

static struct horizon_fast_slot *horizon_fast_slot( unsigned int handle )
{
    return &horizon_fast_cache[(handle ^ handle >> 2) & (HORIZON_FAST_CACHE_SIZE - 1)];
}

/* Under the server's lock: handle names object. */
static void horizon_fast_learn_locked( unsigned int handle, struct horizon_server_object *object )
{
    struct horizon_fast_slot *slot;

    if (!handle || !object || !horizon_fast_kind( object )) return;
    horizon_fast_lock_take();
    slot = horizon_fast_slot( handle );
    slot->handle = handle;
    slot->object = object;
    horizon_fast_lock_drop();
}

/* Under the server's lock, as handle closes: forgotten here, and while fast
 * waiters wait for its object they keep a reference to it. */
static void horizon_fast_forget_locked( unsigned int handle, struct horizon_server_object *object )
{
    struct horizon_fast_slot *slot;

    if (!object || !horizon_fast_kind( object )) return;
    horizon_fast_lock_take();
    slot = horizon_fast_slot( handle );
    if (slot->handle == handle)
    {
        slot->handle = 0;
        slot->object = NULL;
    }
    if (object->fast_links)
    {
        object->fast_pins++;
        object->refs++;
    }
    horizon_fast_lock_drop();
}

static struct horizon_server_object *horizon_fast_find( unsigned int handle )
{
    struct horizon_fast_slot *slot = horizon_fast_slot( handle );

    return handle && slot->handle == handle ? slot->object : NULL;
}

/* A fast waiter's link to object is gone; the last one gives back what a
 * closed handle kept for them (horizon_fast_release_locked). */
static void horizon_fast_unlinked( struct horizon_server_object *object )
{
    if (--object->fast_links || !object->fast_pins || object->fast_release_queued) return;
    object->fast_release_queued = 1;
    object->fast_release_next = horizon_fast_released;
    __atomic_store_n( &horizon_fast_released, object, __ATOMIC_RELAXED );
}

/* Under the server's lock: the references closed handles kept for fast
 * waiters that have gone; free_object takes an object with none left. */
static void horizon_fast_release_locked( void (*free_object)( struct horizon_server_object * ) )
{
    struct horizon_server_object *object, *next, *dead = NULL;

    if (!__atomic_load_n( &horizon_fast_released, __ATOMIC_RELAXED )) return;
    horizon_fast_lock_take();
    object = horizon_fast_released;
    horizon_fast_released = NULL;
    for (; object; object = next)
    {
        next = object->fast_release_next;
        object->fast_release_next = NULL;
        object->fast_release_queued = 0;
        /* Waited for again through another handle: the last of those queues it. */
        if (object->fast_links) continue;
        object->refs -= object->fast_pins;
        object->fast_pins = 0;
        if (object->refs) continue;
        object->fast_release_next = dead;
        dead = object;
    }
    horizon_fast_lock_drop();
    for (; dead; dead = next)
    {
        next = dead->fast_release_next;
        dead->fast_release_next = NULL;
        free_object( dead );
    }
}

static void horizon_fast_queue_locked( struct horizon_fast_waiter *waiter )
{
    unsigned int i;

    for (i = 0; i < waiter->count; i++)
    {
        struct horizon_fast_link *link = &waiter->links[i];
        struct horizon_server_object *object = link->object;

        link->waiter = waiter;
        if (object->fast_waiters)
        {
            link->next = object->fast_waiters;
            link->prev = object->fast_waiters->prev;
            link->prev->next = link;
            link->next->prev = link;
        }
        else object->fast_waiters = link->next = link->prev = link;
        object->fast_links++;
    }
    waiter->next = horizon_fast_waiters;
    waiter->prev = &horizon_fast_waiters;
    if (waiter->next) waiter->next->prev = &waiter->next;
    horizon_fast_waiters = waiter;
    waiter->queued = 1;
}

static void horizon_fast_unqueue_locked( struct horizon_fast_waiter *waiter )
{
    unsigned int i;

    if (!waiter->queued) return;
    waiter->queued = 0;
    *waiter->prev = waiter->next;
    if (waiter->next) waiter->next->prev = waiter->prev;
    for (i = 0; i < waiter->count; i++)
    {
        struct horizon_fast_link *link = &waiter->links[i];
        struct horizon_server_object *object = link->object;

        if (link->next == link) object->fast_waiters = NULL;
        else
        {
            link->prev->next = link->next;
            link->next->prev = link->prev;
            if (object->fast_waiters == link) object->fast_waiters = link->next;
        }
        horizon_fast_unlinked( object );
    }
}

/* Off the queues with word, then woken once the lock is let go; the waiter
 * is not touched after the word is set. */
static void horizon_fast_finish_locked( struct horizon_fast_waiter *waiter, unsigned int status, int word )
{
    horizon_fast_unqueue_locked( waiter );
    waiter->status = status;
    __atomic_store_n( &waiter->word, word, __ATOMIC_RELEASE );
    horizon_fast_wake_later( &waiter->word );
}

static int horizon_fast_signaled( const struct horizon_server_object *object, unsigned int tid )
{
    switch (object->type)
    {
    case HORIZON_SERVER_OBJECT_EVENT: return object->signaled;
    case HORIZON_SERVER_OBJECT_MUTEX: return horizon_mutex_signaled( &object->mutex, tid );
    case HORIZON_SERVER_OBJECT_SEMAPHORE: return object->count > 0;
    default: return 0;
    }
}

/* Takes what a wait gets of object, as horizon_server_consume_signal does;
 * 1 when that is a mutex its owner left. */
static int horizon_fast_take( struct horizon_server_object *object, unsigned int tid )
{
    switch (object->type)
    {
    case HORIZON_SERVER_OBJECT_EVENT:
        if (!object->manual_reset) object->signaled = 0;
        return 0;
    case HORIZON_SERVER_OBJECT_MUTEX:
        return horizon_mutex_acquire( &object->mutex, tid );
    case HORIZON_SERVER_OBJECT_SEMAPHORE:
        if (object->count) object->count--;
        return 0;
    default:
        return 0;
    }
}

/* The wait's status having taken what it waits for, or TIMEOUT and nothing
 * taken: horizon_server_select_wait over the objects themselves. */
static unsigned int horizon_fast_try_locked( struct horizon_fast_waiter *waiter )
{
    unsigned int i, status = HORIZON_STATUS_SUCCESS;

    if (waiter->wait_all)
    {
        for (i = 0; i < waiter->count; i++)
            if (!horizon_fast_signaled( waiter->links[i].object, waiter->tid )) return HORIZON_STATUS_TIMEOUT;
        for (i = 0; i < waiter->count; i++)
            if (horizon_fast_take( waiter->links[i].object, waiter->tid )) status = HORIZON_STATUS_ABANDONED_WAIT_0;
        return status;
    }
    for (i = 0; i < waiter->count; i++)
        if (horizon_fast_signaled( waiter->links[i].object, waiter->tid ))
            return (horizon_fast_take( waiter->links[i].object, waiter->tid ) ? HORIZON_STATUS_ABANDONED_WAIT_0
                                                                             : HORIZON_STATUS_SUCCESS) + i;
    return HORIZON_STATUS_TIMEOUT;
}

/* Under this lock, after object changed: its fast waiters, in the order they
 * came, each given what it waits for while there is any; one whose thread is
 * to stop or end is kicked instead, as the server's queue only wakes it. */
static void horizon_fast_notify_locked( struct horizon_server_object *object )
{
    for (;;)
    {
        struct horizon_fast_link *first = object->fast_waiters, *link = first;
        int changed = 0;

        if (!link) return;
        do
        {
            struct horizon_fast_waiter *waiter = link->waiter;
            unsigned int status;

            if (horizon_fast_thread_stopped( waiter->thread ))
            {
                horizon_fast_finish_locked( waiter, 0, HORIZON_FAST_KICKED );
                horizon_fast_count( &wine_nx_sync_fast_stats.kicked );
                changed = 1;
                break;
            }
            if ((status = horizon_fast_try_locked( waiter )) != HORIZON_STATUS_TIMEOUT)
            {
                horizon_fast_finish_locked( waiter, status, HORIZON_FAST_DONE );
                changed = 1;
                break;
            }
        } while ((link = link->next) != first);
        if (!changed) return;
    }
}

/* Under this lock: the fast waiters which says (all, with none) back to the
 * server's lock, nothing taken. */
static void horizon_fast_kick_locked( int (*which)( const struct horizon_fast_waiter *, void * ), void *context )
{
    struct horizon_fast_waiter *waiter, *next;

    for (waiter = horizon_fast_waiters; waiter; waiter = next)
    {
        next = waiter->next;
        if (which && !which( waiter, context )) continue;
        horizon_fast_finish_locked( waiter, 0, HORIZON_FAST_KICKED );
        horizon_fast_count( &wine_nx_sync_fast_stats.kicked );
    }
}

static void horizon_fast_kick_all_locked( void )
{
    horizon_fast_lock_take();
    horizon_fast_kick_locked( NULL, NULL );
    horizon_fast_lock_drop();
}

/* Under this lock: handle's object of type, or NULL when the server's lock
 * has to answer -- not known, another type (its error), or, for a change, a
 * waiter of the server's on it or a select on the shared condition variable. */
static struct horizon_server_object *horizon_fast_object_locked( unsigned int handle, int type, int change )
{
    struct horizon_server_object *object = horizon_fast_find( handle );

    if (!object)
    {
        horizon_fast_count( &wine_nx_sync_fast_stats.missed );
        return NULL;
    }
    if (object->type != type) return NULL;
    if (change && (object->waiters || __atomic_load_n( &horizon_fast_legacy, __ATOMIC_RELAXED )))
    {
        horizon_fast_count( &wine_nx_sync_fast_stats.to_server );
        return NULL;
    }
    return object;
}

static void horizon_fast_changed_locked( struct horizon_server_object *object, unsigned int tid )
{
    horizon_fast_note_wake( object, tid );
    horizon_fast_notify_locked( object );
}

/* 1: answered here, *state the event's before; 0: for the server's lock. */
static int horizon_fast_event_op( unsigned int handle, int op, unsigned int tid, int *state )
{
    struct horizon_server_object *object;

    if (op != HORIZON_PULSE_EVENT && op != HORIZON_SET_EVENT && op != HORIZON_RESET_EVENT) return 0;
    horizon_fast_lock_take();
    if (!(object = horizon_fast_object_locked( handle, HORIZON_SERVER_OBJECT_EVENT, 1 )))
    {
        horizon_fast_lock_drop();
        return 0;
    }
    *state = object->signaled;
    switch (op)
    {
    case HORIZON_PULSE_EVENT:
        object->signaled = 1;
        horizon_fast_changed_locked( object, tid );
        object->signaled = 0;
        break;
    case HORIZON_SET_EVENT:
        if (object->signaled) break;
        object->signaled = 1;
        horizon_fast_changed_locked( object, tid );
        break;
    default:
        object->signaled = 0;
        break;
    }
    horizon_fast_lock_drop();
    return 1;
}

static int horizon_fast_release_semaphore( unsigned int handle, unsigned int count, unsigned int tid,
                                           unsigned int *previous, unsigned int *status )
{
    struct horizon_server_object *object;

    horizon_fast_lock_take();
    if (!(object = horizon_fast_object_locked( handle, HORIZON_SERVER_OBJECT_SEMAPHORE, 1 )))
    {
        horizon_fast_lock_drop();
        return 0;
    }
    if (!count) *status = HORIZON_STATUS_INVALID_PARAMETER;
    else if (count > object->max || object->count > object->max - count)
        *status = HORIZON_STATUS_SEMAPHORE_LIMIT_EXCEEDED;
    else
    {
        *status = HORIZON_STATUS_SUCCESS;
        *previous = object->count;
        object->count += count;
        horizon_fast_changed_locked( object, tid );
    }
    horizon_fast_lock_drop();
    return 1;
}

static int horizon_fast_release_mutex( unsigned int handle, unsigned int tid, unsigned int *previous,
                                       unsigned int *status )
{
    struct horizon_server_object *object;

    horizon_fast_lock_take();
    if (!(object = horizon_fast_object_locked( handle, HORIZON_SERVER_OBJECT_MUTEX, 1 )))
    {
        horizon_fast_lock_drop();
        return 0;
    }
    *status = horizon_mutex_release( &object->mutex, tid, previous );
    /* Only a release that frees the mutex lets a waiter take it. */
    if (!*status && !object->mutex.count) horizon_fast_changed_locked( object, tid );
    horizon_fast_lock_drop();
    return 1;
}

/* A wait for any or all of handles: 1 with *status when it ended here, 0 when
 * the server's lock has to do it, nothing taken. timeout is the request's. */
static int horizon_fast_select( struct horizon_server_object *thread, unsigned int tid, const unsigned int *handles,
                                unsigned int count, int wait_all, long long timeout, unsigned int *status )
{
    struct horizon_fast_waiter waiter;
    long long left = 0;
    unsigned int i;
    int word;

    if (!thread || !count || count > HORIZON_FAST_MAX_HANDLES) return 0;
    waiter.thread = thread;
    waiter.tid = tid;
    waiter.count = count;
    waiter.wait_all = wait_all;
    waiter.queued = 0;
    waiter.status = 0;
    waiter.word = HORIZON_FAST_WAITING;
    horizon_fast_lock_take();
    /* Read under this lock: whoever sets them kicks the fast waiters after. */
    if (thread->thread.tid != tid || horizon_fast_thread_stopped( thread ) || horizon_fast_asyncs_ready() ||
        horizon_fast_quitting())
    {
        horizon_fast_count( &wine_nx_sync_fast_stats.to_server );
        horizon_fast_lock_drop();
        return 0;
    }
    for (i = 0; i < count; i++)
        if (!(waiter.links[i].object = horizon_fast_find( handles[i] )))
        {
            horizon_fast_count( &wine_nx_sync_fast_stats.missed );
            horizon_fast_lock_drop();
            return 0;
        }
    horizon_fast_count( &wine_nx_sync_fast_stats.waits );
    if ((*status = horizon_fast_try_locked( &waiter )) != HORIZON_STATUS_TIMEOUT || !timeout ||
        !(left = horizon_fast_time_left( timeout )))
    {
        horizon_fast_count( &wine_nx_sync_fast_stats.at_once );
        horizon_fast_lock_drop();
        return 1;
    }
    horizon_fast_queue_locked( &waiter );
    horizon_fast_lock_drop();
    horizon_fast_count( &wine_nx_sync_fast_stats.slept );
    for (;;)
    {
        if (__atomic_load_n( &waiter.word, __ATOMIC_ACQUIRE )) break;
        if (horizon_fast_quitting()) break;
        horizon_fast_futex_wait( &waiter.word, (left > HORIZON_FAST_SLICE ? HORIZON_FAST_SLICE : left) * 100 );
        if (__atomic_load_n( &waiter.word, __ATOMIC_ACQUIRE )) break;
        if (!(left = horizon_fast_time_left( timeout ))) break;
    }
    if (!(word = __atomic_load_n( &waiter.word, __ATOMIC_ACQUIRE )))
    {
        horizon_fast_lock_take();
        if (!(word = waiter.word)) horizon_fast_unqueue_locked( &waiter );
        horizon_fast_lock_drop();
    }
    switch (word)
    {
    case HORIZON_FAST_DONE:
        horizon_fast_count( &wine_nx_sync_fast_stats.woken );
        *status = waiter.status;
        return 1;
    case HORIZON_FAST_KICKED:
        return 0;
    default:
        if (horizon_fast_quitting()) return 0;
        horizon_fast_count( &wine_nx_sync_fast_stats.timed_out );
        *status = HORIZON_STATUS_TIMEOUT;
        return 1;
    }
}

/* horizon_server_sync_call's first try: 1 with the reply written when
 * answered here, 0 for the server's lock. */
static int horizon_fast_call( struct horizon_server_object *thread, unsigned int tid, const void *message,
                              const unsigned char *data, unsigned int data_size, void *reply )
{
    const struct horizon_server_request_header *header = message;
    union
    {
        struct horizon_server_reply_header header;
        struct horizon_select_reply select;
        struct horizon_event_op_reply event_op;
        struct horizon_query_event_reply query_event;
        struct horizon_release_mutex_reply release_mutex;
        struct horizon_query_mutex_reply query_mutex;
        struct horizon_release_semaphore_reply release_semaphore;
        struct horizon_query_semaphore_reply query_semaphore;
    } out;
    struct horizon_server_object *object;
    unsigned int status = HORIZON_STATUS_SUCCESS, size;

    memset( &out, 0, sizeof(out) );
    switch (header->req)
    {
    case HORIZON_REQ_SELECT:
    {
        const struct horizon_select_request *request = message;
        unsigned int handles[HORIZON_FAST_MAX_HANDLES], count;
        int op;

        if ((request->flags & HORIZON_SELECT_ALERTABLE) || request->prev_apc ||
            request->size < offsetof( struct horizon_select_wait_op, handles[1] ) ||
            data_size != HORIZON_APC_RESULT_SIZE + request->size)
            return 0;
        memcpy( &op, data + HORIZON_APC_RESULT_SIZE, sizeof(op) );
        if (op != HORIZON_SELECT_WAIT && op != HORIZON_SELECT_WAIT_ALL) return 0;
        count = (request->size - offsetof( struct horizon_select_wait_op, handles )) / sizeof(handles[0]);
        if (count > HORIZON_FAST_MAX_HANDLES) return 0;
        memcpy( handles, data + HORIZON_APC_RESULT_SIZE + offsetof( struct horizon_select_wait_op, handles ),
                count * sizeof(handles[0]) );
        if (!horizon_fast_select( thread, tid, handles, count, op == HORIZON_SELECT_WAIT_ALL, request->timeout,
                                  &status ))
            return 0;
        out.select.signaled = 1;
        size = sizeof(out.select);
        break;
    }
    case HORIZON_REQ_EVENT_OP:
    {
        const struct horizon_event_op_request *request = message;

        if (!horizon_fast_event_op( request->handle, request->op, tid, &out.event_op.state )) return 0;
        size = sizeof(out.event_op);
        break;
    }
    case HORIZON_REQ_RELEASE_SEMAPHORE:
    {
        const struct horizon_release_semaphore_request *request = message;

        if (!horizon_fast_release_semaphore( request->handle, request->count, tid,
                                             &out.release_semaphore.prev_count, &status ))
            return 0;
        size = sizeof(out.release_semaphore);
        break;
    }
    case HORIZON_REQ_RELEASE_MUTEX:
    {
        const struct horizon_release_mutex_request *request = message;

        if (!horizon_fast_release_mutex( request->handle, tid, &out.release_mutex.prev_count, &status )) return 0;
        size = sizeof(out.release_mutex);
        break;
    }
    case HORIZON_REQ_QUERY_EVENT:
    case HORIZON_REQ_QUERY_MUTEX:
    case HORIZON_REQ_QUERY_SEMAPHORE:
    {
        const struct horizon_query_event_request *request = message;
        int type = header->req == HORIZON_REQ_QUERY_EVENT ? HORIZON_SERVER_OBJECT_EVENT :
                   header->req == HORIZON_REQ_QUERY_MUTEX ? HORIZON_SERVER_OBJECT_MUTEX :
                                                            HORIZON_SERVER_OBJECT_SEMAPHORE;

        horizon_fast_lock_take();
        if (!(object = horizon_fast_object_locked( request->handle, type, 0 )))
        {
            horizon_fast_lock_drop();
            return 0;
        }
        switch (type)
        {
        case HORIZON_SERVER_OBJECT_EVENT:
            out.query_event.manual_reset = object->manual_reset;
            out.query_event.state = object->signaled;
            size = sizeof(out.query_event);
            break;
        case HORIZON_SERVER_OBJECT_MUTEX:
            out.query_mutex.count = object->mutex.count;
            out.query_mutex.owned = object->mutex.count && object->mutex.owner == tid;
            out.query_mutex.abandoned = object->mutex.abandoned;
            size = sizeof(out.query_mutex);
            break;
        default:
            out.query_semaphore.current = object->count;
            out.query_semaphore.max = object->max;
            size = sizeof(out.query_semaphore);
            break;
        }
        horizon_fast_lock_drop();
        break;
    }
    default:
        return 0;
    }
    if (header->req != HORIZON_REQ_SELECT) horizon_fast_count( &wine_nx_sync_fast_stats.ops );
    out.header.error = status;
    memset( reply, 0, HORIZON_SERVER_FIXED_MESSAGE_SIZE );
    memcpy( reply, &out, size );
    return 1;
}

#endif /* WINE_HORIZON_SYNC_FAST_H */
