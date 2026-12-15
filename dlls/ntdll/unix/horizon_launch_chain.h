/*
 * A program another one asks to start, which the runtime may start next
 * (process.c, runtime.c's wine_nx_note_child_program; from CorkDeck,
 * plv890/CorkDeck, LGPL-2.1).
 *
 * The Switch gives the game one process: a launcher that starts its game and
 * ends, or a game that hands over to its launcher (Kane & Lynch starts
 * launcher.exe and exits 0), ends there. What it asks for is a replacement,
 * and the runtime started again can give it one. Not every program asked for
 * is that, though: a game's crash handler (Unity's UnityCrashHandler64.exe
 * --attach, Chromium's crashpad as Game.exe --type=crashpad-handler), Wine's
 * own winedbg, an installer of the Visual C++ runtime or DirectX. Those are
 * never taken, by the Windows folder they are in or by their name, and are
 * refused as before. Runs on the host too (tests/check_launch_chain.py).
 */

#ifndef __WINE_HORIZON_LAUNCH_CHAIN_H
#define __WINE_HORIZON_LAUNCH_CHAIN_H

#include <stddef.h>
#include <string.h>

static inline unsigned short horizon_launch_chain_lower( unsigned short c )
{
    return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

/* Whether the ASCII word (lower case) is in the UTF-16 text, any case. */
static inline int horizon_launch_chain_has( const unsigned short *text, unsigned int len, const char *word )
{
    size_t n = strlen( word );
    unsigned int i, j;

    for (i = 0; i + n <= len; i++)
    {
        for (j = 0; j < n && horizon_launch_chain_lower( text[i + j] ) == (unsigned char)word[j]; j++) {}
        if (j == n) return 1;
    }
    return 0;
}

/* Why the program asked for is not one to start in the asker's place, or NULL
 * when it may be. image is its DOS path, cmdline the command line asked for. */
static inline const char *horizon_launch_chain_skip( const unsigned short *image, unsigned int image_len,
                                                     const unsigned short *cmdline, unsigned int cmdline_len )
{
    /* Helpers, crash reporters and installers by a part of the name; not
     * "crash" alone, which a game's own name may have (Crash Bandicoot). */
    static const char * const helpers[] =
    {
        "crashhandler", "crash_handler", "crashpad", "crashreport", "crashsender", "crashrpt", "errorreport",
        "bugreport", "bugsplat", "bssndrpt", "winedbg", "werfault", "redist", "setup", "install", "prereq",
        "dotnet", "unins",
    };
    /* Steam by the whole name: a game that asks Steam to start it
     * (SteamAPI_RestartAppIfNecessary) and ends; SteamWorld is a game. */
    static const char * const steam[] = { "steam.exe", "steamwebhelper.exe", "steamservice.exe" };
    static const unsigned short windows[] = { 'c',':','\\','w','i','n','d','o','w','s','\\' };
    unsigned int base = 0, i;

    if (!image || !image_len) return "no image";
    if (image_len >= 4 && image[0] == '\\' && image[1] == '?' && image[2] == '?' && image[3] == '\\')
    {
        image += 4;
        image_len -= 4;
    }
    if (image_len >= sizeof(windows) / sizeof(windows[0]))
    {
        for (i = 0; i < sizeof(windows) / sizeof(windows[0]) &&
                    horizon_launch_chain_lower( image[i] ) == windows[i]; i++) {}
        if (i == sizeof(windows) / sizeof(windows[0])) return "a program of Wine's Windows folder";
    }
    for (i = 0; i < image_len; i++) if (image[i] == '\\' || image[i] == '/') base = i + 1;
    for (i = 0; i < sizeof(helpers) / sizeof(helpers[0]); i++)
        if (horizon_launch_chain_has( image + base, image_len - base, helpers[i] ))
            return "a helper, crash reporter or installer by its name";
    for (i = 0; i < sizeof(steam) / sizeof(steam[0]); i++)
        if (image_len - base == strlen( steam[i] ) && horizon_launch_chain_has( image + base, image_len - base, steam[i] ))
            return "Steam";
    if (cmdline && horizon_launch_chain_has( cmdline, cmdline_len, "crashpad" ))
        return "a crash reporter by its command line";
    return NULL;
}

/* The arguments after the program's own name, quoted or not, as UTF-8 into
 * out. 0, with out empty, when they do not fit or hold a control character:
 * then none are carried over rather than some, or wrong ones. */
static inline int horizon_launch_chain_args( const unsigned short *cmdline, unsigned int len, char *out, size_t size )
{
    unsigned int i = 0;
    size_t pos = 0;
    int quoted = 0;

    if (!size) return 0;
    out[0] = 0;
    if (!cmdline) return 1;
    for (; i < len && (quoted || (cmdline[i] != ' ' && cmdline[i] != '\t')); i++)
        if (cmdline[i] == '"') quoted = !quoted;
    while (i < len && (cmdline[i] == ' ' || cmdline[i] == '\t')) i++;
    for (; i < len; i++)
    {
        unsigned int c = cmdline[i], n;
        unsigned char bytes[4];

        if (c >= 0xd800 && c < 0xdc00 && i + 1 < len && cmdline[i + 1] >= 0xdc00 && cmdline[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (cmdline[++i] - 0xdc00);
        else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
        if (c == '\t') c = ' ';
        if (c < 0x20 || c == 0x7f) break;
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
        if (pos + n >= size) break;
        memcpy( out + pos, bytes, n );
        pos += n;
    }
    if (i < len)
    {
        out[0] = 0;
        return 0;
    }
    while (pos && out[pos - 1] == ' ') pos--;
    out[pos] = 0;
    return 1;
}

#endif /* __WINE_HORIZON_LAUNCH_CHAIN_H */
