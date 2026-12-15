"""Keep legacy wait-loop fixtures separate from the queued-wait stress tests."""
import re


def legacy_sync_support(source):
    types = []
    for name in ('horizon_sync_link', 'horizon_sync_waiter', 'horizon_select_signal_and_wait_op'):
        types.append(re.search(r'^struct ' + name + r'\n\{.*?\n\};', source, re.M | re.S).group())
    return '\n'.join(types) + r'''
/* Standard sync without targeted wakes: the shared condition variable. */
static int horizon_sync_targeted_wakes, horizon_fast_sync_enabled;
static void horizon_server_sync_lock(const struct horizon_server_connection *c) {
    assert(!c->direct_reply); pthread_mutex_lock(&horizon_server_objects_mutex);
}
static int horizon_sync_queue_locked(struct horizon_sync_waiter *w) { (void)w; assert(0); return 0; }
static void horizon_sync_unqueue_locked(struct horizon_sync_waiter *w) { assert(!w->queued); }
static void horizon_sync_sleep_locked(struct horizon_sync_waiter *w, long long t) {
    (void)w; (void)t; assert(0);
}
/* Fast waits are off (check_sync_fast.py): their lock and count do nothing. */
static void horizon_fast_lock_take(void) {}
static void horizon_fast_lock_drop(void) {}
static void horizon_fast_legacy_add(int n) { (void)n; }
'''
