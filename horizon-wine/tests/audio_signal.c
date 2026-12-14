/* The pump and the signal thread of the audout backend on real threads, with an
 * NtSetEvent that stands for a server whose object lock another thread holds:
 * every set takes slow_ms. check_audio_signal.py builds it, and its mutants. */
#include <assert.h>
#include <stdio.h>
#include <time.h>
#ifndef NX_AUDIO_SOURCE
#define NX_AUDIO_SOURCE "../source/audio_unix.c"
#endif
#include NX_AUDIO_SOURCE

#define EVENTS 32
static unsigned int slow_ms;
static volatile int sets[EVENTS], closed[EVENTS], in_set[EVENTS], after_close;

static UINT64 host_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ull + t.tv_nsec;
}
static void sleep_ns(UINT64 ns)
{
    struct timespec t = {ns / 1000000000ull, ns % 1000000000ull};
    while (nanosleep(&t, &t)) {}
}
u64 armGetSystemTick(void) { return host_ns(); }
u64 armTicksToNs(u64 ticks) { return ticks; }
void wine_nx_runtime_trace(const char *message) { (void)message; }
Result audoutInitialize(void) { return 0; }
void audoutExit(void) {}
Result audoutStartAudioOut(void) { return 0; }
Result audoutStopAudioOut(void) { return 0; }
Result audoutAppendAudioOutBuffer(AudioOutBuffer *b) { (void)b; return 0; }
Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer **b, u32 *count) { *b = NULL; *count = 0; return 0; }
void armDCacheFlush(void *p, size_t size) { (void)p; (void)size; }
Result svcSetThreadPriority(Handle h, u32 priority) { (void)h; (void)priority; return 0; }
void *memalign(size_t alignment, size_t size)
{ void *p = NULL; if (posix_memalign(&p, alignment, size)) return NULL; return p; }
NTSTATUS WINAPI NtAllocateVirtualMemory(HANDLE proc, void **p, ULONG_PTR bits, SIZE_T *size, ULONG type, ULONG prot)
{ (void)proc; (void)bits; (void)type; (void)prot; *p = calloc(1, *size); return *p ? 0 : STATUS_NO_MEMORY; }
NTSTATUS WINAPI NtFreeVirtualMemory(HANDLE proc, void **p, SIZE_T *size, ULONG type)
{ (void)proc; (void)size; (void)type; free(*p); *p = NULL; return 0; }
/* The server: an event set takes slow_ms; one set after its client closed it
 * (after nx_stop or nx_release_stream returned) is counted. */
NTSTATUS WINAPI NtSetEvent(HANDLE event, LONG *state)
{
    UINT_PTR i = (UINT_PTR)event;
    (void)state;
    assert(i < EVENTS);
    if (closed[i]) after_close++;
    in_set[i] = 1;
    if (slow_ms) sleep_ns(slow_ms * 1000000ull);
    sets[i]++;
    if (closed[i]) after_close++;
    in_set[i] = 0;
    return 0;
}
struct host_thread { pthread_t thread; void (*start)(void *); void *arg; };
static void *host_thread_main(void *param)
{
    struct host_thread *t = param;
    t->start(t->arg);
    return NULL;
}
NTSTATUS WINAPI PsCreateSystemThread(PHANDLE handle, ULONG access, POBJECT_ATTRIBUTES attrs,
                                    HANDLE process, PCLIENT_ID client, PRTL_THREAD_START_ROUTINE start, PVOID arg)
{
    struct host_thread *t = calloc(1, sizeof(*t));
    (void)access; (void)attrs; (void)process; (void)client;
    t->start = (void (*)(void *))start;
    t->arg = arg;
    if (pthread_create(&t->thread, NULL, host_thread_main, t)) { free(t); return STATUS_NO_MEMORY; }
    *handle = t;
    return 0;
}
NTSTATUS WINAPI NtWaitForSingleObject(HANDLE h, BOOLEAN alert, const LARGE_INTEGER *time)
{ (void)alert; (void)time; pthread_join(((struct host_thread *)h)->thread, NULL); return 0; }
NTSTATUS WINAPI NtClose(HANDLE h) { free(h); return 0; }
NTSTATUS WINAPI NtDelayExecution(BOOLEAN alert, const LARGE_INTEGER *time)
{ (void)alert; sleep_ns((UINT64)-time->QuadPart * 100); return 0; }
NTSTATUS WINAPI NtQueryPerformanceCounter(LARGE_INTEGER *n, LARGE_INTEGER *f)
{ n->QuadPart = 10000000; if (f) f->QuadPart = 10000000; return 0; }
void WINAPI RtlInitUnicodeString(PUNICODE_STRING string, PCWSTR source)
{ string->Buffer = (WCHAR *)source; string->Length = string->MaximumLength = 0; }
NTSTATUS WINAPI NtSetInformationThread(HANDLE thread, THREADINFOCLASS info, LPCVOID data, ULONG size)
{ (void)thread; (void)info; (void)data; (void)size; return 0; }

