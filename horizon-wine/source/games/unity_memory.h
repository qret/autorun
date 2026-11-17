#ifndef AUTORUN_UNITY_MEMORY_H
#define AUTORUN_UNITY_MEMORY_H

/* Smaller blocks for a Unity player's memory allocators, given on its
 * command line as Unity's manual says it takes them ("Customizing native
 * memory allocators": -memorysetup-<setting>=<bytes>; players from 2021 print
 * the settings they run with, which [STDOUT] [UnityMemory] lines show).
 *
 * Each allocator commits its blocks whole: 16 MB for the main, thread and
 * graphics allocators. Windows spends memory only on the pages touched;
 * Horizon spends it on the whole commit (create_backing zeroes every byte).
 * Unity's "Memory overview" as Fears to Fathom and Gloomwood ran out
 * had 50-80 MB of these allocators' blocks committed and unused:
 * 27 + 27 MB of the default and graphics ones and 24 MB of the job allocators
 * in Fears to Fathom, 19 + 24 and 8 in Gloomwood. With 4 MB blocks less of a
 * last block stays empty and requests of 4-16 MB get blocks of their own
 * size; the job allocator's 256 KB is the size Unity itself takes on a
 * machine with under 2 GB (memorysetup-job-temp-allocator-reduction-small-
 * platforms). A player before 2021 does not know the arguments; a player
 * passes over arguments it does not take.
 *
 * Not for a program that is not a Unity player, nor one whose command line
 * already sets any -memorysetup- value (its args.txt wins). */
#include <stddef.h>
#include <string.h>
#include <strings.h>

#define UNITY_MEMORY_SETUP "-memorysetup-"
static const char unity_memory_arguments[] =
    " -memorysetup-main-allocator-block-size=4194304"
    " -memorysetup-thread-allocator-block-size=4194304"
    " -memorysetup-gfx-main-allocator-block-size=4194304"
    " -memorysetup-gfx-thread-allocator-block-size=4194304"
    " -memorysetup-job-temp-allocator-block-size=262144";

/* Whether an argument of the command line, quoted or not, starts with
 * -memorysetup-. */
static inline int unity_memory_has_setup( const char *command_line )
{
    size_t length = sizeof(UNITY_MEMORY_SETUP) - 1;

    while (*command_line)
    {
        const char *argument;
        int quoted = 0;

        while (*command_line == ' ' || *command_line == '\t') command_line++;
        argument = command_line + (*command_line == '"');
        if (!strncasecmp( argument, UNITY_MEMORY_SETUP, length )) return 1;
        for (; *command_line; command_line++)
        {
            if (*command_line == '"') quoted = !quoted;
            if (!quoted && (*command_line == ' ' || *command_line == '\t')) break;
        }
    }
    return 0;
}

/* Appends the arguments to a Unity player's command line. Returns 0 only
 * when they do not fit, the line unchanged; *added says whether they went in. */
static inline int unity_memory_append_arguments( int unity_player, int enabled, char *command_line, size_t size,
                                                 int *added )
{
    size_t length = strnlen( command_line, size );

    *added = 0;
    if (!unity_player || !enabled) return 1;
    if (length == size) return 0;
    if (unity_memory_has_setup( command_line )) return 1;
    if (sizeof(unity_memory_arguments) > size - length) return 0;
    memcpy( command_line + length, unity_memory_arguments, sizeof(unity_memory_arguments) );
    *added = 1;
    return 1;
}

#endif
