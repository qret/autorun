#ifndef AUTORUN_LOW_MEMORY_H
#define AUTORUN_LOW_MEMORY_H

/* A game whose memory ran out starts its next run on our DXVK with smaller
 * textures. The console's 4 GB are the game's, Vulkan's and ours at once, and
 * a game made for a desktop's video memory fills them as it loads its first
 * level: Resident Evil 2 and Fallout 4 ran out with 1.1 GB of Vulkan memory,
 * chunks of 256 MB among it, Replaced with 1.2 GB. Our DXVK
 * 3.1.1-autorun makes a large static texture smaller as it is made and asks
 * the driver for chunks of 32 MB at most (patches/dxvk-3.1.1/0001);
 * with it Resident Evil 2 kept 189 MB free where it had run out
 * A profile (games/profiles.h) gives that to a game known in advance;
 * this gives it to any game on DXVK after the run that showed the need.
 *
 * A run has run out when the memory lines were written for a refusal
 * ([MEMSHORT]: a commit, a mapping, a reservation refused) while the heap
 * refused an allocation or gave its 192 MB reserve back -- or when a crash
 * in native code came with the heap's refusals ([CRASH] memory had probably
 * run out). One refusal alone is not it: a program asking for gigabytes to
 * see what it gets is refused and goes on, and the reserve is given back now
 * and then to a run that never runs out (Queen's Domain).
 *
 * The mark is kept beside the game's settings file, as the first run's is
 * (first_run.h): <base>.wine-nx-lowmem.txt, one line of what ran out. It
 * stays until it is deleted: the run it helps does not run out, and that
 * must not undo it. low-memory=0 in the game's settings or no-low-memory.txt
 * in its folder turns it off, read and written alike; game-fix=0 leaves its
 * DXVK out as it does a profile's.
 *
 * Every game on our DXVK, marked or not, gets its chunks of 32 MB
 * (low_memory_chunk_wanted): smaller chunks cost no picture, only a few more
 * calls to the driver (109 in 100 s for Replaced), and a chunk of
 * 256 MB asked for when 200 are free is what failed Fallout 4's load.
 *
 * Nothing here knows the console: the host test runs it on a scratch folder
 * (tests/low_memory.c). */

#include <stdio.h>
#include <string.h>
#include <strings.h>

#define LOW_MEMORY_SETTINGS_SUFFIX ".wine-nx.txt"
#define LOW_MEMORY_MARK_SUFFIX     ".wine-nx-lowmem.txt"
#define LOW_MEMORY_OFF_FILE        "no-low-memory.txt"
#define LOW_MEMORY_SETTING         "low-memory"
/* The profile's DXVK and lines for Replaced and Resident Evil 2. */
#define LOW_MEMORY_DXVK_VERSION    "3.1.1-autorun"
#define LOW_MEMORY_DXVK_CONF       "d3d11.downscaleTextures = 512\nd3d11.downscaleLevels = 2\ndxvk.maxChunkSize = 32\n"
#define LOW_MEMORY_CHUNK_OPTION    "dxvk.maxChunkSize"
#define LOW_MEMORY_CHUNK_LINE      "dxvk.maxChunkSize = 32\n"
#define LOW_MEMORY_OWN_SUFFIX      "-autorun"

enum low_memory_step
{
    LOW_MEMORY_NONE,        /* no mark: the last run did not run out */
    LOW_MEMORY_OFF,         /* low-memory=0 or no-low-memory.txt */
    LOW_MEMORY_GAME_FIX,    /* game-fix=0 */
    LOW_MEMORY_PROFILE,     /* the game's profile has taken the same DXVK */
    LOW_MEMORY_NOT_ON_CARD, /* our DXVK is not there for the program's machine */
    LOW_MEMORY_GO,
};

/* Whether this run ran out of memory: refusal lines are the [MEMSHORT]
 * kind (runtime.c, runtime_line_is_refusal), heap refusals and the reserve
 * the native heap's (native_heap.c), crash_out the [CRASH] line's verdict. */
static inline int low_memory_ran_out( unsigned int refusal_lines, unsigned int heap_refusals,
                                      unsigned int reserve_given, int crash_out )
{
    if (refusal_lines && (heap_refusals || reserve_given)) return 1;
    return crash_out && heap_refusals;
}