static stream_handle open_stream(UINT_PTR event)
{
    WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    stream_handle handle = 0;
    UINT32 channels = 0;
    struct create_stream_params create = {.flow = eRender, .share = AUDCLNT_SHAREMODE_SHARED,
        .flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK, .duration = 400000, .fmt = &fmt,
        .channel_count = &channels, .stream = &handle};
    struct set_event_handle_params set = {.event = (HANDLE)event};
    struct start_params start;
    nx_create_stream(&create); assert(create.result == S_OK);
    set.stream = start.stream = handle;
    nx_set_event_handle(&set); assert(set.result == S_OK);
    closed[event] = 0;
    nx_start(&start); assert(start.result == S_OK);
    return handle;
}
static void close_stream(stream_handle handle, UINT_PTR event)
{
    struct release_stream_params release = {.stream = handle};
    nx_release_stream(&release); assert(release.result == S_OK);
    closed[event] = 1;  /* what the client does next */
}

/* The longest a client waited for audio_lock over ms milliseconds. */
static UINT64 client_wait_max(unsigned int ms)
{
    UINT64 end = host_ns() + ms * 1000000ull, worst = 0;
    while (host_ns() < end)
    {
        UINT64 start = host_ns(), took;
        pthread_mutex_lock(&audio_lock);
        pthread_mutex_unlock(&audio_lock);
        took = host_ns() - start;
        if (took > worst) worst = took;
        sleep_ns(1000000);
    }
    return worst;
}

int main(int argc, char **argv)
{
    char line[400];
    stream_handle a, b, many[20];
    UINT64 waited;
    unsigned int i;
    struct test_connect_params connect = {0};
    (void)argc; (void)argv;

    nx_test_connect(&connect); assert(connect.priority == Priority_Preferred);

    /* 1. A server that answers in 80 ms: the pump keeps its 2 ms looks and a
     * client gets audio_lock at once; both streams' events are still set. */
    slow_ms = 80;
    a = open_stream(1);
    b = open_stream(2);
    assert(!strcmp(signal_mode, "thread"));
    memset(&audio_stats, 0, sizeof(audio_stats));
    memset(&audio_reported, 0, sizeof(audio_reported));
    waited = client_wait_max(600);
    pthread_mutex_lock(&audio_lock);
    printf("thread: tick_late_max=%llu us client_wait_max=%llu us sets=%d/%d merged=%u\n",
           (unsigned long long)audio_stats.tick_late_max_ns / 1000, (unsigned long long)waited / 1000,
           sets[1], sets[2], audio_stats.signals_merged);
    fflush(stdout);
    assert(audio_stats.tick_late_max_ns < 40000000);
    assert(audio_stats.signals_merged > 0);
    pthread_mutex_unlock(&audio_lock);
    assert(waited < 40000000);
    assert(sets[1] >= 3 && sets[2] >= 3);
    audio_stats.writes++;  /* so a line is made */
    wine_nx_audio_report(line, sizeof(line));
    printf("%s\n", line);
    assert(strstr(line, " signal=thread signals="));
    assert(strstr(line, " merged=") && !strstr(line, " merged=0 "));
    {
        const char *max = strstr(line, " signal_max_us="), *wait = strstr(line, " signal_wait_max_us=");
        assert(max && wait && atoi(max + 15) >= 70000 && atoi(wait + 20) >= 70000);
    }

    /* 2. Not one set after nx_release_stream or nx_stop returns: the client
     * closes its event then. Released while its event is being set. */
    while (!in_set[1]) sleep_ns(100000);
    close_stream(a, 1);
    while (!in_set[2]) sleep_ns(100000);
    {
        struct stop_params stop = {.stream = b};
        nx_stop(&stop); assert(stop.result == S_OK);
        closed[2] = 1;
    }
    sleep_ns(200000000);
    printf("after close: %d\n", after_close);
    assert(!after_close);
    closed[2] = 0;
    {
        struct start_params start = {.stream = b};
        nx_start(&start); assert(start.result == S_OK);
    }
    close_stream(b, 2);  /* the last: both threads end */
    assert(!signal_thread && !audio_thread);

    /* 3. More streams than a batch: every one is set. */
    slow_ms = 5;  /* a batch of 16 takes 80 ms: the pump asks again sixteen times meanwhile */
    memset((void *)sets, 0, sizeof(sets));
    for (i = 0; i < 20; i++) many[i] = open_stream(i + 3);
    sleep_ns(400000000);
    for (i = 0; i < 20; i++)
    {
        if (!sets[i + 3]) printf("stream %u never set\n", i);
        assert(sets[i + 3] > 0);
    }
    for (i = 0; i < 20; i++) close_stream(many[i], i + 3);
    assert(!after_close);

    /* 4. audio-signal-thread=0: the pump sets the events, as before, and stands
     * while the server answers. */
    setenv("WINE_NX_AUDIO_SIGNAL_THREAD", "0", 1);
    slow_ms = 80;
    memset((void *)sets, 0, sizeof(sets));
    a = open_stream(1);
    assert(!strcmp(signal_mode, "pump") && !signal_thread);
    memset(&audio_stats, 0, sizeof(audio_stats));
    memset(&audio_reported, 0, sizeof(audio_reported));
    waited = client_wait_max(400);
    pthread_mutex_lock(&audio_lock);
    printf("pump: tick_late_max=%llu us client_wait_max=%llu us sets=%d\n",
           (unsigned long long)audio_stats.tick_late_max_ns / 1000, (unsigned long long)waited / 1000, sets[1]);
    assert(audio_stats.tick_late_max_ns >= 70000000 && sets[1] > 0);
    audio_stats.writes++;
    pthread_mutex_unlock(&audio_lock);
    wine_nx_audio_report(line, sizeof(line));
    assert(strstr(line, " signal=pump signals="));
    close_stream(a, 1);
    printf("audio signal thread: all cases pass\n");
    return 0;
}
