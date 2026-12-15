/* Copyright 2026 Wine-NX contributors. LGPL-2.1-or-later.
 * Native audout backend behind the packaged winenxaudio.drv PE module.
 * Shared render clients mixed to stereo 48 kHz signed 16-bit PCM. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <pthread.h>
#include <switch.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "mmsystem.h"
#include "mmddk.h"
#include "wine/unixlib.h"
#include "../../dlls/mmdevapi/unixlib.h"

#define NX_RATE 48000
#define NX_CHUNK 480
/* Buffers held by audout at once: the cushion that covers scheduling delays,
 * NX_BUFFERS * NX_CHUNK frames (40 ms) between the mixer and silence. Two of
 * them (20 ms) broke up when a frame of the game overran its slice. */
#define NX_BUFFERS 4
/* The pump looks for played buffers every 2 ms and does its full round, events
 * and part chunks included, every 5 ms. A client that refills only when one
 * period is left (SDL's WASAPI backend) has the last queued buffer, 10 ms, to
 * answer in: seeing a played buffer up to 5 ms late and then holding its answer
 * until the next round took 5-10 ms of that, and the rest went to the client's
 * own mixing, so a slow mix broke the sound up. 1 ms would give one more
 * millisecond for twice the audout requests. */
#define NX_TICK_NS 2000000
#define NX_ROUND_NS 5000000
#define NX_MAX_CHANNELS 8
struct nx_audio_stream
{
    struct nx_audio_stream *next;
    BYTE *ring, *scratch;
    unsigned int capacity, held, submitted, read, locked;
    UINT64 played, written, converted;
    unsigned int frames[NX_BUFFERS];
    float volume[NX_MAX_CHANNELS], matrix[NX_MAX_CHANNELS][2];
    HANDLE event;
    DWORD flags;
    unsigned int source_rate, source_channels, source_bits, source_tag, source_frame_bytes;
    /* The last source frame of the last write, decoded: a rate other than
     * 48 kHz is resampled between it and the next (nx_release_render_buffer). */
    short last[NX_MAX_CHANNELS];
    /* Resampled linearly; off (audio-linear-resample=0), or at 48 kHz, the
     * nearest earlier source frame, as before. */
    BOOL linear;
    unsigned int scratch_bytes, ring_channels;
    UINT64 told_ns;  /* when a played buffer was signalled and not yet answered, for [AUDIO] */
    BOOL running, failed, direct_stereo;
    BOOL signal_wanted;  /* the pump asked the signal thread to set this stream's event */
};
/* [AUDIO]: whether a gap in playback was the pump's fault (frames waited in the
 * ring while audout ran dry) or the client's (nothing to play), and how close
 * clients come. Counted under audio_lock, reported every 10 s by the runtime. */
static struct nx_audio_stats
{
    unsigned int streams, writes, events, released, pump_late, app_late, answers, late_ticks;
    UINT64 written, answer_ns, answer_max_ns, margin_frames, margins, tick_late_max_ns;
    unsigned int margin_min_frames;
    /* Setting the clients' events: calls, asks folded into one not yet sent,
     * the longest batch of NtSetEvent calls and the longest wait from the
     * pump's ask to the event set (signal thread only). */
    unsigned int signals, signals_merged;
    UINT64 signal_max_ns, signal_wait_max_ns;
} audio_stats, audio_reported;
static BOOL output_dry, release_unsignalled;
static UINT64 nx_now_ns(void) { return armTicksToNs(armGetSystemTick()); }
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t audio_cond = PTHREAD_COND_INITIALIZER;
static struct nx_audio_stream *active;
static AudioOutBuffer output[NX_BUFFERS];
static unsigned int output_frames[NX_BUFFERS];
static HANDLE audio_thread;
static BOOL audio_quit, audio_closing, output_running;
static BOOL initialized;
/* The signal thread. NtSetEvent is a request to the program's server and waits
 * for the server's object lock (dlls/ntdll/unix/horizon.c), which another
 * thread can hold for tens of milliseconds: DmC's socket poller held it 54 and
 * 71 ms, and the pump, setting the events under audio_lock, missed its next
 * look, audout ran dry with frames waiting in the ring, and the clients
 * waiting for audio_lock stood too. So
 * the pump only marks the streams whose event is due and wakes this thread,
 * which sets them outside audio_lock. An event is a state, not a count: an ask
 * that comes while the last one is not yet sent is folded into it, as the set
 * it would make is the same. A stream is never signalled after nx_stop or
 * nx_release_stream returns: they wait for a batch being sent, as the client
 * may close its event right after. WINE_NX_AUDIO_SIGNAL_THREAD=0 (the game's
 * audio-signal-thread=0, runtime.c) sets the events from the pump, as before. */
#define NX_SIGNAL_BATCH 16
static pthread_cond_t signal_cond = PTHREAD_COND_INITIALIZER, signal_done_cond = PTHREAD_COND_INITIALIZER;
static HANDLE signal_thread;
static BOOL signal_pending, signal_busy, signal_quit;
static UINT64 signal_asked_ns;
/* Batches begun and ended, for nx_signal_wait_locked. */
static unsigned int signal_batches_begun, signal_batches_ended;
/* For [AUDIO]: "thread", "pump" (switched off) or "pump-no-thread". */
static const char *signal_mode = "pump";
static struct nx_audio_stream *nx_stream(stream_handle handle) { return (void *)(UINT_PTR)handle; }

extern void wine_nx_runtime_trace(const char *message) __attribute__((weak));
/* thread_profile.c: the calling thread writes to the device ([THREADS] ~audio). */
extern void wine_nx_thread_note_audio(void) __attribute__((weak));
static unsigned int nx_source_capacity(const struct nx_audio_stream *s);
static BOOL nx_linear_resample_wanted(void);