/* A run that ran out leaves the mark only when the graphics are a notable
 * part of what filled the memory: the mark's remedy, smaller textures and
 * chunks of 32 MB, makes Vulkan's memory smaller and nothing else. Queen's
 * Domain ran out with Vulkan standing at 521-529 MB for two minutes while
 * the program's own memory grew by 790 MB; its next runs on
 * the mark saved some 15 MB and changed the GPU's path.
 * Resident Evil 2 ran out with 1126-1510 MB of Vulkan,
 * Fallout 4 with 505 MB plus a chunk of 256 MB taken as its load began, and
 * three more after, Replaced with 1.2 GB.
 * So: Vulkan holds a quarter of the console's ~3 GB or more, or it grew by
 * 128 MB or more in the last minute (Fallout 4: 761 MB, 256 more than a
 * minute before; Queen's Domain: 8 more). low-memory=always in the game's
 * settings leaves the mark whatever the graphics hold. The counts are all
 * of the program's Vulkan memory, imported host mappings among it
 * (win32u vulkan.c, wine_nx_vulkan_total_bytes). */
#define LOW_MEMORY_VULKAN_MB         768
#define LOW_MEMORY_VULKAN_GROWTH_MB  128
/* Samples of Vulkan's memory, one every 10 s: the last minute. */
#define LOW_MEMORY_VULKAN_SAMPLES    6
#define LOW_MEMORY_ALWAYS            "always"

enum low_memory_graphics
{
    LOW_MEMORY_GRAPHICS_SMALL,    /* Vulkan small and steady: no mark */
    LOW_MEMORY_GRAPHICS_LARGE,    /* LOW_MEMORY_VULKAN_MB or more */
    LOW_MEMORY_GRAPHICS_GROWING,  /* LOW_MEMORY_VULKAN_GROWTH_MB more than its lowest of the last minute */
    LOW_MEMORY_GRAPHICS_ALWAYS,   /* low-memory=always: not asked */
};

static inline int low_memory_graphics( unsigned int vulkan_mb, unsigned int lowest_mb, int always )
{
    if (always) return LOW_MEMORY_GRAPHICS_ALWAYS;
    if (vulkan_mb >= LOW_MEMORY_VULKAN_MB) return LOW_MEMORY_GRAPHICS_LARGE;
    if (vulkan_mb > lowest_mb && vulkan_mb - lowest_mb >= LOW_MEMORY_VULKAN_GROWTH_MB)
        return LOW_MEMORY_GRAPHICS_GROWING;
    return LOW_MEMORY_GRAPHICS_SMALL;
}

/* The lowest of now and the samples taken (count of them, the newest
 * LOW_MEMORY_VULKAN_SAMPLES kept). */
static inline unsigned int low_memory_vulkan_lowest( const unsigned int *samples, unsigned int count,
                                                     unsigned int now_mb )
{
    unsigned int i, lowest = now_mb;

    if (count > LOW_MEMORY_VULKAN_SAMPLES) count = LOW_MEMORY_VULKAN_SAMPLES;
    for (i = 0; i < count; i++) if (samples[i] < lowest) lowest = samples[i];
    return lowest;
}

/* low-memory=always: the mark whatever the graphics hold. */
static inline int low_memory_setting_always( const char *value )
{
    return value && !strcasecmp( value, LOW_MEMORY_ALWAYS );
}

/* What a run does with the mark. The mark first: without it there is
 * nothing to say. Then the switches, then what is already done, then the
 * card. */
static inline int low_memory_step( int marked, int enabled, int game_fix, int profile_taken, int installed )
{
    if (!marked) return LOW_MEMORY_NONE;
    if (!enabled) return LOW_MEMORY_OFF;
    if (!game_fix) return LOW_MEMORY_GAME_FIX;
    if (profile_taken) return LOW_MEMORY_PROFILE;
    if (!installed) return LOW_MEMORY_NOT_ON_CARD;
    return LOW_MEMORY_GO;
}

/* Only a 64-bit game takes it for now: our DXVK has run 64-bit games
 * (Replaced, Resident Evil 2) on the console and no 32-bit one, which lives
 * in a window of 4 GB that a new DXVK may not fit as Sarek does. */
#define LOW_MEMORY_MACHINE 0x8664  /* IMAGE_FILE_MACHINE_AMD64 */
static inline int low_memory_machine_taken( unsigned int machine )
{
    return machine == LOW_MEMORY_MACHINE;
}

/* The DXVK that goes over the game's choice as a run starts: a profile's
 * (runtime.c, runtime_profile_dxvk), else the mark's (runtime_low_memory_dxvk:
 * a 64-bit game, then low_memory_step); neither with Direct3D DXVK + VKD3D
 * nor with game-fix=0. The shader prebuild foresees the release by it
 * (runtime_prebuild_predict_tag): FlipWitch's mark put 3.1.1-autorun over
 * its 3.2.1, and the prebuild took the record file of 3.2.1
 * profile_on_card: the game's profile names a DXVK that is on the card
 * for the program's machine; installed: ours, LOW_MEMORY_DXVK_VERSION. */
