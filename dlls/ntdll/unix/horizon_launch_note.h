/*
 * The log line for a program the process could not start.
 *
 * On the Switch a second process cannot be made: NtCreateUserProcess has no
 * socketpair for it and fails with STATUS_TOO_MANY_OPENED_FILES. A game that
 * hands over to its launcher and exits, or a launcher that starts its game,
 * ends there (Kane & Lynch starts launcher.exe). The line names the image and
 * the command line the program gave, so that the arguments can be written
 * into the game's args.txt and the game started without the hand-over:
 *
 *     [LAUNCH] refused: <image> <command line> (status c000011f)
 */

#ifndef __WINE_HORIZON_LAUNCH_NOTE_H
#define __WINE_HORIZON_LAUNCH_NOTE_H

#include <stdio.h>
#include <string.h>

/* What the line keeps after the names: "..." and " (status xxxxxxxx)". */
#define HORIZON_LAUNCH_NOTE_TAIL 24

/* Appends UTF-16 text as UTF-8 up to limit; a control character becomes a
 * space, so the note stays one line, and a lone surrogate U+FFFD. Sets *cut
 * when the text does not fit. */
static inline size_t horizon_launch_note_put( char *buf, size_t pos, size_t limit, const unsigned short *str,
                                              unsigned int len, int *cut )
{
    unsigned int i;

    for (i = 0; i < len && !*cut; i++)
    {
        unsigned int c = str[i], n;
        unsigned char bytes[4];

        if (c >= 0xd800 && c < 0xdc00 && i + 1 < len && str[i + 1] >= 0xdc00 && str[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (str[++i] - 0xdc00);
        else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
        if (c < 0x20 || c == 0x7f) c = ' ';
        if (c < 0x80) { bytes[0] = c; n = 1; }
        else if (c < 0x800) { bytes[0] = 0xc0 | (c >> 6); bytes[1] = 0x80 | (c & 0x3f); n = 2; }
        else if (c < 0x10000)
        {
            bytes[0] = 0xe0 | (c >> 12); bytes[1] = 0x80 | ((c >> 6) & 0x3f); bytes[2] = 0x80 | (c & 0x3f);
            n = 3;
        }
        else
        {
            bytes[0] = 0xf0 | (c >> 18); bytes[1] = 0x80 | ((c >> 12) & 0x3f);
            bytes[2] = 0x80 | ((c >> 6) & 0x3f); bytes[3] = 0x80 | (c & 0x3f);
            n = 4;
        }
        if (pos + n > limit)
        {
            *cut = 1;
            break;
        }
        memcpy( buf + pos, bytes, n );
        pos += n;
    }
    return pos;
}

/* Formats the note into buf (size bytes, at least 64). A long command line is
 * cut with "...", never the status. */
static inline void horizon_format_refused_launch( char *buf, size_t size, const unsigned short *image,
                                                  unsigned int image_len, const unsigned short *cmdline,
                                                  unsigned int cmdline_len, unsigned int status )
{
    static const char prefix[] = "[LAUNCH] refused: ";
    size_t limit = size - HORIZON_LAUNCH_NOTE_TAIL - 1, pos = sizeof(prefix) - 1;
    int cut = 0;

    memcpy( buf, prefix, pos );
    pos = horizon_launch_note_put( buf, pos, limit, image, image_len, &cut );
    if (!cut && pos < limit) buf[pos++] = ' ';
    pos = horizon_launch_note_put( buf, pos, limit, cmdline, cmdline_len, &cut );
    if (cut)
    {
        memcpy( buf + pos, "...", 3 );
        pos += 3;
    }
    snprintf( buf + pos, size - pos, " (status %08x)", status );
}

#endif /* __WINE_HORIZON_LAUNCH_NOTE_H */