static NTSTATUS nx_not_implemented(void *args) { (void)args; return STATUS_NOT_IMPLEMENTED; }
static NTSTATUS nx_process_attach(void *args) { (void)args; return STATUS_SUCCESS; }
static NTSTATUS nx_test_connect(void *args)
{
    struct test_connect_params *p = args;
    pthread_mutex_lock(&audio_lock);
    if (!initialized && R_SUCCEEDED(audoutInitialize())) initialized = TRUE;
    p->priority = initialized ? Priority_Preferred : Priority_Unavailable;
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_endpoint_ids(void *args)
{
    struct get_endpoint_ids_params *p = args;
    static const WCHAR name[] = {'N','i','n','t','e','n','d','o',' ','S','w','i','t','c','h',0};
    static const char device[] = "audout";
    unsigned int size = sizeof(struct endpoint) + sizeof(name) + sizeof(device);
    p->num = p->flow == eRender ? 1 : 0;
    p->default_idx = 0;
    if (!p->num) { p->size = 0; p->result = S_OK; return STATUS_SUCCESS; }
    if (p->size < size) p->result = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    else
    {
        p->endpoints[0].name = sizeof(struct endpoint);
        p->endpoints[0].device = sizeof(struct endpoint) + sizeof(name);
        memcpy((BYTE *)p->endpoints + p->endpoints[0].name, name, sizeof(name));
        memcpy((BYTE *)p->endpoints + p->endpoints[0].device, device, sizeof(device));
        p->result = S_OK;
    }
    p->size = size;
    return STATUS_SUCCESS;
}
static const GUID nx_subtype_pcm = {1,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
static const GUID nx_subtype_float = {3,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
/* The sample coding: WAVE_FORMAT_PCM or WAVE_FORMAT_IEEE_FLOAT, looking through
 * WAVE_FORMAT_EXTENSIBLE to its subtype, or 0 for anything else. DirectSound
 * mixes in 32-bit float and asks for it as EXTENSIBLE. */
static unsigned int nx_format_tag(const WAVEFORMATEX *f)
{
    const WAVEFORMATEXTENSIBLE *e = (const WAVEFORMATEXTENSIBLE *)f;
    if (f->wFormatTag == WAVE_FORMAT_PCM || f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return f->wFormatTag;
    if (f->wFormatTag != WAVE_FORMAT_EXTENSIBLE || f->cbSize < 22) return 0;
    if (!memcmp(&e->SubFormat, &nx_subtype_pcm, sizeof(GUID))) return WAVE_FORMAT_PCM;
    if (!memcmp(&e->SubFormat, &nx_subtype_float, sizeof(GUID))) return WAVE_FORMAT_IEEE_FLOAT;
    return 0;
}
static DWORD nx_channel_mask(const WAVEFORMATEX *f)
{
    DWORD mask = 0;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
        mask = ((const WAVEFORMATEXTENSIBLE *)f)->dwChannelMask;
    if (!mask && f->nChannels <= 2)
        mask = f->nChannels == 1 ? SPEAKER_FRONT_CENTER : SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return mask;
}
static BOOL nx_format(const WAVEFORMATEX *f)
{
    unsigned int tag;
    DWORD mask;
    if (!f || !f->nSamplesPerSec || f->nChannels < 1 || f->nChannels > NX_MAX_CHANNELS) return FALSE;
    if (!(tag = nx_format_tag(f))) return FALSE;
    if (f->nChannels > 2 && f->wFormatTag != WAVE_FORMAT_EXTENSIBLE) return FALSE;
    mask = nx_channel_mask(f);
    if (!mask || (mask & ~0x3ffffu)) return FALSE;
    if (tag == WAVE_FORMAT_IEEE_FLOAT && f->wBitsPerSample != 32) return FALSE;
    return (f->wBitsPerSample == 8 || f->wBitsPerSample == 16 || f->wBitsPerSample == 24 || f->wBitsPerSample == 32) &&
        f->nBlockAlign == f->nChannels * (f->wBitsPerSample / 8) &&
        f->nAvgBytesPerSec == f->nSamplesPerSec * f->nBlockAlign;
}
static void nx_init_matrix(struct nx_audio_stream *s, DWORD mask)
{
    static const float speakers[][2] =
    {
        {1, 0}, {0, 1}, {.70710678f, .70710678f}, {.5f, .5f},
        {.70710678f, 0}, {0, .70710678f}, {.70710678f, 0}, {0, .70710678f},
        {.5f, .5f}, {.70710678f, 0}, {0, .70710678f}, {.5f, .5f},
        {.70710678f, 0}, {.5f, .5f}, {0, .70710678f},
        {.70710678f, 0}, {.5f, .5f}, {0, .70710678f}
    };
    unsigned int c = 0, bit;
    float left = 0, right = 0, scale;

    s->direct_stereo = (s->source_channels == 1 && mask == SPEAKER_FRONT_CENTER) ||
                      (s->source_channels == 2 && mask == (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT));
    for (bit = 0; bit < ARRAY_SIZE(speakers) && c < s->source_channels; bit++) if (mask & (1u << bit))
    {
        s->matrix[c][0] = speakers[bit][0];
        s->matrix[c][1] = speakers[bit][1];
        left += speakers[bit][0];
        right += speakers[bit][1];
        c++;
    }
    /* Reserve headroom for correlated channels without changing the balance. */
    scale = max(1.0f, max(left, right));
    for (c = 0; c < s->source_channels; c++)
    {
        s->matrix[c][0] /= scale;
        s->matrix[c][1] /= scale;
        s->volume[c] = 1.0f;
    }
}
static NTSTATUS nx_is_format_supported(void *args)
{
    struct is_format_supported_params *p = args;
    p->result = p->flow == eRender && nx_format(p->fmt_in) ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (p->share != AUDCLNT_SHAREMODE_SHARED) p->result = AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_mix_format(void *args)
{
    struct get_mix_format_params *p = args;
    memset(p->fmt, 0, sizeof(*p->fmt));
    p->fmt->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    p->fmt->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    p->fmt->Format.nChannels = 2;
    p->fmt->Format.nSamplesPerSec = NX_RATE;
    p->fmt->Format.nAvgBytesPerSec = NX_RATE * 8;
    p->fmt->Format.nBlockAlign = 8;
    p->fmt->Format.wBitsPerSample = 32;
    p->fmt->Samples.wValidBitsPerSample = 32;
    p->fmt->dwChannelMask = 0x3;  /* SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT */
    p->fmt->SubFormat = nx_subtype_float;
    p->result = p->flow == eRender ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_device_period(void *args)
{
    struct get_device_period_params *p = args;
    if (p->def_period) *p->def_period = 100000;
    if (p->min_period) *p->min_period = 100000;
    p->result = S_OK;
    return STATUS_SUCCESS;
}
static void nx_free(struct nx_audio_stream *s)
{
    SIZE_T size = 0;
    if (s->scratch) NtFreeVirtualMemory(GetCurrentProcess(), (void **)&s->scratch, &size, MEM_RELEASE);
    free(s->ring);
    free(s);
}
static NTSTATUS nx_create_stream(void *args)
{
    struct create_stream_params *p = args;
    struct nx_audio_stream *s;
    SIZE_T bytes;
    unsigned int i, buffer_frames = 0;
    p->result = AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (p->flow != eRender || !nx_format(p->fmt)) return STATUS_SUCCESS;
    p->result = AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED;
    if (p->share != AUDCLNT_SHAREMODE_SHARED) return STATUS_SUCCESS;
    p->result = E_INVALIDARG;
    if (p->flags & AUDCLNT_STREAMFLAGS_RATEADJUST) return STATUS_SUCCESS;
    if (p->duration < 0 || p->duration > 20000000) return STATUS_SUCCESS;
    pthread_mutex_lock(&audio_lock);
    while (audio_closing) pthread_cond_wait(&audio_cond, &audio_lock);
    p->result = AUDCLNT_E_DEVICE_INVALIDATED;
    if (!initialized) goto done;
    p->result = E_OUTOFMEMORY;
    if (!(s = calloc(1, sizeof(*s)))) goto done;
    s->capacity = (p->duration * NX_RATE + 9999999) / 10000000;
    if (s->capacity < 2 * NX_BUFFERS * NX_CHUNK) s->capacity = 2 * NX_BUFFERS * NX_CHUNK;
    s->source_rate = p->fmt->nSamplesPerSec;
    s->linear = s->source_rate != NX_RATE && nx_linear_resample_wanted();
    s->source_channels = p->fmt->nChannels;
    s->source_bits = p->fmt->wBitsPerSample;
    s->source_tag = nx_format_tag(p->fmt);
    s->source_frame_bytes = p->fmt->nBlockAlign;
    s->ring_channels = max(2, s->source_channels);
    nx_init_matrix(s, nx_channel_mask(p->fmt));
    /* In 64 bits: two seconds at 48 kHz is already 96000 * 48000, past 32. */
    s->scratch_bytes = ((UINT64)s->capacity * s->source_rate / NX_RATE + 2) * s->source_frame_bytes;
    s->ring = malloc(s->capacity * s->ring_channels * sizeof(short));
    bytes = s->scratch_bytes;
    /* Buffers exposed to a 32-bit client must reside below 4 GB. */
    if (!s->ring || NtAllocateVirtualMemory(GetCurrentProcess(), (void **)&s->scratch,
                                            0xffffffff00000000ULL, &bytes,
                                            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
    { nx_free(s); goto done; }
    for (i = 0; i < NX_BUFFERS; i++) if (!output[i].buffer)
    {
        output[i].buffer = memalign(0x1000, 0x1000);
        output[i].buffer_size = 0x1000;
        if (!output[i].buffer) { nx_free(s); goto done; }
    }
    s->flags = p->flags;
    s->next = active;
    active = s;
    *p->stream = (UINT_PTR)s;
    *p->channel_count = s->source_channels;
    p->result = S_OK;
    buffer_frames = nx_source_capacity(s);
    audio_stats.streams++;
done:
    pthread_mutex_unlock(&audio_lock);
    if (p->result == S_OK && wine_nx_runtime_trace)
    {
        char line[200];
        snprintf(line, sizeof(line), "[AUDIO] stream rate=%u ch=%u bits=%u %s event=%u buffer=%u period=%u%s",
                 p->fmt->nSamplesPerSec, p->fmt->nChannels, p->fmt->wBitsPerSample,
                 nx_format_tag(p->fmt) == WAVE_FORMAT_IEEE_FLOAT ? "float" : "pcm",
                 !!(p->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK),
                 buffer_frames,
                 (unsigned int)((UINT64)NX_CHUNK * p->fmt->nSamplesPerSec / NX_RATE),
                 p->fmt->nSamplesPerSec == NX_RATE ? "" :
                 nx_linear_resample_wanted() ? " resample=linear" : " resample=nearest (audio-linear-resample=0)");
        wine_nx_runtime_trace(line);
    }
    return STATUS_SUCCESS;
}
unsigned int wine_nx_audio_underruns;

static BOOL nx_any_running(void)
{
    struct nx_audio_stream *s;
    for (s = active; s; s = s->next) if (s->running) return TRUE;
    return FALSE;
}

static void nx_reopen_output(void)
{
    struct nx_audio_stream *s;
    if (output_running) audoutStopAudioOut();
    audoutExit();
    initialized = R_SUCCEEDED(audoutInitialize());
    output_running = FALSE;
    output_dry = release_unsignalled = FALSE;
    memset(output_frames, 0, sizeof(output_frames));
    for (s = active; s; s = s->next)
    {
        memset(s->frames, 0, sizeof(s->frames));
        s->submitted = 0;
        s->failed = !initialized;
    }
}

static short nx_sample(int value)
{
    if (value > 32767) return 32767;
    if (value < -32768) return -32768;
    return value;
}

static unsigned int nx_queued_frames(void)
{
    unsigned int i, frames = 0;
    for (i = 0; i < NX_BUFFERS; i++) frames += output_frames[i];
    return frames;
}

static void nx_fail_all(void)
{
    struct nx_audio_stream *s;
    for (s = active; s; s = s->next) s->failed = TRUE;
}

/* Takes back what audout has played. A dry queue while a stream plays is a gap:
 * the pump's when frames were waiting in the ring, the client's when not. */
static BOOL nx_reap(void)
{
    AudioOutBuffer *released;
    struct nx_audio_stream *s;
    u32 count;
    unsigned int i, frames;
    BOOL any = FALSE;
    if (R_FAILED(audoutGetReleasedAudioOutBuffer(&released, &count))) { nx_fail_all(); return FALSE; }
    while (count && released)
    {
        for (i = 0; i < NX_BUFFERS; i++) if (released == &output[i])
        {
            output_frames[i] = 0;
            for (s = active; s; s = s->next) if (s->frames[i])
            {
                frames = s->frames[i];
                s->held -= frames;
                s->submitted -= frames;
                s->played += frames;
                s->read = (s->read + frames) % s->capacity;
                s->frames[i] = 0;
            }
            any = TRUE;
            audio_stats.released++;
            break;
        }
        if (R_FAILED(audoutGetReleasedAudioOutBuffer(&released, &count))) { nx_fail_all(); return any; }
    }
    if (any) release_unsignalled = TRUE;
    if (output_running && !output_dry && !nx_queued_frames())
    {
        BOOL playing = FALSE, waiting = FALSE;
        for (s = active; s; s = s->next) if (s->running && s->played)
        {
            playing = TRUE;
            if (s->held > s->submitted) waiting = TRUE;
        }
        if (playing)
        {
            output_dry = TRUE;
            if (waiting) audio_stats.pump_late++;
            else audio_stats.app_late++;
            __atomic_store_n(&wine_nx_audio_underruns, audio_stats.pump_late + audio_stats.app_late,
                             __ATOMIC_RELAXED);
        }
    }
    return any;
}

/* Mixes the streams' pending frames into free audout buffers. Between the 5 ms
 * rounds (round = FALSE) only whole chunks go out, and only when every running
 * stream has one: a part chunk or a stream left out would play as a gap. */
static void nx_fill(BOOL round)
{
    struct nx_audio_stream *s;
    unsigned int i, j, frames, pending;
    BOOL short_stream;
    int mix[NX_CHUNK * 2];
    for (i = 0; i < NX_BUFFERS; i++) if (!output_frames[i])
    {
        frames = 0;
        short_stream = FALSE;
        for (s = active; s; s = s->next) if (s->running)
        {
            pending = s->held - s->submitted;
            if (pending > frames) frames = pending;
            if (pending < NX_CHUNK) short_stream = TRUE;
        }
        if (!frames) break;
        if (!round && short_stream) break;
        if (frames > NX_CHUNK) frames = NX_CHUNK;
        memset(mix, 0, frames * 2 * sizeof(mix[0]));
        for (s = active; s; s = s->next) if (s->running)
        {
            pending = s->held - s->submitted;
            if (pending > frames) pending = frames;
            s->frames[i] = pending;
            for (j = 0; j < pending; j++)
            {
                const short *src = (const short *)s->ring +
                    ((s->read + s->submitted + j) % s->capacity) * s->ring_channels;
                if (s->direct_stereo)
                {
                    mix[j * 2] += src[0] * s->volume[0];
                    mix[j * 2 + 1] += src[1] * s->volume[s->source_channels > 1];
                }
                else
                {
                    float left = 0, right = 0;
                    for (unsigned int c = 0; c < s->source_channels; c++)
                    {
                        float sample = src[c] * s->volume[c];
                        left += sample * s->matrix[c][0];
                        right += sample * s->matrix[c][1];
                    }
                    mix[j * 2] += (int)left;
                    mix[j * 2 + 1] += (int)right;
                }
            }
        }
        for (j = 0; j < frames * 2; j++) ((short *)output[i].buffer)[j] = nx_sample(mix[j]);
        output[i].data_size = frames * 4;
        armDCacheFlush(output[i].buffer, output[i].data_size);
        if (R_FAILED(audoutAppendAudioOutBuffer(&output[i])))
        {
            for (s = active; s; s = s->next) s->frames[i] = 0;
            nx_fail_all();
            return;
        }
        output_frames[i] = frames;
        output_dry = FALSE;
        for (s = active; s; s = s->next) s->submitted += s->frames[i];
    }
}

static void nx_pump(void)
{
    nx_reap();
    nx_fill(TRUE);
}

/* audio-linear-resample=0 in settings.json or the game's settings
 * (runtime.c): another rate than 48 kHz picked to the nearest earlier frame,
 * as before. */
static BOOL nx_linear_resample_wanted(void)
{
    const char *value = getenv("WINE_NX_AUDIO_LINEAR_RESAMPLE");
    return !value || value[0] != '0';
}

static BOOL nx_signal_thread_wanted(void)
{
    const char *value = getenv("WINE_NX_AUDIO_SIGNAL_THREAD");
    return !value || strcmp(value, "0");
}

static void nx_note_signal(UINT64 took_ns)
{
    audio_stats.signals++;
    if (took_ns > audio_stats.signal_max_ns) audio_stats.signal_max_ns = took_ns;
}

/* A stream's event is due, audio_lock held: asked of the signal thread, or set
 * here when there is none (switched off, or it could not be made). */
static void nx_signal(struct nx_audio_stream *s, UINT64 now_ns)
{
    UINT64 start;
    if (signal_thread && !signal_quit)
    {
        if (s->signal_wanted) audio_stats.signals_merged++;
        s->signal_wanted = TRUE;
        if (!signal_pending)
        {
            signal_pending = TRUE;
            signal_asked_ns = now_ns;
        }
        return;
    }
    start = nx_now_ns();
    NtSetEvent(s->event, NULL);
    nx_note_signal(nx_now_ns() - start);
}

/* One batch of the signal thread, audio_lock held and dropped while the events
 * are set: every stream asked for, as the pump asks again for the ones it set
 * while a slow batch goes, and a batch of a fixed size would take the same
 * first streams of the list each time. Streams stopped since the ask are left
 * out. Only without memory for the list does the rest wait for the next. */
static HANDLE *signal_events;
static unsigned int signal_capacity;

static void nx_signal_batch_locked(void)
{
    HANDLE fallback[NX_SIGNAL_BATCH], *events = fallback;
    UINT64 asked = signal_asked_ns, done, took_max = 0;
    struct nx_audio_stream *s;
    unsigned int count = 0, wanted = 0, capacity = NX_SIGNAL_BATCH, i;

    for (s = active; s; s = s->next) if (s->signal_wanted) wanted++;
    if (wanted > NX_SIGNAL_BATCH && wanted > signal_capacity)
    {
        HANDLE *grown = realloc(signal_events, wanted * sizeof(*grown));
        if (grown)
        {
            signal_events = grown;
            signal_capacity = wanted;
        }
    }
    if (signal_capacity > NX_SIGNAL_BATCH)
    {
        events = signal_events;
        capacity = signal_capacity;
    }
    signal_pending = FALSE;
    for (s = active; s; s = s->next) if (s->signal_wanted)
    {
        if (count == capacity) { signal_pending = TRUE; break; }
        s->signal_wanted = FALSE;
        if (s->running && s->event) events[count++] = s->event;
    }
    if (!count) return;
    signal_busy = TRUE;
    signal_batches_begun++;
    pthread_mutex_unlock(&audio_lock);
    for (i = 0; i < count; i++)
    {
        UINT64 start = nx_now_ns(), took;
        NtSetEvent(events[i], NULL);
        took = nx_now_ns() - start;
        if (took > took_max) took_max = took;
    }
    done = nx_now_ns();
    pthread_mutex_lock(&audio_lock);
    signal_busy = FALSE;
    signal_batches_ended = signal_batches_begun;
    audio_stats.signals += count;
    if (took_max > audio_stats.signal_max_ns) audio_stats.signal_max_ns = took_max;
    if (done > asked && done - asked > audio_stats.signal_wait_max_ns) audio_stats.signal_wait_max_ns = done - asked;
    pthread_cond_broadcast(&signal_done_cond);
}

/* No event of a stream is set after this returns, audio_lock held and the
 * stream already out of the list or stopped: only the batch being sent can
 * hold its event. That one, not the next: the signal thread may begin another
 * before this thread gets the lock back, and waiting for it to be idle could
 * wait for good. */
static void nx_signal_wait_locked(void)
{
    unsigned int batch = signal_batches_begun;
    if (!signal_busy) return;
    while ((int)(signal_batches_ended - batch) < 0) pthread_cond_wait(&signal_done_cond, &audio_lock);
}

static void nx_signal_loop(void *args)
{
    (void)args;
    /* The pump's priority: an event set late is a client woken late. */
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x38);
    pthread_mutex_lock(&audio_lock);
    for (;;)
    {
        while (!signal_pending && !signal_quit) pthread_cond_wait(&signal_cond, &audio_lock);
        if (signal_quit) break;
        nx_signal_batch_locked();
    }
    pthread_mutex_unlock(&audio_lock);
}

/* One look of the pump at now_ns, audio_lock held; returns when to look next.
 * Every round signals the clients as before; a played buffer seen between
 * rounds signals them at once, so the time to answer starts when it is played. */
static UINT64 nx_timer_step(UINT64 now_ns)
{
    static UINT64 next_round;
    struct nx_audio_stream *s;
    BOOL round = !next_round || now_ns >= next_round;
    if (round)
    {
        next_round = next_round && next_round + NX_ROUND_NS > now_ns ? next_round + NX_ROUND_NS : now_ns + NX_ROUND_NS;
    }
    if (output_running)
    {
        if (round || nx_queued_frames()) nx_reap();
        nx_fill(round);
        if (round || release_unsignalled)
        {
            for (s = active; s; s = s->next) if (s->running && s->event)
            {
                if (release_unsignalled && !s->told_ns) s->told_ns = now_ns;
                nx_signal(s, now_ns);
                audio_stats.events++;
            }
            release_unsignalled = FALSE;
            if (signal_pending) pthread_cond_signal(&signal_cond);
        }
    }
    return now_ns + NX_TICK_NS < next_round ? now_ns + NX_TICK_NS : next_round;
}

static void nx_note_tick(UINT64 late_ns)
{
    if (late_ns > audio_stats.tick_late_max_ns) audio_stats.tick_late_max_ns = late_ns;
    if (late_ns > 1000000) audio_stats.late_ticks++;
}

static void nx_timer_loop(void *args)
{
    LARGE_INTEGER delay;
    UINT64 wake = 0, now, late = 0;

    (void)args;
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x38);
    for (;;)
    {
        pthread_mutex_lock(&audio_lock);
        if (audio_quit) { pthread_mutex_unlock(&audio_lock); break; }
        if (output_running) nx_note_tick(late);
        now = nx_now_ns();
        wake = nx_timer_step(now);
        pthread_mutex_unlock(&audio_lock);
        now = nx_now_ns();
        /* At least 0.25 ms, so a late round cannot turn into a spin. */
        delay.QuadPart = -(LONGLONG)((wake > now + 250000 ? wake - now : 250000) / 100);
        NtDelayExecution(FALSE, &delay);
        now = nx_now_ns();
        late = now > wake ? now - wake : 0;
    }
}
/* The [AUDIO] line since the last call, or an empty string when no stream wrote
 * and none ran dry. Called by the runtime every 10 s, never by the pump. */
void wine_nx_audio_report(char *buffer, size_t size)
{
    struct nx_audio_stats now, last;
    unsigned int gaps, margins;
    const char *mode;
    pthread_mutex_lock(&audio_lock);
    now = audio_stats;
    last = audio_reported;
    audio_reported = audio_stats;
    audio_stats.answer_max_ns = audio_stats.tick_late_max_ns = 0;
    audio_stats.signal_max_ns = audio_stats.signal_wait_max_ns = 0;
    audio_stats.margin_min_frames = 0;
    audio_stats.margins = audio_stats.margin_frames = 0;
    audio_reported.margins = audio_reported.margin_frames = 0;
    mode = signal_mode;
    pthread_mutex_unlock(&audio_lock);
    if (size) buffer[0] = 0;
    gaps = (now.pump_late - last.pump_late) + (now.app_late - last.app_late);
    if (!size || (now.writes == last.writes && !gaps)) return;
    margins = (unsigned int)now.margins;
    snprintf(buffer, size, "[AUDIO] 10s: streams=%u writes=%u frames=%llu events=%u released=%u gaps=%u "
             "pump_late=%u app_late=%u margin_min_ms=%.1f margin_avg_ms=%.1f answers=%u answer_avg_us=%llu "
             "answer_max_us=%llu tick_late_max_us=%llu late_ticks=%u "
             "signal=%s signals=%u merged=%u signal_max_us=%llu signal_wait_max_us=%llu",
             now.streams, now.writes - last.writes, (unsigned long long)(now.written - last.written),
             now.events - last.events, now.released - last.released, gaps,
             now.pump_late - last.pump_late, now.app_late - last.app_late,
             margins ? now.margin_min_frames * 1000.0 / NX_RATE : 0.0,
             margins ? now.margin_frames * 1000.0 / NX_RATE / margins : 0.0,
             now.answers - last.answers,
             now.answers > last.answers ?
                 (unsigned long long)((now.answer_ns - last.answer_ns) / (now.answers - last.answers) / 1000) : 0,
             (unsigned long long)(now.answer_max_ns / 1000), (unsigned long long)(now.tick_late_max_ns / 1000),
             now.late_ticks - last.late_ticks,
             mode, now.signals - last.signals, now.signals_merged - last.signals_merged,
             (unsigned long long)(now.signal_max_ns / 1000), (unsigned long long)(now.signal_wait_max_ns / 1000));
}

static NTSTATUS nx_release_stream(void *args)
{
    struct release_stream_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    struct nx_audio_stream **cursor;
    HANDLE thread = NULL, signaller = NULL;
    unsigned int i;
    BOOL last;
    pthread_mutex_lock(&audio_lock);
    for (cursor = &active; *cursor && *cursor != s; cursor = &(*cursor)->next) {}
    if (*cursor == s) *cursor = s->next;
    s->running = FALSE;
    s->signal_wanted = FALSE;
    /* The client may close its event once this returns. */
    nx_signal_wait_locked();
    last = !active;
    if (last)
    {
        audio_closing = audio_quit = TRUE;
        thread = audio_thread;
        signal_quit = TRUE;
        signaller = signal_thread;
        pthread_cond_broadcast(&signal_cond);
    }
    else
    {
        if (!nx_any_running() && output_running) nx_reopen_output();
        nx_free(s);
    }
    pthread_mutex_unlock(&audio_lock);
    if (!last) { p->result = S_OK; return STATUS_SUCCESS; }
    if (thread) { NtWaitForSingleObject(thread, FALSE, NULL); NtClose(thread); }
    if (signaller) { NtWaitForSingleObject(signaller, FALSE, NULL); NtClose(signaller); }
    pthread_mutex_lock(&audio_lock);
    signal_thread = NULL;
    signal_quit = signal_pending = FALSE;
    nx_reopen_output();
    for (i = 0; i < NX_BUFFERS; i++) { free(output[i].buffer); memset(&output[i], 0, sizeof(output[i])); }
    nx_free(s);
    audio_thread = NULL;
    audio_quit = audio_closing = FALSE;
    pthread_cond_broadcast(&audio_cond);
    pthread_mutex_unlock(&audio_lock);
    p->result = S_OK;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_start(void *args)
{
    static const WCHAR name[] = {'a','u','d','o','u','t',0};
    static const WCHAR signal_name[] = {'a','u','d','o','u','t','-','s','i','g','n','a','l',0};
    struct start_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    if (s->running) p->result = AUDCLNT_E_NOT_STOPPED;
    else if (s->failed || !initialized) p->result = AUDCLNT_E_DEVICE_INVALIDATED;
    else if ((s->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && !s->event) p->result = AUDCLNT_E_EVENTHANDLE_NOT_SET;
    else
    {
        if (!audio_thread && create_unix_thread(&audio_thread, name, nx_timer_loop, NULL))
        {
            p->result = AUDCLNT_E_DEVICE_INVALIDATED;
            pthread_mutex_unlock(&audio_lock);
            return STATUS_SUCCESS;
        }
        if (!signal_thread)
        {
            /* Without it the pump sets the events itself, as before. */
            if (!nx_signal_thread_wanted()) signal_mode = "pump";
            else if (create_unix_thread(&signal_thread, signal_name, nx_signal_loop, NULL))
            {
                signal_thread = NULL;
                signal_mode = "pump-no-thread";
            }
            else signal_mode = "thread";
        }
        s->running = TRUE;
        nx_pump();
        if (!output_running)
        {
            if (!s->failed && R_SUCCEEDED(audoutStartAudioOut())) output_running = TRUE;
            else s->failed = TRUE;
        }
        p->result = s->failed ? AUDCLNT_E_DEVICE_INVALIDATED : S_OK;
        if (FAILED(p->result)) s->running = FALSE;
    }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_stop(void *args)
{
    struct stop_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    p->result = s->running ? S_OK : S_FALSE;
    s->running = FALSE;
    s->signal_wanted = FALSE;
    nx_signal_wait_locked();
    if (!nx_any_running() && output_running) nx_reopen_output();
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_reset(void *args)
{
    struct reset_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    p->result = AUDCLNT_E_NOT_STOPPED;
    if (!s->running)
    {
        if (s->locked) p->result = AUDCLNT_E_BUFFER_OPERATION_PENDING;
        else
        {
            s->read = s->held = s->submitted = 0;
            s->told_ns = 0;
            memset(s->frames, 0, sizeof(s->frames));
            s->played = s->written = s->converted = 0;
            memset(s->last, 0, sizeof(s->last));
            p->result = initialized ? S_OK : AUDCLNT_E_DEVICE_INVALIDATED;
        }
    }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static unsigned int nx_source_capacity(const struct nx_audio_stream *s)
{
    return (UINT64)(s->capacity - 1) * s->source_rate / NX_RATE;
}
static UINT64 nx_converted_frames(const struct nx_audio_stream *s, UINT64 written)
{
    return (written * NX_RATE + s->source_rate - 1) / s->source_rate;
}
static UINT64 nx_played_source_frames(const struct nx_audio_stream *s)
{
    UINT64 played = (s->played * s->source_rate + NX_RATE - 1) / NX_RATE;
    return played < s->written ? played : s->written;
}
static unsigned int nx_source_padding(const struct nx_audio_stream *s)
{
    unsigned int padding = ((UINT64)s->held * s->source_rate + NX_RATE - 1) / NX_RATE;
    unsigned int capacity = nx_source_capacity(s);
    return padding < capacity ? padding : capacity;
}
static unsigned int nx_source_free(const struct nx_audio_stream *s)
{
    unsigned int capacity = nx_source_capacity(s), padding = nx_source_padding(s);
    return padding < capacity ? capacity - padding : 0;
}
static NTSTATUS nx_get_render_buffer(void *args)
{
    struct get_render_buffer_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    if (s->locked) p->result = AUDCLNT_E_OUT_OF_ORDER;
    else if (s->failed) p->result = AUDCLNT_E_DEVICE_INVALIDATED;
    else if (p->frames > nx_source_free(s)) p->result = AUDCLNT_E_BUFFER_TOO_LARGE;
    else { s->locked = p->frames; *p->data = p->frames ? s->scratch : NULL; p->result = S_OK; }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
/* One sample of a source frame, as 16 bits. */
static int nx_source_sample(const struct nx_audio_stream *s, const BYTE *src, unsigned int c)
{
    if (s->source_tag == WAVE_FORMAT_IEEE_FLOAT)
    {
        float value; memcpy(&value, src + c * (s->source_bits / 8), sizeof(value));
        if (value != value) value = 0;
        if (value > 1.0f) value = 1.0f;
        if (value < -1.0f) value = -1.0f;
        return (int)(value * 32767.0f);
    }
    if (s->source_bits == 8) return ((int)src[c] - 128) * 256;
    if (s->source_bits == 16) { short value; memcpy(&value, src + c * 2, 2); return value; }
    if (s->source_bits == 24) return (short)(src[c*3+1] | (src[c*3+2] << 8));
    { int value; memcpy(&value, src + c * 4, 4); return value >> 16; }
}
static NTSTATUS nx_release_render_buffer(void *args)
{
    struct release_render_buffer_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    unsigned int i;
    pthread_mutex_lock(&audio_lock);
    if (p->flags & ~AUDCLNT_BUFFERFLAGS_SILENT) p->result = E_INVALIDARG;
    else if (p->written_frames && !s->locked) p->result = AUDCLNT_E_OUT_OF_ORDER;
    else if (p->written_frames > s->locked) p->result = AUDCLNT_E_INVALID_SIZE;
    else
    {
        UINT64 converted = nx_converted_frames(s, s->written + p->written_frames);
        unsigned int out_frames = converted - s->converted;
        /* What audout still had when the client answered: its margin. The
         * buffer playing counts whole, so this is at most a chunk high. */
        if (output_running && s->running && p->written_frames)
        {
            unsigned int queued;
            UINT64 now = nx_now_ns();
            nx_reap();
            queued = nx_queued_frames();
            if (!audio_stats.margins || queued < audio_stats.margin_min_frames) audio_stats.margin_min_frames = queued;
            audio_stats.margin_frames += queued;
            audio_stats.margins++;
            if (s->told_ns)
            {
                UINT64 answer = now > s->told_ns ? now - s->told_ns : 0;
                audio_stats.answer_ns += answer;
                audio_stats.answers++;
                if (answer > audio_stats.answer_max_ns) audio_stats.answer_max_ns = answer;
                s->told_ns = 0;
            }
        }
        if (out_frames > s->capacity - s->held)
        {
            s->locked = 0;
            p->result = AUDCLNT_E_BUFFER_TOO_LARGE;
            goto release_done;
        }
        /* Another rate than 48 kHz: linear between the source frame before
         * the output frame's place and the one at it -- a frame late, so the
         * next write's first frame is never needed -- the one before the
         * first written kept from the last write. 44.1 kHz picked to the
         * nearest earlier frame repeated one frame in twelve: distortion
         * on high tones, and still does with
         * audio-linear-resample=0. 48 kHz is copied as it was. */
        for (i = 0; i < out_frames; i++)
        {
            short *dst = (short *)s->ring + ((s->read + s->held + i) % s->capacity) * s->ring_channels;
            UINT64 place = (s->converted + i) * s->source_rate;
            unsigned int src_frame = place / NX_RATE - s->written, frac = place % NX_RATE;
            const BYTE *src = s->scratch + src_frame * s->source_frame_bytes;
            unsigned int c;
            if (!(p->flags & AUDCLNT_BUFFERFLAGS_SILENT))
            {
                for (c = 0; c < s->source_channels; c++)
                {
                    int sample = nx_source_sample(s, src, c);
                    if (s->linear)
                    {
                        int before = src_frame ? nx_source_sample(s, src - s->source_frame_bytes, c) : s->last[c];
                        sample = before + (int)((INT64)(sample - before) * frac / NX_RATE);
                    }
                    dst[c] = sample;
                }
                if (s->source_channels == 1) dst[1] = dst[0];
            }
            else memset(dst, 0, s->ring_channels * sizeof(*dst));
        }
        if (p->written_frames)
        {
            unsigned int c;
            const BYTE *src = s->scratch + (p->written_frames - 1) * s->source_frame_bytes;
            for (c = 0; c < s->source_channels; c++)
                s->last[c] = p->flags & AUDCLNT_BUFFERFLAGS_SILENT ? 0 : nx_source_sample(s, src, c);
        }
        s->held += out_frames;
        s->written += p->written_frames;
        s->converted = converted;
        s->locked = 0;
        p->result = S_OK;
        if (p->written_frames)
        {
            if (wine_nx_thread_note_audio) wine_nx_thread_note_audio();
            audio_stats.writes++;
            audio_stats.written += p->written_frames;
        }
        if (output_running && s->running && out_frames) nx_fill(FALSE);  /* hand over at once */
    }
release_done:
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
#define NX_QUERY(name, member, value) \
static NTSTATUS nx_##name(void *args) { struct name##_params *p = args; \
struct nx_audio_stream *s = nx_stream(p->stream); (void)s; pthread_mutex_lock(&audio_lock); \
*p->member = (value); p->result = S_OK; pthread_mutex_unlock(&audio_lock); return STATUS_SUCCESS; }
NX_QUERY(get_buffer_size, frames, nx_source_capacity(s))
NX_QUERY(get_latency, latency, (REFERENCE_TIME)NX_BUFFERS * NX_CHUNK * 10000000 / NX_RATE)
NX_QUERY(get_current_padding, padding, nx_source_padding(s))
NX_QUERY(get_next_packet_size, frames, 0)
NX_QUERY(get_frequency, freq, s->source_rate)
static NTSTATUS nx_get_position(void *args)
{
    struct get_position_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    LARGE_INTEGER now;
    if (p->device) { p->result = E_NOTIMPL; return STATUS_SUCCESS; }
    pthread_mutex_lock(&audio_lock);
    *p->pos = nx_played_source_frames(s);
    NtQueryPerformanceCounter(&now, NULL);
    if (p->qpctime) *p->qpctime = now.QuadPart;
    p->result = S_OK;
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_set_volumes(void *args)
{
    struct set_volumes_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    unsigned int i;
    pthread_mutex_lock(&audio_lock);
    for (i = 0; i < s->source_channels; i++)
    {
        float v = p->master_volume * p->volumes[i] * p->session_volumes[i];
        s->volume[i] = v >= 0 && v <= 1 ? v : 0;
    }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_set_event_handle(void *args)
{
    struct set_event_handle_params *p = args;
    struct nx_audio_stream *s = nx_stream(p->stream);
    pthread_mutex_lock(&audio_lock);
    if (!(s->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK)) p->result = AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED;
    else if (s->event) p->result = HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    else { s->event = p->event; p->result = S_OK; }
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_is_started(void *args)
{
    struct is_started_params *p = args;
    pthread_mutex_lock(&audio_lock);
    p->result = nx_stream(p->stream)->running ? S_OK : S_FALSE;
    pthread_mutex_unlock(&audio_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_get_prop_value(void *args)
{ ((struct get_prop_value_params *)args)->result = E_NOTIMPL; return STATUS_SUCCESS; }
static NTSTATUS nx_get_capture_buffer(void *args)
{ ((struct get_capture_buffer_params *)args)->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }
static NTSTATUS nx_release_capture_buffer(void *args)
{ ((struct release_capture_buffer_params *)args)->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }

static NTSTATUS nx_midi_get_driver(void *args) { *(WCHAR *)args = 0; return STATUS_SUCCESS; }
static NTSTATUS nx_midi_init(void *args)
{
    struct midi_init_params *p = args;
    *p->err = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_midi_release(void *args) { (void)args; return STATUS_SUCCESS; }
static void nx_midi_message_result(UINT msg, UINT *err, struct notify_context *notify, UINT get_num_devs)
{
    *err = msg == get_num_devs ? 0 : MMSYSERR_BADDEVICEID;
    if (notify) notify->send_notify = FALSE;
}
static NTSTATUS nx_midi_out_message(void *args)
{
    struct midi_out_message_params *p = args;
    nx_midi_message_result(p->msg, p->err, p->notify, MODM_GETNUMDEVS);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_midi_in_message(void *args)
{
    struct midi_in_message_params *p = args;
    nx_midi_message_result(p->msg, p->err, p->notify, MIDM_GETNUMDEVS);
    return STATUS_SUCCESS;
}
static NTSTATUS nx_midi_wait(void *args)
{
    struct midi_notify_wait_params *p = args;
    *p->quit = TRUE;
    if (p->notify) p->notify->send_notify = FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_aux_message(void *args)
{
    struct aux_message_params *p = args;
    *p->err = p->msg == AUXDM_GETNUMDEVS || p->msg == DRVM_INIT || p->msg == DRVM_EXIT ?
              0 : MMSYSERR_BADDEVICEID;
    return STATUS_SUCCESS;
}

const unixlib_entry_t wine_nx_audio_unix_funcs[] =
{
    nx_process_attach, nx_not_implemented, nx_process_attach, nx_process_attach, nx_get_endpoint_ids,
    nx_create_stream, nx_release_stream, nx_start, nx_stop, nx_reset,
    nx_get_render_buffer, nx_release_render_buffer, nx_get_capture_buffer,
    nx_release_capture_buffer, nx_is_format_supported, nx_not_implemented,
    nx_get_mix_format, nx_get_device_period, nx_get_buffer_size, nx_get_latency,
    nx_get_current_padding, nx_get_next_packet_size, nx_get_frequency, nx_get_position,
    nx_set_volumes, nx_set_event_handle, nx_not_implemented, nx_test_connect, nx_is_started,
    nx_get_prop_value, nx_midi_get_driver, nx_midi_init, nx_midi_release,
    nx_midi_out_message, nx_midi_in_message, nx_midi_wait, nx_aux_message
};
C_ASSERT(ARRAY_SIZE(wine_nx_audio_unix_funcs) == funcs_count);
const unsigned int wine_nx_audio_unix_count = ARRAY_SIZE(wine_nx_audio_unix_funcs);

/* WoW64 thunks adapted from dlls/wineoss.drv/oss.c, LGPL-2.1-or-later,
 * Copyright 2021 Jacek Caban; 2021-2022 Huw Davies. */
typedef UINT PTR32;

static NTSTATUS nx_wow64_test_connect(void *args)
{
    struct
    {
        PTR32 name;
        enum driver_priority priority;
    } *params32 = args;
    struct test_connect_params params =
    {
        .name = ULongToPtr(params32->name),
    };
    nx_test_connect(&params);
    params32->priority = params.priority;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_endpoint_ids(void *args)
{
    struct
    {
        EDataFlow flow;
        PTR32 endpoints;
        unsigned int size;
        HRESULT result;
        unsigned int num;
        unsigned int default_idx;
    } *params32 = args;
    struct get_endpoint_ids_params params =
    {
        .flow = params32->flow,
        .endpoints = ULongToPtr(params32->endpoints),
        .size = params32->size
    };
    nx_get_endpoint_ids(&params);
    params32->size = params.size;
    params32->result = params.result;
    params32->num = params.num;
    params32->default_idx = params.default_idx;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_create_stream(void *args)
{
    struct
    {
        PTR32 name;
        PTR32 device;
        EDataFlow flow;
        AUDCLNT_SHAREMODE share;
        UINT flags;
        REFERENCE_TIME duration;
        REFERENCE_TIME period;
        PTR32 fmt;
        HRESULT result;
        PTR32 channel_count;
        PTR32 stream;
    } *params32 = args;
    struct create_stream_params params =
    {
        .name = ULongToPtr(params32->name),
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .share = params32->share,
        .flags = params32->flags,
        .duration = params32->duration,
        .period = params32->period,
        .fmt = ULongToPtr(params32->fmt),
        .channel_count = ULongToPtr(params32->channel_count),
        .stream = ULongToPtr(params32->stream)
    };
    nx_create_stream(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_release_stream(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
    } *params32 = args;
    struct release_stream_params params =
    {
        .stream = params32->stream,
    };
    nx_release_stream(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_render_buffer(void *args)
{
    struct
    {
        stream_handle stream;
        UINT32 frames;
        HRESULT result;
        PTR32 data;
    } *params32 = args;
    BYTE *data = NULL;
    struct get_render_buffer_params params =
    {
        .stream = params32->stream,
        .frames = params32->frames,
        .data = &data
    };
    nx_get_render_buffer(&params);
    params32->result = params.result;
    *(unsigned int *)ULongToPtr(params32->data) = PtrToUlong(data);
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_capture_buffer(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 data;
        PTR32 frames;
        PTR32 flags;
        PTR32 devpos;
        PTR32 qpcpos;
    } *params32 = args;
    BYTE *data = NULL;
    struct get_capture_buffer_params params =
    {
        .stream = params32->stream,
        .data = &data,
        .frames = ULongToPtr(params32->frames),
        .flags = ULongToPtr(params32->flags),
        .devpos = ULongToPtr(params32->devpos),
        .qpcpos = ULongToPtr(params32->qpcpos)
    };
    nx_get_capture_buffer(&params);
    params32->result = params.result;
    *(unsigned int *)ULongToPtr(params32->data) = PtrToUlong(data);
    return STATUS_SUCCESS;
};

static NTSTATUS nx_wow64_is_format_supported(void *args)
{
    struct
    {
        PTR32 device;
        EDataFlow flow;
        AUDCLNT_SHAREMODE share;
        PTR32 fmt_in;
        HRESULT result;
    } *params32 = args;
    struct is_format_supported_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .share = params32->share,
        .fmt_in = ULongToPtr(params32->fmt_in),
    };
    nx_is_format_supported(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_mix_format(void *args)
{
    struct
    {
        PTR32 device;
        EDataFlow flow;
        PTR32 fmt;
        HRESULT result;
    } *params32 = args;
    struct get_mix_format_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .fmt = ULongToPtr(params32->fmt)
    };
    nx_get_mix_format(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_device_period(void *args)
{
    struct
    {
        PTR32 device;
        EDataFlow flow;
        HRESULT result;
        PTR32 def_period;
        PTR32 min_period;
    } *params32 = args;
    struct get_device_period_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .def_period = ULongToPtr(params32->def_period),
        .min_period = ULongToPtr(params32->min_period),
    };
    nx_get_device_period(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_buffer_size(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 frames;
    } *params32 = args;
    struct get_buffer_size_params params =
    {
        .stream = params32->stream,
        .frames = ULongToPtr(params32->frames)
    };
    nx_get_buffer_size(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_latency(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 latency;
    } *params32 = args;
    struct get_latency_params params =
    {
        .stream = params32->stream,
        .latency = ULongToPtr(params32->latency)
    };
    nx_get_latency(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_current_padding(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 padding;
    } *params32 = args;
    struct get_current_padding_params params =
    {
        .stream = params32->stream,
        .padding = ULongToPtr(params32->padding)
    };
    nx_get_current_padding(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_next_packet_size(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 frames;
    } *params32 = args;
    struct get_next_packet_size_params params =
    {
        .stream = params32->stream,
        .frames = ULongToPtr(params32->frames)
    };
    nx_get_next_packet_size(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_frequency(void *args)
{
    struct
    {
        stream_handle stream;
        HRESULT result;
        PTR32 freq;
    } *params32 = args;
    struct get_frequency_params params =
    {
        .stream = params32->stream,
        .freq = ULongToPtr(params32->freq)
    };
    nx_get_frequency(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_position(void *args)
{
    struct
    {
        stream_handle stream;
        BOOL device;
        HRESULT result;
        PTR32 pos;
        PTR32 qpctime;
    } *params32 = args;
    struct get_position_params params =
    {
        .stream = params32->stream,
        .device = params32->device,
        .pos = ULongToPtr(params32->pos),
        .qpctime = ULongToPtr(params32->qpctime)
    };
    nx_get_position(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_set_volumes(void *args)
{
    struct
    {
        stream_handle stream;
        float master_volume;
        PTR32 volumes;
        PTR32 session_volumes;
    } *params32 = args;
    struct set_volumes_params params =
    {
        .stream = params32->stream,
        .master_volume = params32->master_volume,
        .volumes = ULongToPtr(params32->volumes),
        .session_volumes = ULongToPtr(params32->session_volumes),
    };
    return nx_set_volumes(&params);
}

static NTSTATUS nx_wow64_set_event_handle(void *args)
{
    struct
    {
        stream_handle stream;
        PTR32 event;
        HRESULT result;
    } *params32 = args;
    struct set_event_handle_params params =
    {
        .stream = params32->stream,
        .event = ULongToHandle(params32->event)
    };

    nx_set_event_handle(&params);
    params32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS nx_wow64_get_prop_value(void *args)
{
    struct propvariant32
    {
        WORD vt;
        WORD pad1, pad2, pad3;
        union
        {
            ULONG ulVal;
            PTR32 ptr;
            ULARGE_INTEGER uhVal;
        };
    } *value32;
    struct
    {
        PTR32 device;
        EDataFlow flow;
        PTR32 guid;
        PTR32 prop;
        HRESULT result;
        PTR32 value;
        PTR32 buffer; /* caller allocated buffer to hold value's strings */
        PTR32 buffer_size;
    } *params32 = args;
    PROPVARIANT value;
    struct get_prop_value_params params =
    {
        .device = ULongToPtr(params32->device),
        .flow = params32->flow,
        .guid = ULongToPtr(params32->guid),
        .prop = ULongToPtr(params32->prop),
        .value = &value,
        .buffer = ULongToPtr(params32->buffer),
        .buffer_size = ULongToPtr(params32->buffer_size)
    };
    nx_get_prop_value(&params);
    params32->result = params.result;
    if (SUCCEEDED(params.result))
    {
        value32 = UlongToPtr(params32->value);
        value32->vt = value.vt;
        switch (value.vt)
        {
        case VT_UI4:
            value32->ulVal = value.ulVal;
            break;
        case VT_LPWSTR:
            value32->ptr = params32->buffer;
            break;
        default:
            break;
        }
    }
    return STATUS_SUCCESS;
}

/* MIDI/aux enumeration must report zero devices, not leave output fields
 * untouched when winmm probes the selected driver. */
static NTSTATUS nx_wow64_midi_init(void *args)
{ *(UINT *)ULongToPtr(*(PTR32 *)args) = 0; return STATUS_SUCCESS; }
static NTSTATUS nx_wow64_midi_message(void *args)
{
    struct { UINT dev, msg; PTR32 user, p1, p2, err, notify; } *p = args;
    *(UINT *)ULongToPtr(p->err) = (p->msg == MODM_GETNUMDEVS || p->msg == MIDM_GETNUMDEVS) ? 0 : MMSYSERR_BADDEVICEID;
    if (p->notify) *(BOOL *)ULongToPtr(p->notify) = FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_wow64_midi_wait(void *args)
{
    struct { PTR32 quit, notify; } *p = args;
    *(BOOL *)ULongToPtr(p->quit) = TRUE;
    *(BOOL *)ULongToPtr(p->notify) = FALSE;
    return STATUS_SUCCESS;
}
static NTSTATUS nx_wow64_aux_message(void *args)
{
    struct { UINT dev, msg; PTR32 user, p1, p2, err; } *p = args;
    *(UINT *)ULongToPtr(p->err) = p->msg == AUXDM_GETNUMDEVS || p->msg == DRVM_INIT ||
        p->msg == DRVM_EXIT ? 0 : MMSYSERR_BADDEVICEID;
    return STATUS_SUCCESS;
}
const unixlib_entry_t wine_nx_audio_wow64_unix_funcs[] =
{
    nx_process_attach, nx_not_implemented, nx_process_attach, nx_process_attach, nx_wow64_get_endpoint_ids,
    nx_wow64_create_stream, nx_wow64_release_stream, nx_start, nx_stop, nx_reset,
    nx_wow64_get_render_buffer, nx_release_render_buffer, nx_wow64_get_capture_buffer,
    nx_release_capture_buffer, nx_wow64_is_format_supported, nx_not_implemented,
    nx_wow64_get_mix_format, nx_wow64_get_device_period, nx_wow64_get_buffer_size,
    nx_wow64_get_latency, nx_wow64_get_current_padding, nx_wow64_get_next_packet_size,
    nx_wow64_get_frequency, nx_wow64_get_position, nx_wow64_set_volumes,
    nx_wow64_set_event_handle, nx_not_implemented, nx_wow64_test_connect, nx_is_started,
    nx_wow64_get_prop_value, nx_midi_get_driver, nx_wow64_midi_init, nx_midi_release,
    nx_wow64_midi_message, nx_wow64_midi_message, nx_wow64_midi_wait, nx_wow64_aux_message
};
C_ASSERT(ARRAY_SIZE(wine_nx_audio_wow64_unix_funcs) == funcs_count);
const unsigned int wine_nx_audio_wow64_unix_count = ARRAY_SIZE(wine_nx_audio_wow64_unix_funcs);
