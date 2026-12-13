/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * How often GetAsyncKeyState looks for events (dlls/win32u/input.c,
 * NtUserGetAsyncKeyState).
 *
 * Before reading a key, Wine's GetAsyncKeyState calls check_for_events. On
 * Horizon that is always a request to the server (set_queue_mask through the
 * thread's pipe, under the server's object lock): check_queue_masks skips it
 * only while the queue's access time is fresh, and the Horizon server keeps it
 * at 0 (horizon.c, struct horizon_queue_shm). The driver's input is not
 * behind it either: the server never sets QS_DRIVER, so pProcessEvents runs
 * from check_for_driver_events (message.c, 120 times a second), and the key
 * itself is read from the desktop's shared memory on every call. RE2 asks for
 * all 256 keys every frame, 15,600 requests a second, 85 % of every take of
 * the server's lock.
 *
 * So a thread looks for events at most once every ASYNC_KEY_POLL_MS: the first
 * call, then whenever that many milliseconds of the tick count have passed
 * since the last look. The tick count is 32 bits and wraps; the difference
 * is taken unsigned, so a look across the wrap waits as long as any other. */
#ifndef WINE_NX_ASYNC_KEY_POLL_H
#define WINE_NX_ASYNC_KEY_POLL_H

#define ASYNC_KEY_POLL_MS 8

struct async_key_poll
{
    unsigned int last;  /* the tick count of the last look */
    int looked;         /* whether the thread has looked at all */
};

/* 1 if the thread should look for events now (and that look is noted). */
static inline int async_key_poll_due( struct async_key_poll *poll, unsigned int now )
{
    if (poll->looked && now - poll->last < ASYNC_KEY_POLL_MS) return 0;
    poll->looked = 1;
    poll->last = now;
    return 1;
}

#endif