enum low_memory_over
{
    LOW_MEMORY_OVER_NONE,
    LOW_MEMORY_OVER_PROFILE,
    LOW_MEMORY_OVER_MARK,
};

static inline int low_memory_dxvk_over( int vkd3d, int game_fix, int profile_on_card, int marked, int enabled,
                                        unsigned int machine, int installed )
{
    if (vkd3d || !game_fix) return LOW_MEMORY_OVER_NONE;
    if (profile_on_card) return LOW_MEMORY_OVER_PROFILE;
    if (!low_memory_machine_taken( machine )) return LOW_MEMORY_OVER_NONE;
    return low_memory_step( marked, enabled, game_fix, 0, installed ) == LOW_MEMORY_GO ? LOW_MEMORY_OVER_MARK
                                                                                      : LOW_MEMORY_OVER_NONE;
}

/* The setting's value: on unless 0 or off. */
static inline int low_memory_setting( const char *value )
{
    return !value || (strcmp( value, "0" ) && strcasecmp( value, "off" ));
}

/* The mark beside the game's settings file: <base>.wine-nx-lowmem.txt for
 * <base>.wine-nx.txt, beside the program or in program-settings/ for a game
 * on USB (launcher_program_settings_path). */
static inline int low_memory_mark_path( const char *settings_path, char *out, size_t size )
{
    size_t length = strlen( settings_path ), suffix = sizeof(LOW_MEMORY_SETTINGS_SUFFIX) - 1;
    int n;

    if (size) out[0] = 0;
    if (length <= suffix || strcmp( settings_path + length - suffix, LOW_MEMORY_SETTINGS_SUFFIX )) return 0;
    n = snprintf( out, size, "%.*s" LOW_MEMORY_MARK_SUFFIX, (int)(length - suffix), settings_path );
    if (n <= 0 || (size_t)n >= size)
    {
        if (size) out[0] = 0;
        return 0;
    }
    return 1;
}

/* The mark's one line: what ran out, for the next run's [LOWMEM] line and
 * whoever looks at the card. */
static inline int low_memory_mark_text( char *out, size_t size, unsigned int refusal_lines,
                                        unsigned int heap_refusals, unsigned int reserve_given, int crash_out,
                                        int on_low_memory_dxvk )
{
    int n = snprintf( out, size, "memory ran out: %u refusal line(s), %u heap allocation(s) refused, "
                      "the 192 MB reserve given back %u time(s)%s%s", refusal_lines, heap_refusals, reserve_given,
                      crash_out ? ", then a crash" : "",
                      on_low_memory_dxvk ? ", already on DXVK " LOW_MEMORY_DXVK_VERSION " with smaller textures" : "" );

    return n > 0 && (size_t)n < size;
}

/* The mark's first line, without its line end; empty if there is none. */
static inline int low_memory_mark_read( const char *path, char *out, size_t size )
{
    FILE *file = fopen( path, "r" );
    size_t n;

    if (size) out[0] = 0;
    if (!file) return 0;
    if (size && fgets( out, (int)size, file ))
    {
        n = strcspn( out, "\r\n" );
        out[n] = 0;
    }
    fclose( file );
    return 1;
}

/* One of our builds of DXVK, the official release's number and
 * -autorun: they carry the memory options (patches/dxvk-3.1.1). Sarek's
 * rebuilds of the same name are another source and do not. */
static inline int low_memory_own_dxvk( int official, const char *version )
{
    size_t length = version ? strlen( version ) : 0, suffix = sizeof(LOW_MEMORY_OWN_SUFFIX) - 1;

    return official && length > suffix && !strcmp( version + length - suffix, LOW_MEMORY_OWN_SUFFIX );
}

/* Whether a line of the dxvk.conf text sets option: its name first on the
 * line, spaces allowed before it and before the '='. */
static inline int low_memory_conf_sets( const char *conf, const char *option )
{
    size_t length = strlen( option );
    const char *line = conf;

    while (line && *line)
    {
        const char *p = line;

        while (*p == ' ' || *p == '\t') p++;
        if (!strncmp( p, option, length ))
        {
            p += length;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '=') return 1;
        }
        line = strchr( line, '\n' );
        if (line) line++;
    }
    return 0;
}

/* Chunks of 32 MB for a game on our DXVK whose lines so far choose none. */
static inline int low_memory_chunk_wanted( int official, const char *version, const char *conf )
{
    return low_memory_own_dxvk( official, version ) && !low_memory_conf_sets( conf, LOW_MEMORY_CHUNK_OPTION );
}

#endif
